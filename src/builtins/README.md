# builtins/: intrinsics and the prelude

Every name a Lyra program starts with. `prelude.c` binds them: C intrinsics (functions and special forms) and definitions written in Lyra (`fn`, `let`, `map`, `import`, ...). The C side is split by area: `intrinsics.c` (core forms, arithmetic, lists, I/O, `match`), `intrinsics_module.c` (`import`, `export` and the module loader), `intrinsics_dict.c`, `intrinsics_string.c`, `intrinsics_read.c` (`read`/`read-many`, and `%source-position`, the compiler's view of where a form was written, #66) and `intrinsics_eval.c` (`%make-eval-env`/`%eval`).

What each built-in does is in its doc string ([../doc/doc_builtins.c](../doc/doc_builtins.c)) and the generated [docs/reference/](../../docs/reference/index.md). This file is about writing them.

## Adding or changing a built-in
- **Signature:** `Value *f(GC *gc, Closure *closure, Value *args)`. Bind it in `prelude()` with `define_intrinsic_function` (arguments evaluated) or `define_intrinsic_macro` (a special form: arguments unevaluated).
- **GC:** `run` is the only caller of intrinsics and has already rooted `closure` and `args`, so anything reachable from them is safe. Root only what you create (see [../gc/README.md](../gc/README.md)).
- **Document it:** add an entry to `doc/doc_builtins.c` and regenerate `docs/reference/` (see [../doc/README.md](../doc/README.md)); `test_doc` fails otherwise. Internal names start with `%` and must *not* have an entry.
- **Errors:** wrong arity and wrong types panic, as `<name> expects ..., but got <repr>` (see [../panic/README.md](../panic/README.md)). String functions return `missing` for failures that aren't type errors, and the provisional file functions return `nil`. A new failure mode that is neither a type error nor a programmer error is a design question (result values don't exist yet).
- **Floats must never be NaN** (#218; see [../types/README.md](../types/README.md#rules)). The float steps of `+ - * /` call `check_float_result`, which panics with `- cannot combine inf and inf: the result is not a number (NaN)`, naming the running result and the operand it met. A new intrinsic that produces floats (`sqrt`, `pow`, ...) needs the same check. Division by zero is checked first and keeps its own `division by zero` panic.
- **Tail positions:** a special form whose last step evaluates a form or applies a callable returns `eval_tail`/`eval_body_tail`/`apply_tail` (see [../eval/README.md](../eval/README.md)).
- **Shared helpers keep behaviours from drifting:** `append_string_form` is the conversion for `string`, `print`, `write` and `panic`; `is_truthy` decides every conditional; `values_equal` is `=`, `match` and key equality; `reject_throwaway_name` is the "`_` can't be defined or read" check for `define`, `define-macro`, `get-var` and `module`; `check_params_unique` rejects a parameter list that binds a name twice, when the `lambda` form is evaluated.
- **Output** goes through `intrinsic_set_print_stream` (a test hook; stdout by default) and is flushed after each call.
- **Paths** are opened with `platform_fopen_utf8` in binary mode, and a path containing a NUL panics rather than being truncated.

## Writing prelude macros
- **Hygiene:** a symbol written literally in a quasiquote template that the caller didn't supply needs a `gensym`, or it can capture or collide with the caller's variables. Symbols used only while expanding (before the template) are safe. In a macro-defining macro, an outer gensym reaches the inner template as `,',g` and is shared by every inner expansion; a fresh one per inner expansion needs a `gensym` call in the inner macro's body.
- **Never build a gensym'd name as text** (`string`, `symbol`, `%eval-string`): that makes an interned symbol and loses the hygiene.
- A prelude macro must not bind helper names in the caller's scope: hoist helpers to the prelude (#144).

## Modules (#122)
What a user sees is in the `import` and `export` doc strings. How the loader (`intrinsics_module.c`) keeps it true:
- **A module is a file, loaded into a context of its own:** a fresh root closure P with its own `prelude()` run, and a child frame M of P for the module's definitions. Its functions close over M, so a module's free names never resolve in the importer. `get_own_var(M, name)` is "defined in this module" (a definition or an import), which is what `export` requires; a prelude name seen through P doesn't count.
- **Bookkeeping is hidden `%` bindings, not evaluator state.** P holds `%module-file`, `%module-chain`, `%module-program`, `%module-exports` and `%module-frame`. A closure is a module's top level exactly when its parent is a root whose `%module-frame` is that closure; otherwise only a root closure (a program: the global closure or a `%make-eval-env` context) is a top level. `import` and `export` panic anywhere else.
- **The registry, `%modules`, lives on the program root**, so each context loads its own instances. A module is registered only after it has loaded completely, and the cycle check walks the importer's chain, never the registry. So a panic mid-load leaves no state behind, and importing again retries. Keep both properties if you change loading.
- **Load order:** read and parse the whole file (a parse error stops the import before anything runs), evaluate its literal top-level `import` forms, then every other form through `eval_module_form`, which accepts `define`, `define-macro`, `export`, `import`, a `begin` (its forms checked one by one) or a derived macro call that expands to one of those, and panics at anything else. Then check the exports.
- **Paths are normalized lexically** (`/` separators, `.` and `..` folded), so a file has one name however it was reached. That name is the registry key, the cycle report's spelling and the source name in panic locations. The entry file's path comes from `module_set_entry_file` (`module.h`), which `main.c` calls; without one (REPL, `-c`, tests) paths are relative to the working directory.
- **Known gap (Q9 on #122):** a macro's expansion is evaluated in the importer, so it can only use names the importer can see. `test_module.c` pins this until Q9 is decided.

## Evaluation contexts (`%make-eval-env`, `%eval`; #46)
For the self-hosted compiler (#40), which must run user macro definitions without them clobbering its own.
- A context is a fresh root closure with its own run of `prelude()`, so it sees the prelude and nothing of the caller, and its definitions persist across `%eval` calls on it. The module registry is per context. A module's own context is built the same way.
- `%eval` evaluates a **copy** of the form's conses (`copy_code`), so the caller's data never carries macro memos, and evaluates it in tail position.
- `TYPE_EVAL_ENV` is opaque: identity equality, unhashable, prints `<eval-env>`. `gc_trace` keeps the whole environment alive through it.
- One `gensym` counter per interpreter (`GC`), so symbols made inside and outside contexts never collide.
