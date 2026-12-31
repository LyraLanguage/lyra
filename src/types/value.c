#include "types/value.h"
#include "gc/gc.h"
#include "types/list.h"
#include "types/symbol.h"
#include "types/champ.h"
#include "types/record.h"
#include "panic/stack_guard.h"
#include <string.h>
#include <math.h>

// The one equality: used by `=`, literal patterns and ,expr value patterns
// in `match`, and by dict/set key lookup, so they can't drift apart.
// Different types are never equal.
// Atoms: numbers by value, strings by contents, interned symbols by name,
// uninterned symbols by identity (symbol_eq). Lists compare element by
// element, recursively. Dicts and sets compare by contents, regardless of
// insertion order. Values of a user-defined type (types/record.h) compare by
// type, case and fields if the type derives Eq, and panic if not. Functions, macros and evaluation
// contexts are equal only to themselves.
//
// value_hash (value_hash.c) must agree: a == b implies hash(a) == hash(b).
bool values_equal(Value *a, Value *b) {
    stack_guard_check();
again:
    // Walk list spines iteratively so long lists don't grow the C stack
    while (a->type == TYPE_CONS && b->type == TYPE_CONS) {
        if (is_nil(a) || is_nil(b)) {
            return is_nil(a) && is_nil(b);
        }
        if (!values_equal(list_head(a), list_head(b))) {
            return false;
        }
        a = list_tail(a);
        b = list_tail(b);
    }

    if (a->type != b->type) {
        return false;
    }

    switch (a->type) {
        case TYPE_INT:
            return a->data.as_int == b->data.as_int;
        case TYPE_FLOAT:
            // Total, since floats are never NaN (#218). -0.0 equals 0.0, and
            // value_hash agrees.
            return a->data.as_float == b->data.as_float;
        case TYPE_BOOLEAN:
            return a->data.as_boolean == b->data.as_boolean;
        case TYPE_STRING:
            // Length-tracked: strings can hold NUL bytes
            return utstring_len(a->data.as_string) == utstring_len(b->data.as_string) &&
                   memcmp(utstring_body(a->data.as_string), utstring_body(b->data.as_string),
                          utstring_len(a->data.as_string)) == 0;
        case TYPE_SYMBOL:
            return symbol_eq(a, b);
        case TYPE_DICT:
        case TYPE_SET:
            return champ_equal(a->data.as_champ, b->data.as_champ);
        case TYPE_RECORD: {
            if (!records_same_case(a, b)) return false;
            // The last field continues the loop, like a list's tail, so a
            // chain nested there doesn't grow the C stack either
            Record *ra = a->data.as_record, *rb = b->data.as_record;
            size_t count = ra->variant->field_count;
            if (count == 0) return true;
            for (size_t i = 0; i + 1 < count; i++) {
                if (!values_equal(ra->fields[i], rb->fields[i])) return false;
            }
            a = ra->fields[count - 1];
            b = rb->fields[count - 1];
            goto again;
        }
        default:
            // Functions, macros, evaluation contexts: identity
            return a == b;
    }
}

const char *value_literal_name(Value *v) {
    if (is_nil(v)) return "nil";
    if (v->type == TYPE_BOOLEAN) return v->data.as_boolean ? "true" : "false";
    if (v->type == TYPE_FLOAT && isinf(v->data.as_float)) return v->data.as_float < 0 ? "-inf" : "inf";
    return NULL;
}
