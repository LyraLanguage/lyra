#include "eval/call.h"
#include "eval/closure.h"
#include "eval/eval.h"
#include "eval/body.h"
#include "types/list.h"
#include "gc/gc.h"
#include "types/repr.h"
#include "panic/panic.h"
#include "types/srcpos.h"
#include "reader/parser.h"
#include "eval/names.h"

// Enable debug output with -DDEBUG_MACRO
#ifdef DEBUG_MACRO
#define DEBUG_MACRO_PRINT(...) fprintf(stderr, __VA_ARGS__)
#else
#define DEBUG_MACRO_PRINT(...) ((void)0)
#endif

// `call` itself lives in eval.c: applying a callable is part of the
// evaluator's tail-call loop (see "Proper tail calls" there).

void panic_macro_as_value(const char *prefix, Callable *macro) {
    const char *kind = macro->type == INTRINSIC_MACRO ? "special form" : "macro";
    // utstring_body stops at an uninterned name's NUL: the print name
    const char *name = macro->name != NULL ? utstring_body(macro->name) : "?";
    lyra_panic("%s`%s` is a %s, which can only be called by name: "
               "macros are expanded at compile time, not applied at run time",
               prefix, name, kind);
}

void panic_macro_in_local(Callable *macro) {
    const char *kind = macro->type == INTRINSIC_MACRO ? "special form" : "macro";
    const char *name = macro->name != NULL ? utstring_body(macro->name) : "?";
    lyra_panic("`%s` is a %s, which can only be called by name, not through a local variable: "
               "macros are expanded at compile time, not applied at run time",
               name, kind);
}

// Compared by key, so an uninterned name matches only itself (symbol.h).
bool is_macro_own_name(Callable *macro, Value *symbol) {
    return macro->name != NULL && name_is(symbol->data.as_symbol, macro->name);
}

Value *spread_operand(Value *form) {
    int argc = list_length(form) - 1;
    if (argc != 1) {
        lyra_panic("%s expects exactly 1 argument, but got %d", READER_SPREAD_HEAD, argc);
    }
    return list_index(form, 1);
}

bool is_throwaway_param(Value *param) {
    if (param->type != TYPE_SYMBOL && param->type != TYPE_VARIADIC_MARKER) {
        return false;
    }
    // The identity key is exactly "_": an interned `_` (or `*_`'s marker),
    // never an uninterned symbol, whose key carries a NUL and a serial.
    UT_string *key = param->data.as_symbol;
    return utstring_len(key) == 1 && utstring_body(key)[0] == '_';
}

size_t count_param_slots(Value *params) {
    size_t count = 0;
    for (Value *p = params; !is_nil(p); p = list_tail(p)) {
        Value *param = list_head(p);
        if (param->type == TYPE_CONS) {
            count += count_param_slots(param);
        } else if (!is_throwaway_param(param)) {
            count++;
        }
    }
    return count;
}

Closure *bind_args(GC *gc, Closure *parent, Value *params, Value *args, size_t extra_slots, const char *callee) {
    size_t roots = gc_root_depth(gc);
    GC_ROOT(gc, params);
    GC_ROOT(gc, args);
    Closure *frame = make_frame(gc, parent, count_param_slots(params) + extra_slots);
    GC_ROOT(gc, frame);
    assign_args(gc, frame, params, args, callee);
    gc_root_restore(gc, roots);
    return frame;
}

int count_params(Value *params, bool *at_least) {
    int count = 0;
    *at_least = false;
    for (Value *p = params; !is_nil(p); p = list_tail(p)) {
        if (list_head(p)->type == TYPE_VARIADIC_MARKER) {
            *at_least = true;
        } else {
            count++;
        }
    }
    return count;
}

