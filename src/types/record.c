#include "types/record.h"
#include "eval/names.h"
#include <stdio.h>
#include <string.h>
#include "gc/gc.h"
#include "panic/panic.h"
#include "types/list.h"
#include "types/symbol.h"

LYRA_NORETURN static void panic_argument_count(Variant *variant, int given) {
    // Built without allocating from the GC: `variant` may have no root
    UT_string fields;
    utstring_init(&fields);
    for (Value *f = variant->field_names; !is_nil(f); f = list_tail(f)) {
        utstring_printf(&fields, "%s%s", utstring_len(&fields) ? " " : "", utstring_body(list_head(f)->data.as_symbol));
    }
    char text[500];
    snprintf(text, sizeof text, "%s", utstring_body(&fields));
    utstring_done(&fields);  // the panic wouldn't
    const char *name = utstring_body(variant->name->data.as_symbol);
    if (variant->field_count == 0) lyra_panic("%s expects exactly 0 arguments, but got %d", name, given);
    lyra_panic("%s expects exactly %zu argument%s (%s), but got %d", name, variant->field_count,
               variant->field_count == 1 ? "" : "s", text, given);
}

Value *make_record(GC *gc, Variant *variant, Value *args) {
    int given = list_length(args);
    if ((size_t)given != variant->field_count) panic_argument_count(variant, given);
    size_t roots = gc_root_depth(gc);
    GC_ROOT(gc, args);
    Value *result = gc_alloc_record_value(gc, variant);
    gc_root_restore(gc, roots);
    for (size_t i = 0; !is_nil(args); i++, args = list_tail(args)) {
        result->data.as_record->fields[i] = list_head(args);
    }
    return result;
}

Value *record_with_field(GC *gc, Value *record, size_t index, Value *value) {
    size_t roots = gc_root_depth(gc);
    GC_ROOT(gc, record);
    GC_ROOT(gc, value);
    Variant *variant = record->data.as_record->variant;
    Value *result = gc_alloc_record_value(gc, variant);
    gc_root_restore(gc, roots);
    memcpy(result->data.as_record->fields, record->data.as_record->fields, variant->field_count * sizeof(Value *));
    result->data.as_record->fields[index] = value;
    return result;
}

bool variant_find_field(const Variant *variant, Value *name, size_t *index) {
    size_t i = 0;
    for (Value *f = variant->field_names; !is_nil(f); f = list_tail(f), i++) {
        if (symbol_eq(list_head(f), name)) {
            *index = i;
            return true;
        }
    }
    return false;
}

Variant *constructor_variant(const Value *value) {
    if (value->type != TYPE_FUNCTION || value->data.as_function->type != CONSTRUCTOR) return NULL;
    return value->data.as_function->data.as_constructor;
}

static bool same_text(UT_string *a, UT_string *b) {
    return utstring_len(a) == utstring_len(b) && memcmp(utstring_body(a), utstring_body(b), utstring_len(a)) == 0;
}

static bool same_symbols(Value *a, Value *b) {
    for (; !is_nil(a) && !is_nil(b); a = list_tail(a), b = list_tail(b)) {
        if (!symbol_eq(list_head(a), list_head(b))) return false;
    }
    return is_nil(a) && is_nil(b);
}

bool record_types_same(const RecordType *a, const RecordType *b) {
    if (a == b) return true;
    if (a->module == NULL || b->module == NULL || a->derives != b->derives || !name_same_written(a->name, b->name) ||
        !same_text(a->module->data.as_string, b->module->data.as_string)) {
        return false;
    }
    Value *ca = a->constructors, *cb = b->constructors;
    for (; !is_nil(ca) && !is_nil(cb); ca = list_tail(ca), cb = list_tail(cb)) {
        const Variant *va = constructor_variant(list_head(ca)), *vb = constructor_variant(list_head(cb));
        if (!name_same_written(va->name->data.as_symbol, vb->name->data.as_symbol) || !same_symbols(va->field_names, vb->field_names)) return false;
    }
    return is_nil(ca) && is_nil(cb);
}

bool records_same_case(Value *a, Value *b) {
    const Variant *va = a->data.as_record->variant, *vb = b->data.as_record->variant;
    if (!record_types_same(va->type, vb->type)) return false;
    if (!(va->type->derives & DERIVE_EQ)) {
        char hint[DERIVE_HINT_SIZE];
        lyra_panic_with_hint(record_derive_hint(va->type, DERIVE_EQ, hint),
                             "two `%s` values can't be compared, since their type doesn't derive `Eq`",
                             record_type_name(a));
    }
    return va->index == vb->index;
}

const char *derive_name(Derive derive) {
    switch (derive) {
        case DERIVE_EQ: return "Eq";
        case DERIVE_HASH: return "Hash";
        case DERIVE_REPR: return "Repr";
        case DERIVE_ORDER: return "Order";
    }
    return "?";
}

const char *record_derive_hint(const RecordType *type, unsigned wanted, char out[DERIVE_HINT_SIZE]) {
    static const Derive all[] = {DERIVE_EQ, DERIVE_HASH, DERIVE_REPR, DERIVE_ORDER};
    char names[40] = "";
    size_t length = 0;
    for (size_t i = 0; i < sizeof all / sizeof all[0]; i++) {
        if (!(wanted & all[i]) || (type->derives & all[i])) continue;
        length += (size_t)snprintf(names + length, sizeof names - length, "%s%s", length ? " " : "", derive_name(all[i]));
    }
    // A type that derives nothing has no clause: an empty one is an error
    snprintf(out, DERIVE_HINT_SIZE,
             type->derives == 0 ? "add `(deriving %s)` to the end of that type's `type` form"
                                : "add `%s` to that type's `deriving` clause",
             names);
    return out;
}

const char *record_type_name(const Value *record) {
    return utstring_body(record->data.as_record->variant->type->name);
}
