// The special form `.` (#479), which reads fields. What `get` and `assoc` do with
// them is in intrinsics_record.c.

#include "builtins/intrinsics_field.h"
#include <stdio.h>
#include "builtins/intrinsics.h"
#include "builtins/intrinsics_args.h"
#include "builtins/intrinsics_record.h"
#include "eval/eval.h"
#include "reader/parser.h"
#include "types/function.h"
#include "types/list.h"
#include "types/record.h"
#include "types/repr.h"
#include "types/srcpos.h"

static void at_form(Value *form) {
    if (form->pos != 0) srcpos_current = srcpos_of(form);
}

void check_field_read(GC *gc, Value *form) {
    Value *args = list_tail(form);
    if (is_nil(args)) lyra_panic("`.` expects a value and the name of a field, but got 0 arguments");
    for (Value *names = is_nil(list_tail(args)) ? args : list_tail(args); !is_nil(names); names = list_tail(names)) {
        Value *name = list_head(names);
        if (name->type == TYPE_SYMBOL) continue;
        at_form(name);
        lyra_panic("`.` expects the name of a field, a symbol, but got %s", repr_of(gc, name));
    }
}

// The field `name` of `value`. An error is reported at the name.
static Value *read_field(GC *gc, Value *value, Value *name) {
    size_t index;
    if (value->type == TYPE_RECORD && variant_find_field(value->data.as_record->variant, name, &index)) {
        return value->data.as_record->fields[index];
    }
    note_name_in_form(name);
    if (value->type == TYPE_RECORD) panic_no_field(gc, NULL, value, name);
    // The panic drops these roots
    GC_ROOT(gc, value);
    UT_string *field = repr_short(gc, name);
    GC_ROOT(gc, field);
    const char *text = utstring_body(field);
    char hint[REPR_SHORT_MAX + 100];
    const char *advice = hint;
    if (value->type == TYPE_DICT) {
        snprintf(hint, sizeof hint, "to read a key of a dict, write `(get dict '%s)`", text);
    } else if (srcpos_expanding != 0 && (value->type == TYPE_SYMBOL || value->type == TYPE_CONS)) {
        // `,form.x` in a macro's template: the value is code
        snprintf(hint, sizeof hint, "to read the field when the code runs, write `(. ,form %s)` in the template", text);
    } else {
        advice = NULL;
    }
    lyra_panic_with_hint(advice,
                         "`.%s` expects a value of a type defined with `type`, but got %s", text, repr_of(gc, value));
}

Value *intrinsic_field(GC *gc, Closure *closure, Value *args) {
    Value *names = list_tail(args);
    if (!is_nil(names)) {
        Value *value = eval_s_expr(gc, closure, list_head(args));
        for (; !is_nil(names); names = list_tail(names)) value = read_field(gc, value, list_head(names));
        return value;
    }
    // A function, which reports its errors here, at the name: it may be called
    // from a function such as `map`, whose code has no positions
    SrcLoc form = srcpos_current;
    note_name_in_form(list_head(args));
    Value *name = gc_alloc_value(gc, TYPE_SYMBOL, list_head(args)->data);
    srcpos_set(name, srcpos_current);
    srcpos_current = form;
    size_t roots = gc_root_depth(gc);
    GC_ROOT(gc, name);
    Callable *reader = gc_alloc_callable(gc);
    gc_root_restore(gc, roots);
    reader->type = FIELD_READER;
    reader->data.as_field = name;
    return make_function(gc, reader);
}

Value *apply_field_reader(GC *gc, Value *name, Value *args) {
    if (is_nil(args) || !is_nil(list_tail(args))) {
        lyra_panic("`.%s` expects exactly 1 argument, but got %d", repr_of(gc, name), list_length(args));
    }
    SrcLoc call = srcpos_current;
    at_form(name);
    Value *value = read_field(gc, list_head(args), name);
    srcpos_current = call;
    return value;
}

void reject_field_binding(Value *target) {
    if (!reader_is_field_read(target)) return;
    at_form(target);
    lyra_panic_with_hint("a dot reads a field of a value, as in `point.x`", "a name can't have a dot in it where it is defined");
}

void panic_field_call(GC *gc, Value *form) {
    Value *name = list_head(form);
    while (!is_nil(list_tail(name))) name = list_tail(name);
    at_form(form);
    const char *text = repr_of(gc, list_head(name));
    char hint[2 * REPR_SHORT_MAX + 128];
    snprintf(hint, sizeof hint, "to call the function `%s`, write `(%s value ...)`; to call a function that is in the field, "
             "write `((.%s value) ...)`", text, text, text);
    lyra_panic_with_hint(hint, "a call can't start with a field read, such as `value.%s`", text);
}