LYRA_NORETURN static void panic_pattern_mismatch(GC *gc, Value *pattern, Value *value) {
    bool at_least;
    int expected = count_params(pattern, &at_least);
    // The panic drops these roots (gc/README.md)
    GC_ROOT(gc, value);
    UT_string *written = repr_short(gc, name_plain_code(gc, NULL, pattern));
    GC_ROOT(gc, written);
    lyra_panic("the pattern `%s` expects a list of %s%d element%s, but got %s", utstring_body(written),
               at_least ? "at least " : "", expected, expected == 1 ? "" : "s", repr_of(gc, value));
}

void assign_args(GC *gc, Closure *closure, Value *params, Value *args, const char *callee) {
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

    Value *all_params = params;  // `params` moves on below

    // set_var allocates. `params` and `args_iter` walk lists that `args` and
    // the callable keep alive, but they are rooted too, like any local used
    // across an allocation.
    size_t roots = gc_root_depth(gc);
    GC_ROOT(gc, closure);
    GC_ROOT(gc, params);
    GC_ROOT(gc, all_params);
    GC_ROOT(gc, args);
    GC_ROOT(gc, args_iter);

    while (!is_nil(params) && (!is_nil(args_iter) || list_head(params)->type == TYPE_VARIADIC_MARKER)) {
        Value *param = list_head(params);

        if (param->type == TYPE_CONS) {
            // Destructuring assignment
            Value *sub_args = list_head(args_iter);
            if (sub_args->type != TYPE_CONS) {
                panic_pattern_mismatch(gc, param, sub_args);
            }
            assign_args(gc, closure, param, sub_args, NULL);
        } else if (param->type == TYPE_VARIADIC_MARKER) {
            // Variadic assignment: takes whatever is left (possibly nothing)
            if (!is_throwaway_param(param)) {
                set_local(gc, closure, param->data.as_symbol, args_iter);
            }
            params = NIL;
            args_iter = NIL;
            break;
        } else {
            // Assumed that param->type == TYPE_SYMBOL
            // Regular assignment (a `_` throwaway binds nothing)
            if (!is_throwaway_param(param)) {
                set_local(gc, closure, param->data.as_symbol, list_head(args_iter));
            }
        }

        params = list_tail(params);
        args_iter = list_tail(args_iter);
    }

    // Anything left over (or a variadic taking the rest) means the counts
    // didn't line up.
    if (!is_nil(params) || !is_nil(args_iter)) {
        if (callee == NULL) panic_pattern_mismatch(gc, all_params, args);
        bool at_least;
        int expected = count_params(all_params, &at_least);
        lyra_panic("%s expects %s %d argument%s, but got %d", callee, at_least ? "at least" : "exactly",
                   expected, expected == 1 ? "" : "s", list_length(args));
    }
    gc_root_restore(gc, roots);
}

Value *expand_derived_macro(GC *gc, Closure *closure, Callable *macro, Value *form, uint32_t *record) {
    // The macro body runs lexically: in a fresh child of the closure captured
    // where the macro was defined, not the caller's. `macro` keeps its
    // closure, parameters and body alive, and `form` its arguments.
    size_t roots = gc_root_depth(gc);
    GC_ROOT(gc, macro);
    GC_ROOT(gc, form);
    Derived *callable = &macro->data.as_derived;

    // Positions (#66): a positioned call gets an expansion record, which the
    // transformer runs under (quasiquote stamps its output with it) and which
    // the unpositioned parts of the result fall back to.
    SrcLoc call_site = srcpos_of(form);
    SrcLoc fallback = {0, 0, 0};
    uint32_t saved_expanding = srcpos_expanding;
    if (call_site.pos != 0) {
        // utstring_body stops at an uninterned name's NUL: the print name
        const char *name = macro->name != NULL ? utstring_body(macro->name) : "?";
        fallback.pos = call_site.pos;
        fallback.source = call_site.source;
        fallback.expansion = srcpos_open_expansion(name, call_site);
        srcpos_expanding = fallback.expansion;
    }

    *record = fallback.expansion;

    Closure *new_closure = bind_args(gc, callable->closure, callable->params, list_tail(form),
                                     callable->local_count,
                                     macro->name != NULL ? utstring_body(macro->name) : "a macro");
    GC_ROOT(gc, new_closure);

    // Evaluate the body to get the expansion (`macro` keeps `callable` alive).
    // The names its templates write are marked with this use (names.h).
    MacroUse saved_use = macro_use_current;
    macro_use_current = macro_use_open(closure);
    Value *expansion = eval_lambda_body(gc, new_closure, callable, false);
    macro_use_current = saved_use;
    srcpos_expanding = saved_expanding;
    if (expansion != NULL) {
        expansion = srcpos_stamp_expansion(gc, expansion, fallback);
    }

#ifdef DEBUG_MACRO
    GC_ROOT(gc, expansion);  // repr allocates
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

    gc_root_restore(gc, roots);
    return expansion;
}

