// Evaluation contexts: `%make-eval-env` and `%eval` (#46).
//
// Internal, compiler-support primitives (the `%` prefix; see DESIGN.md
// "Naming"). The self-hosted compiler has to run user macro definitions at
// compile time without them clobbering its own definitions, so it evaluates
// them in a context of their own, typically one per compilation unit.
//
// A context is a fresh program (module_new_context): a child frame of the
// prelude's root for the context's definitions, the same thing the
// interpreter's own program starts as. The prelude is the interpreter's one
// copy, not run again (#346). So code in a context sees exactly the prelude
// (not the caller's definitions), its
// definitions persist across `%eval` calls on that context and are invisible
// outside it, and defining a prelude name shadows it only for the context's
// own code (the prelude's functions keep theirs, #286). The registry of
// loaded modules (intrinsics_module.c) is per context as well. See builtins/README.md, "Evaluation contexts".

#include "builtins/intrinsics.h"
#include "eval/eval.h"
#include "eval/body.h"
#include "panic/panic.h"
#include "builtins/module.h"
#include "types/repr.h"
#include "panic/stack_guard.h"
#include "types/eval_env.h"
#include "types/list.h"
#include "types/srcpos.h"

Value *intrinsic_make_eval_env(GC *gc, Closure *closure, Value *args) {
    // (%make-eval-env) => a new evaluation context holding just the prelude
    if (!is_nil(args)) {
        lyra_panic("%%make-eval-env expects exactly 0 arguments, but got %d", list_length(args));
    }
    // Built like the interpreter's own program: the context's definitions go
    // in a frame under the prelude's root, so they shadow prelude names
    // without the prelude's functions seeing them (#286). The root is the
    // caller's, so the prelude is shared, not run again (#346).
    size_t roots = gc_root_depth(gc);
    Closure *frame = module_new_context(gc, closure);
    GC_ROOT(gc, frame);
    Value *env = make_eval_env(gc, frame);
    gc_root_restore(gc, roots);
    return env;
}

// A copy of `form` with fresh cons cells all the way down (atoms shared), so
// none of the caller's cells is ever evaluated as code. Evaluating a macro
// call memoizes its expansion on the call's cons (Cons.expansion, #120);
// without the copy, data the caller still holds would carry memos into a
// later %eval of it (in another context, or after a redefinition).
static Value *copy_code(GC *gc, Value *form) {
    stack_guard_check();  // recursion depth follows the form's nesting
    if (form->type != TYPE_CONS || is_nil(form)) {
        return form;
    }
    Value *result = NULL;
    Value *end = NULL;
    // `form` keeps the rest of the original alive, `result` keeps `end` alive
    size_t roots = gc_root_depth(gc);
    GC_ROOT(gc, form);
    GC_ROOT(gc, result);
    for (; form->type == TYPE_CONS && !is_nil(form); form = list_tail(form)) {
        Value *item = copy_code(gc, list_head(form));
        Value *cell = gc_alloc_cons_value(gc, item, NIL);
        srcpos_set(cell, srcpos_of(form));  // the copy keeps positions (#66)
        if (result == NULL) {
            result = cell;
        } else {
            end->data.as_cons->cdr = cell;
        }
        end = cell;
    }
    // A dotted tail (an atom) is shared like any other atom
    end->data.as_cons->cdr = form;
    gc_root_restore(gc, roots);
    return result;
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
    // A context's top level, so the form may define names (#121).
    return eval_top_level_tail(gc, env->data.as_eval_env, copy_code(gc, form));
}
