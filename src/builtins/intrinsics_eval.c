// The ordinary functions that need the evaluator: `apply`, `expand-macro`,
// `expand-macro-once`, `%eval-string`, and the evaluation contexts below.
//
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
#include "builtins/intrinsics_args.h"
#include "eval/eval.h"
#include "eval/body.h"
#include "eval/call.h"
#include "eval/names.h"
#include "panic/panic.h"
#include "panic/stack_guard.h"
#include "builtins/module.h"
#include "reader/parser.h"
#include "types/repr.h"
#include "types/eval_env.h"
#include "types/list.h"
#include "types/string.h"
#include "types/symbol.h"
#include "types/srcpos.h"
#include <string.h>

// ---- Evaluation contexts ----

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
    return eval_top_level_tail(gc, env->data.as_eval_env, form);
}

// ---- apply, macro expansion, %eval-string ----

Value *intrinsic_apply(GC *gc, Closure *closure, Value *args) {
    // (apply fn arg-list)
    expect_arity("apply", args, 2);
    Value *fn = list_index(args, 0);
    Value *arg_list = list_index(args, 1);
    expect_list(gc, "apply", arg_list);

    // Call the function with the arg list, in apply's own tail position
    if (fn->type == TYPE_FUNCTION) {
        return apply_tail(gc, closure, fn->data.as_function, arg_list);
    } else if (fn->type == TYPE_MACRO) {
        // Macros are compile-time only (#120): there's nothing to apply at
        // run time.
        panic_macro_as_value("apply: ", fn->data.as_macro);
    }

    lyra_panic("apply: not callable: %s", utstring_body(repr(gc, fn)));
}

// (expand-macro-once form) / (expand-macro form): expand without evaluating.
// The macro head is resolved in the caller's closure. Non-macro forms,
// including special forms, come back unchanged. The names that templates wrote
// come back as plain symbols where that means the same (name_plain_code), for
// people to read. But a macro puts them into code for its caller, where a plain
// name could mean something else, so there they keep their tags.
static Value *expansion_result(GC *gc, Closure *closure, Value *expansion) {
    return macro_use_current.file != 0 ? expansion : name_plain_code(gc, closure, expansion);
}

Value *intrinsic_expand_macro_once(GC *gc, Closure *closure, Value *args) {
    expect_arity("expand-macro-once", args, 1);
    return expansion_result(gc, closure, macroexpand_1(gc, closure, list_head(args), NULL));
}

Value *intrinsic_expand_macro(GC *gc, Closure *closure, Value *args) {
    expect_arity("expand-macro", args, 1);
    return expansion_result(gc, closure, macroexpand(gc, closure, list_head(args), NULL));
}

Value *intrinsic_eval_string(GC *gc, Closure *closure, Value *args) {
    // (%eval-string "code" ["name"]): internal (DESIGN.md "Naming"); nothing
    // in the interpreter uses it now, only tests. `name`, a file path, names the source in panic locations
    // (types/srcpos.h, #66); without it the code's positions are unnamed.
    if (list_length(args) < 1) {
        lyra_panic("%%eval-string expects at least 1 argument, but got 0");
    }

    Value *code_val = list_index(args, 0);
    if (code_val->type != TYPE_STRING) {
        panic_expected(gc, "%eval-string", "a string argument", code_val);
    }
    uint16_t source_id = 0;
    if (list_length(args) >= 2) {
        Value *name_val = list_index(args, 1);
        if (name_val->type != TYPE_STRING) {
            lyra_panic("%%eval-string expects a string source name, but got %s",
                       utstring_body(repr(gc, name_val)));
        }
        // utstring_body stops at a NUL; a path can't contain one anyway
        source_id = srcpos_source_id(utstring_body(name_val->data.as_string));
    }

    // The source points into the string's buffer, which `args` (rooted by the
    // evaluator) keeps alive. All of its bytes are read, NULs included (a NUL
    // outside a string literal is a syntax error, not the end).
    UT_string *code = code_val->data.as_string;
    ParseSource src;
    parse_source_init(&src, utstring_body(code), utstring_len(code));
    src.source_id = source_id;

    // Evaluate all expressions in the string
    bool top_level = module_is_top_level(gc, closure);
    Value *result = NIL;
    size_t roots = gc_root_depth(gc);
    GC_ROOT(gc, result);  // held across the next form's parse
    for (;;) {
        ParseStatus status;
        Value *ast = parse_next(gc, &src, &status, false);
        if (status == PARSE_EOF) break;
        // parse_next has returned (and freed its tokens) by now, so
        // panicking here can't leak parser memory. Running out of stack is
        // a parse error only if the text itself nests deeply; otherwise the
        // caller was already deep and it is a stack overflow (#316).
        if (status == PARSE_TOO_DEEP) {
            if (!parse_text_too_deep(&src)) stack_guard_overflow();
            lyra_panic("%%eval-string: parse error: nesting too deep (depth %zu at line %zu)",
                       src.too_deep_depth, src.too_deep_line);
        }
        if (status != PARSE_OK) {
            lyra_panic("%%eval-string: parse error");
        }
        // At a top level its forms are top-level forms, so they may define
        // names; inside a body they are expressions (#121)
        if (top_level) {
            result = eval_top_level(gc, closure, ast);
        } else {
            ast = expand_expression(gc, closure, ast);
            result = eval_s_expr(gc, closure, ast);
        }
        if (result == NULL) {
            gc_root_restore(gc, roots);
            return NIL;
        }
    }

    gc_root_restore(gc, roots);
    return result;
}
