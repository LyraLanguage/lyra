// What the built-in functions `get`, `assoc` and `<` do with a value of a type
// defined with `type` (#409). Like the other ordinary functions, it needs nothing
// from the evaluator (#423). The form is in intrinsics_type.c.

#include "builtins/intrinsics_record.h"
#include "builtins/intrinsics.h"
#include "panic/panic.h"
#include "panic/stack_guard.h"
#include "types/list.h"
#include "types/record.h"
#include "types/repr.h"
#include "types/string.h"
#include "types/symbol.h"

static const char *name_text(Value *symbol) {
    return utstring_body(symbol->data.as_symbol);
}

// ---- Fields ---------------------------------------------------------------------

void panic_no_field(GC *gc, const char *caller, Value *record, Value *name) {
    const Variant *variant = record->data.as_record->variant;
    UT_string *fields = gc_alloc_string(gc);
    for (Value *f = variant->field_names; !is_nil(f); f = list_tail(f)) {
        utstring_printf(fields, "%s`%s`", utstring_len(fields) ? ", " : "it has ", name_text(list_head(f)));
    }
    lyra_panic("%s%s`%s` has no field `%s` (%s)", caller != NULL ? caller : "", caller != NULL ? ": " : "",
               name_text(variant->name), name_text(name), utstring_len(fields) ? utstring_body(fields) : "it has no fields");
}

// The index of the field of `record` that `name` names, for the built-in
// `caller`. Panics if there is none.
static size_t expect_field(GC *gc, const char *caller, Value *record, Value *name) {
    const Variant *variant = record->data.as_record->variant;
    if (name->type != TYPE_SYMBOL) {
        lyra_panic("%s expects the name of a field of `%s`, a symbol, but got %s", caller, name_text(variant->name),
                   repr_of(gc, name));
    }
    size_t index;
    if (!variant_find_field(variant, name, &index)) panic_no_field(gc, caller, record, name);
    return index;
}

Value *record_get(GC *gc, Value *record, Value *args) {
    Value *name = list_index(args, 1);
    if (list_length(args) == 3) {
        lyra_panic("get takes a default only for a dict: a `%s` has the fields its type declares, and no others",
                   record_type_name(record));
    }
    return record->data.as_record->fields[expect_field(gc, "get", record, name)];
}

Value *record_assoc(GC *gc, Value *record, Value *name, Value *value) {
    return record_with_field(gc, record, expect_field(gc, "assoc", record, name), value);
}

// ---- Order ----------------------------------------------------------------------

LYRA_NORETURN static void panic_no_order(GC *gc, const char *name, Value *a, Value *b, const char *why) {
    GC_ROOT(gc, b);  // the panic drops the roots
    UT_string *a_repr = repr_short(gc, a);
    GC_ROOT(gc, a_repr);
    lyra_panic("%s can't compare %s and %s: %s", name, utstring_body(a_repr), repr_of(gc, b), why);
}

int record_order(GC *gc, const char *name, Value *a, Value *b) {
    stack_guard_check();
    for (;;) {
        if (a->type != b->type) {
            bool numbers = (a->type == TYPE_INT || a->type == TYPE_FLOAT) && (b->type == TYPE_INT || b->type == TYPE_FLOAT);
            panic_no_order(gc, name, a, b, numbers ? "mixed int and float" : "they are of different types");
        }
        switch (a->type) {
            case TYPE_INT:
                return (a->data.as_int > b->data.as_int) - (a->data.as_int < b->data.as_int);
            case TYPE_FLOAT:  // never NaN
                return (a->data.as_float > b->data.as_float) - (a->data.as_float < b->data.as_float);
            case TYPE_STRING:
                return string_compare(a, b);
            case TYPE_RECORD:
                break;
            default:
                panic_no_order(gc, name, a, b, "only numbers, strings and values of a type that derives `Order` have an order");
        }
        const Record *ra = a->data.as_record, *rb = b->data.as_record;
        const RecordType *type = ra->variant->type;
        if (!record_types_same(type, rb->variant->type)) panic_no_order(gc, name, a, b, "they are of different types");
        if (!(type->derives & DERIVE_ORDER)) {
            char hint[DERIVE_HINT_SIZE];
            lyra_panic_with_hint(record_derive_hint(type, DERIVE_EQ | DERIVE_ORDER, hint),
                                 "%s can't compare two `%s` values, since their type doesn't derive `Order`", name,
                                 record_type_name(a));
        }
        if (ra->variant->index != rb->variant->index) return ra->variant->index < rb->variant->index ? -1 : 1;
        size_t count = ra->variant->field_count;
        if (count == 0) return 0;
        for (size_t i = 0; i + 1 < count; i++) {
            int order = record_order(gc, name, ra->fields[i], rb->fields[i]);
            if (order != 0) return order;
        }
        a = ra->fields[count - 1];  // a chain nested in the last field takes no stack
        b = rb->fields[count - 1];
    }
}
