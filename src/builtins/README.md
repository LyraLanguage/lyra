# builtins/: intrinsics and the prelude

Every name a Lyra program starts with. `prelude.c` binds them: C intrinsics (functions and special forms) and definitions written in Lyra (`fn`, `let`, `map`, `import`, ...). The C side is split by area: `intrinsics.c` (core forms, arithmetic, lists, I/O, `match`, `module`), `intrinsics_dict.c`, `intrinsics_string.c`, `intrinsics_read.c` (`read`/`read-many`, and `%source-position`, the compiler's view of where a form was written, #66) and `intrinsics_eval.c` (`%make-eval-env`/`%eval`).

What each built-in does is in its doc string ([../doc/doc_builtins.c](../doc/doc_builtins.c)) and the generated [docs/reference/](../../docs/reference/index.md). This file is about writing them.

## Adding or changing a built-in
- **Signature:** `Value *f(GC *gc, Closure *closure, Value *args)`. Bind it in `prelude()` with `define_intrinsic_function` (arguments evaluated) or `define_intrinsic_macro` (a special form: arguments unevaluated).
- **GC:** `run` is the only caller of intrinsics and has already rooted `closure` and `args`, so anything reachable from them is safe. Root only what you create (see [../gc/README.md](../gc/README.md)).
- **Document it:** add an entry to `doc/doc_builtins.c` and regenerate `docs/reference/` (see [../doc/README.md](../doc/README.md)); `test_doc` fails otherwise. Internal names start with `%` and must *not* have an entry.
- **Errors:** wrong arity and wrong types panic, as `<name> expects ..., but got <repr>` (see [../panic/README.md](../panic/README.md)). String functions return `missing` for failures that aren't type errors, and the provisional file functions return `nil`. A new failure mode that is neither a type error nor a programmer error is a design question (result values don't exist yet).
- **Floats must never be NaN** (#218; see [../types/README.md](../types/README.md#rules)). The float steps of `+ - * /` call `check_float_result`, which panics with `- cannot combine inf and inf: the result is not a number (NaN)`, naming the running result and the operand it met. A new intrinsic that produces floats (`sqrt`, `pow`, ...) needs the same check. Division by zero is checked first and keeps its own `division by zero` panic.
- **Tail positions:** a special form whose last step evaluates a form or applies a callable returns `eval_tail`/`eval_body_tail`/`apply_tail` (see [../eval/README.md](../eval/README.md)).
- **Shared helpers keep behaviours from drifting:** `append_string_form` is the conversion for `string`, `print`, `write` and `panic`; `is_truthy` decides every conditional; `values_equal` is `=`, `match` and key equality; `reject_throwaway_name` is the "`_` can't be defined or read" check for `define`, `define-macro`, `get-var` and `module`; `check_params_unique` rejects a parameter list that binds a name twice, when the `lambda` form is evaluated. `reject_literal_binding` and `reject_reserved_key` refuse to bind a reader literal (`true`, `nil`, `inf`, ...) or a symbol spelled like a reserved word (`*true`, `@"nan"`), in `define`, `define-macro`, parameter lists (so `let` and `fn`) and `match` patterns (#93); a new binding form must call them too.
- **Output** goes through `intrinsic_set_print_stream` (a test hook; stdout by default) and is flushed after each call.
- **Paths** are opened with `platform_fopen_utf8` in binary mode, and a path containing a NUL panics rather than being truncated.

## Writing prelude macros
- **Hygiene:** a symbol written literally in a quasiquote template that the caller didn't supply needs a `gensym`, or it can capture or collide with the caller's variables. Symbols used only while expanding (before the template) are safe. In a macro-defining macro, an outer gensym reaches the inner template as `,',g` and is shared by every inner expansion; a fresh one per inner expansion needs a `gensym` call in the inner macro's body.
- **Never build a gensym'd name as text** (`string`, `symbol`, `%eval-string`): that makes an interned symbol and loses the hygiene. `import`'s `*module-loaded-<name>*` markers are interned on purpose, because every import of a module must find the same one.
- A prelude macro must not bind helper names in the importer's scope: hoist helpers to the prelude, as `import` does with `%module-lookup`/`%find-export` (#144).

## Modules
- `module` is an intrinsic special form (`intrinsic_module`): it evaluates its body in the current closure, then merges the listed exports into `*module-exports*` in the **root** closure (it walks up the parent chain), shaped `((name ((sym val) ...)) ...)`. Several files may declare the same module; their exports merge.
- `import` is a Lyra macro in `prelude.c`: unless `*module-loaded-<name>*` is defined, it loads every file in the `name/` directory (`load-module-dir` → `load-files` → `list-directory`, `load-file`, `%eval-string`), then `define`s each requested name in the importer's scope.
- `%eval-string` evaluates in the **caller's** scope; the loader relies on that. Its optional second argument names the source (the file's path), so a panic in a module says which file (#66).
- Module names are `/`-separated segments matching `[a-zA-Z][a-zA-Z0-9_]*` (`web/http/client`): underscores, not hyphens (which may be infix minus in a future syntax), and `/`, not `.` (reserved for record access). Nothing enforces this yet.
- Known limits: a module's free names resolve in the importer's scope (#143, #122), there's no namespace isolation, re-export or qualified access, and the directory must exist.

## Evaluation contexts (`%make-eval-env`, `%eval`; #46)
For the self-hosted compiler (#40), which must run user macro definitions without them clobbering its own.
- A context is a fresh root closure with its own run of `prelude()`, so it sees the prelude and nothing of the caller, and its definitions persist across `%eval` calls on it. Module state (`*module-exports*`, load markers) is per context.
- `%eval` evaluates a **copy** of the form's conses (`copy_code`), so the caller's data never carries macro memos, and evaluates it in tail position.
- `TYPE_EVAL_ENV` is opaque: identity equality, unhashable, prints `<eval-env>`. `gc_trace` keeps the whole environment alive through it.
- One `gensym` counter per interpreter (`GC`), so symbols made inside and outside contexts never collide.
