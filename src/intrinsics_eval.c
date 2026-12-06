// Evaluation contexts: `%make-eval-env` and `%eval` (#46).
//
// Internal, compiler-support primitives (the `%` prefix; see DESIGN.md
// "Naming"). The self-hosted compiler has to run user macro definitions at
// compile time without them clobbering its own definitions, so it evaluates
// them in a context of their own, typically one per compilation unit.
//
// A context is a fresh root closure with its own copy of the prelude: the
// same thing the interpreter's global closure starts as. So code in a context
// sees exactly the prelude (not the caller's definitions), its definitions
// persist across `%eval` calls on that context and are invisible outside it,
// and redefining a prelude name rebinds it only in the context. Because the
// context has its own root, the module system's root-level state
// (`*module-exports*`, and the `*module-loaded-<name>*` markers `import`
// defines) is per context as well. See ARCHITECTURE.md "Evaluation contexts".

#include "intrinsics.h"
#include "eval.h"
#include "panic.h"
#include "prelude.h"
#include "repr.h"
#include "types/eval_env.h"
#include "types/list.h"

Value *intrinsic_make_eval_env(GC *gc, Closure *closure, Value *args) {
    (void)closure;
    // (%make-eval-env) => a new evaluation context holding just the prelude
    if (!is_nil(args)) {
        lyra_panic("%%make-eval-env expects exactly 0 arguments, but got %d", list_length(args));
    }
    size_t roots = gc_root_depth(gc);
    Closure *root = make_closure(gc, NULL);
    GC_ROOT(gc, root);
    prelude(gc, root);
    Value *env = make_eval_env(gc, root);
    gc_root_restore(gc, roots);
    return env;
}

Value *intrinsic_eval(GC *gc, Closure *closure, Value *args) {
    (void)closure;
    // (%eval form env) => the value of `form`, evaluated at the top level of
    // context `env`
    int got = list_length(args);
    if (got != 2) {
        lyra_panic("%%eval expects exactly 2 arguments, but got %d", got);
    }
    Value *form = list_index(args, 0);
    Value *env = list_index(args, 1);
    if (env->type != TYPE_EVAL_ENV) {
        lyra_panic("%%eval expects an evaluation context, but got %s", utstring_body(repr(gc, env)));
    }
    // In tail position, like a function body: the evaluator carries on with
    // `form` in the context's closure, without growing the C stack.
    return eval_tail(env->data.as_eval_env, form);
}
