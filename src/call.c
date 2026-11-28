#include "call.h"
#include "closure.h"
#include "eval.h"
#include "types/list.h"
#include "gc.h"
#include "repr.h"
#include "panic.h"

// Enable debug output with -DDEBUG_MACRO
#ifdef DEBUG_MACRO
#define DEBUG_MACRO_PRINT(...) fprintf(stderr, __VA_ARGS__)
#else
#define DEBUG_MACRO_PRINT(...) ((void)0)
#endif

// Forward declaration
void assign_args(GC *gc, Closure *closure, Value *params, Value *args);

Value *call_derived_function(GC *gc, Derived callable, Value *args) {
    Closure *new_closure = make_closure(gc, callable.closure);

    // Bind parameters using assign_args (handles destructuring, variadics, etc.)
    assign_args(gc, new_closure, callable.params, args);

    // Evaluate body expressions, return last result
    Value *result = NIL;
    Value *body = callable.definition;
    while (!is_nil(body)) {
        result = eval_s_expr(gc, new_closure, list_head(body));
        body = list_tail(body);
    }

    return result;
}

void assign_args(GC *gc, Closure *closure, Value *params, Value *args) {
    // Bind parameters to arguments (unevaluated!)
    Value *args_iter = args;

    DEBUG_MACRO_PRINT("DEBUG MACRO: params length=%d, args length=%d\n",
            list_length(params), list_length(args));

#ifdef DEBUG_MACRO
    int arg_idx = 0;
    for (Value *a = args; !is_nil(a); a = list_tail(a)) {
        DEBUG_MACRO_PRINT("DEBUG MACRO: arg[%d] = %s\n", arg_idx++,
                utstring_body(repr(gc, list_head(a))));
    }
#endif

    bool has_variadic = false;
    int expected = 0;
    for (Value *p = params; !is_nil(p); p = list_tail(p)) {
        if (list_head(p)->type == TYPE_VARIADIC_MARKER) {
            has_variadic = true;
        } else {
            expected++;
        }
    }

    while (!is_nil(params) && (!is_nil(args_iter) || list_head(params)->type == TYPE_VARIADIC_MARKER)) {
        Value *param = list_head(params);

        if (param->type == TYPE_CONS) {
            // Destructuring assignment
            Value *sub_args = list_head(args_iter);
            if (sub_args->type != TYPE_CONS) {
                lyra_panic("cannot destructure %s: expected a list", utstring_body(repr(gc, sub_args)));
            }
            assign_args(gc, closure, param, sub_args);
        } else if (param->type == TYPE_VARIADIC_MARKER) {
            // Variadic assignment: takes whatever is left (possibly nothing)
            set_var(gc, closure, param->data.as_symbol, args_iter);
            params = NIL;
            args_iter = NIL;
            break;
        } else {
            // Assumed that param->type == TYPE_SYMBOL
            // Regular assignment
            set_var(gc, closure, param->data.as_symbol, list_head(args_iter));
        }

        params = list_tail(params);
        args_iter = list_tail(args_iter);
    }

    // Anything left over (or a variadic taking the rest) means the counts
    // didn't line up.
    if (!is_nil(params) || !is_nil(args_iter)) {
        lyra_panic("wrong number of arguments: expected %s%d, but got %d",
                   has_variadic ? "at least " : "", expected, list_length(args));
    }
}

Value *expand_derived_macro(GC *gc, Derived callable, Value *args) {
    // The macro body runs lexically: in a fresh child of the closure captured
    // where the macro was defined, not the caller's.
    Closure *new_closure = make_closure(gc, callable.closure);
    assign_args(gc, new_closure, callable.params, args);

    // Evaluate body to get expansion
    Value *expansion = NIL;
    Value *body = callable.definition;
    while (!is_nil(body)) {
        expansion = eval_s_expr(gc, new_closure, list_head(body));
        body = list_tail(body);
    }

#ifdef DEBUG_MACRO
    DEBUG_MACRO_PRINT("DEBUG MACRO: expansion = %s\n", utstring_body(repr(gc, expansion)));
    DEBUG_MACRO_PRINT("DEBUG MACRO: expansion has %d elements\n", list_length(expansion));
    if (list_length(expansion) > 0) {
        Value *first = list_head(expansion);
        DEBUG_MACRO_PRINT("DEBUG MACRO: first element = %s (type=%d)\n",
                utstring_body(repr(gc, first)), first ? first->type : -1);
        if (list_length(expansion) > 1) {
            Value *second = list_index(expansion, 1);
            DEBUG_MACRO_PRINT("DEBUG MACRO: second element = %s (type=%d)\n",
                    utstring_body(repr(gc, second)), second ? second->type : -1);
        }
        if (list_length(expansion) > 2) {
            Value *third = list_index(expansion, 2);
            DEBUG_MACRO_PRINT("DEBUG MACRO: third element = %s (type=%d)\n",
                    utstring_body(repr(gc, third)), third ? third->type : -1);
        }
    }
#endif

    return expansion;
}

Value *call_derived_macro(GC *gc, Closure *closure, Derived callable, Value *args) {
    Value *expansion = expand_derived_macro(gc, callable, args);
    if (expansion == NULL) {
        return NULL;
    }
    // Evaluate expansion in CALLER'S closure
    return eval_s_expr(gc, closure, expansion);
}

Value *macroexpand_1(GC *gc, Closure *closure, Value *form, bool *expanded) {
    if (expanded != NULL) {
        *expanded = false;
    }

    // Only a non-empty list headed by a symbol can be a macro call.
    // (Head expressions that are themselves lists would have to be
    // evaluated to find out, which expansion must not do.)
    if (form == NULL || form->type != TYPE_CONS || is_nil(form)) {
        return form;
    }
    Value *head = list_head(form);
    if (head->type != TYPE_SYMBOL) {
        return form;
    }

    // Resolve the head the same way eval_s_expr does: in the caller's closure.
    Value *value = get_var(closure, head->data.as_symbol);
    if (value == NULL || value->type != TYPE_MACRO) {
        return form;
    }

    // Intrinsic macros (special forms) have no expansion; leave them alone.
    Callable *macro = value->data.as_macro;
    if (macro->type != DERIVED_MACRO) {
        return form;
    }

    Value *expansion = expand_derived_macro(gc, macro->data.as_derived, list_tail(form));
    if (expansion != NULL && expanded != NULL) {
        *expanded = true;
    }
    return expansion;
}

Value *macroexpand(GC *gc, Closure *closure, Value *form, bool *expanded) {
    bool any = false;
    bool step = true;
    while (step && form != NULL) {
        form = macroexpand_1(gc, closure, form, &step);
        any = any || step;
    }
    if (expanded != NULL) {
        *expanded = any;
    }
    return form;
}

Value *call_intrinsic(GC *gc, Closure *closure, Intrinsic callable, Value *args) {
    return callable(gc, closure, args);
}

Value *call(GC *gc, Closure *closure, Callable *callable, Value *args) {
    switch (callable->type) {
        case DERIVED_FUNCTION:
            return call_derived_function(gc, callable->data.as_derived, args);
        case DERIVED_MACRO:
            return call_derived_macro(gc, closure, callable->data.as_derived, args);
        case INTRINSIC_FUNCTION:
        case INTRINSIC_MACRO:
            return call_intrinsic(gc, closure, callable->data.as_intrinsic, args);
        default:
            lyra_panic("internal error: unknown callable type %d", callable->type);
    }
}