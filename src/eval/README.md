# eval/: the evaluator

`eval.c` is the evaluator (`run`), `call.c` binds arguments and expands macros, `closure.c` is environment frames. The special forms themselves are intrinsics in [../builtins/](../builtins/README.md).

## Proper tail calls are a guarantee
Lyra guarantees proper tail calls, as Scheme does (#48). It's a semantic promise every backend must keep: a loop written as recursion runs in constant C stack. Don't break it to simplify something.

- **`run` is a trampoline** over two states: *evaluate `expr` in `closure`*, or *apply `callable` to `args`*. `eval_s_expr` and `call` are thin entries into it. A tail position updates the state and loops instead of recursing.
- **Tail positions:** the last body form of a function (so of `let` too), both branches of `if`, the last form of `begin`, the last body form of the matching `match` clause, the last operand of `and` and `or`, the call `apply` makes, the expansion of a macro call, and the form `%eval` evaluates. Not: operands, call heads, `if` conditions, earlier body forms, `define`'s value, `quasiquote`'s unquotes, forms in `%eval-string`, a module's forms (`import` loads them).
- **A special form with a tail position returns `eval_tail(closure, expr)`, `eval_body_tail` or `apply_tail(closure, callable, args)`** instead of evaluating the form itself. These park the next state in the static `pending` slot and return a private marker that only `run` ever sees. Calling `eval_s_expr` there is still correct, just not a tail call.
- **GC:** `run` roots `closure`, `expr`, `callable`, `args`, the callable being applied, the frame `bind_arg_exprs` is filling, and the `pending` slot, which it clears after reading. This is why intrinsics can treat their `closure` and `args` as rooted (see [../gc/README.md](../gc/README.md)).

## Macros are expanded once per call site (#120)
- The first time `run` evaluates a call whose head symbol names a derived macro, it expands it (`expand_derived_macro`) and stores the expansion in the call's cons, in the hidden `Cons.expansion` field. Later evaluations of that cons use the expansion without looking the head up. So redefining a macro affects only code expanded afterwards.
- **Only the evaluator reads `expansion`.** `car`/`cdr`, `=`, `repr`, hashing and `expand-macro` must not, so a list that shares structure with code reads as before. The GC traces it. Don't move it into a side table (that needs weak keys) or rewrite the cons in place (a macro like `assert` that quotes and evaluates the same argument would see its quoted copy change).
- **Code that is data the caller holds must be copied before evaluating** (`%eval` does, with `copy_code`), or memos leak into a later evaluation of it in another context.
- **Applying a macro at run time panics** (`panic_macro_as_value`): `apply` on a macro or special form, a call head that is an expression, a head bound by a lambda parameter, `let` or `match` (bindings made with `set_param`, which sets `is_param`), and an alias under another name (`is_macro_own_name`). Memoizing through such a binding would stick one caller's expansion onto shared code like the prelude's `map`.
- Known gaps, kept on purpose: a cons used at two places in code shares one memo, and a local `define` of a macro value under the macro's own name is memoized (#121).
- **Expansion scope:** the transformer runs in a child of the macro's *definition-site* closure; the expansion is evaluated in the caller's closure. `macroexpand_1`/`macroexpand` (call.h) expand only derived macros, only at the head, and never touch memos.

## Source positions (#66)
See [../types/README.md](../types/README.md#source-positions-srcposc-66) for what a position is.
- **`run` tracks where a panic would be** in `srcpos_current`: it sets it when it starts evaluating a positioned list (before the memo check, so a memoized expansion then replaces it with the template's position), keeps it through unpositioned code, and restores its caller's value in `RUN_RETURN`. An undefined variable (and a read of `_`) is reported at the symbol instead. A new path out of `run` must restore it too.
- **`expand_derived_macro` opens an expansion record** for a positioned call, runs the transformer with it as `srcpos_expanding` (quasiquote stamps its output with it), and afterwards replaces the expansion's unpositioned lists and symbols with copies carrying the call's position (copies, since they may be shared). `macroexpand_1` (so `expand-macro`) goes through the same path.
- **Quasiquote** gives each list it builds its template's position, and inside a transformer copies each positioned template symbol so the copy carries the expansion. Other atoms are shared.

## Quasiquote templates nest (#183)
`qq_template`/`qq_list` carry a depth: each inner `quasiquote` raises it, each `unquote`/`unquote-splicing` lowers it, and only an unquote at depth 0 is evaluated. Arity is checked at every depth. **Any other walker of code (a macro expander, the compiler) must track the same depth,** or it will evaluate inner templates' holes too early.

**A stray `,` or `,@`** (outside any template, e.g. `,x` at top level or in a function body; `'(,x)` is just quoted data) panics with `unquote (,) used outside a quasiquote template` (or `unquote-splicing (,@) ...`, #197). `unquote` is not a special form: the evaluator emits this only in the "nothing bound to the call head" path, so a user's own `(define unquote (lambda (v) ...))` still works as an ordinary function.

## Closures (frames)
- A frame is one GC block: `parent`, a fixed number of inline `Binding` slots sized at creation, and a uthash `defs` table allocated only when a binding doesn't fit (#61). A key lives in exactly one of the two. Keys are the symbol's identity key, compared by length and bytes, so uninterned symbols are their own variables.
- `make_frame(gc, parent, n)` sizes a frame; a call's frame is sized by `count_param_slots` (throwaway `_`/`*_` take none). `set_var` (`define`) replaces, appends to a slot, or spills to the table, and clears `is_param`; `set_param` (argument and pattern binding) sets it. `get_var` walks the parent chain.
- **Spreads at a call site** (#295): `eval_args` splices the list of a spread argument `*xs` (the reader's `(%spread xs)`) into the evaluated arguments, panicking if it isn't a list. Every spread but a final one copies its cells; a final one is shared as the tail of the argument list, as `append` shares its last argument, so a rest parameter may hold the caller's list itself (lists are immutable, and `apply` already does this). Only function calls spread: a macro or special form gets the form unevaluated, and a spread evaluated as an expression panics in the "nothing bound to the call head" path, as a stray `,` does.
- **Direct argument binding:** for a derived function with a plain parameter list and a matching argument count, `run` evaluates each argument straight into the new frame's slots (`bind_arg_exprs`). A call with a spread argument can't know its argument count before evaluating, so it never binds directly. Everything else takes the general path, `eval_args` then `assign_args`, which raises the arity panic only after evaluating every argument. Keep the two paths' semantics identical.
- **Reading `_` panics when the read is evaluated** (``` `_` is a throwaway and cannot be read ```, in `run`'s variable lookup), not when the enclosing function is defined. That is deliberate: a definition-time scan of unexpanded bodies can't tell a read of `_` from `_` used as macro syntax, quoted data or a `match` pattern. A static lint for it belongs to future tooling.
- **`begin` doesn't create a scope,** so a `define` in a macro's expansion lands in the caller's scope. Prelude macros rely on it.

## Debug output
Configure with `-DCMAKE_C_FLAGS="-DDEBUG_LAMBDA -DDEBUG_MACRO -DDEBUG_QUASIQUOTE"` (any subset) in a separate build directory to trace lambda creation, macro expansion and quasiquote processing.