// Whether a call at `at` is the first of a new run (ExpansionDepth): one the
// user wrote in the arguments of the current run's call, so after it in the
// same source. A call no template wrote that isn't there comes from a macro's
// quoted code, and belongs to the run like a template's.
static bool starts_run(const ExpansionDepth *depth, SrcLoc at) {
    if (depth->levels == 0) return true;
    if (at.pos == 0) return false;
    if (depth->call.pos == 0) return true;
    return at.expansion == 0 && at.source == depth->call.source && at.pos > depth->call.pos;
}

// Reported at the first call of the longest run, the innermost if several are.
LYRA_NORETURN static void panic_expansion_too_deep(const ExpansionDepth *depth) {
    SrcExpansion first;
    bool known = srcpos_expansion(depth->run_levels >= depth->longest_levels ? depth->run : depth->longest, &first);
    if (known && first.call_site.pos != 0) srcpos_current = first.call_site;
    lyra_panic_with_hint("a macro that calls itself must stop by testing its arguments, "
                         "because it expands before the code runs",
                         "`%s` is still expanding after %d levels", known ? first.name : "?", EXPANSION_DEPTH_MAX);
}

Value *expand_one_level(GC *gc, Closure *closure, Callable *macro, Value *form, ExpansionDepth *depth) {
    if (depth->levels >= EXPANSION_DEPTH_MAX) panic_expansion_too_deep(depth);
    SrcLoc at = srcpos_of(form);
    bool new_run = starts_run(depth, at);
    uint32_t unpositioned = 0;
    if (new_run && at.pos == 0) {  // expand_derived_macro opens no record for it
        unpositioned = srcpos_open_expansion(macro->name != NULL ? utstring_body(macro->name) : "?", at);
    }
    uint32_t record;
    Value *expansion = expand_derived_macro(gc, closure, macro, form, &record);
    if (new_run) {
        if (depth->run_levels >= depth->longest_levels) {
            depth->longest = depth->run;
            depth->longest_levels = depth->run_levels;
        }
        depth->run = record != 0 ? record : unpositioned;
        depth->run_levels = 0;
        depth->call = at;
    }
    depth->run_levels++;
    depth->levels++;
    return expansion;
}

// macroexpand_1 for a form that came out of `*depth` expansions.
static Value *expand_step(GC *gc, Closure *closure, Value *form, ExpansionDepth *depth, bool *expanded) {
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

    Value *expansion = expand_one_level(gc, closure, macro, form, depth);
    if (expansion != NULL && expanded != NULL) {
        *expanded = true;
    }
    return expansion;
}

Value *macroexpand_1(GC *gc, Closure *closure, Value *form, bool *expanded) {
    ExpansionDepth depth = {0};
    return expand_step(gc, closure, form, &depth, expanded);
}

Value *macroexpand(GC *gc, Closure *closure, Value *form, bool *expanded) {
    ExpansionDepth depth = {0};
    bool any = false;
    bool step = true;
    size_t roots = gc_root_depth(gc);
    GC_ROOT(gc, closure);
    GC_ROOT(gc, form);
    while (step && form != NULL) {
        form = expand_step(gc, closure, form, &depth, &step);
        any = any || step;
    }
    gc_root_restore(gc, roots);
    if (expanded != NULL) {
        *expanded = any;
    }
    return form;
}