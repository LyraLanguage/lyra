#include "types/value_hash.h"
#include "types/hash.h"
#include "types/champ.h"
#include "types/list.h"
#include "types/record.h"
#include "eval/names.h"
#include "panic/stack_guard.h"
#include <assert.h>
#include <string.h>

// Type tags. Fixed numbers rather than ValueType values, so reordering the
// enum doesn't change hashes.
enum {
    HASH_TAG_LIST = 1,
    HASH_TAG_INT = 2,
    HASH_TAG_BOOLEAN = 3,
    HASH_TAG_STRING = 4,
    HASH_TAG_SYMBOL = 5,
    HASH_TAG_DICT = 6,
    HASH_TAG_SET = 7,
    HASH_TAG_FLOAT = 8,
    HASH_TAG_RECORD = 9,
};

static void hash_into(Hasher *h, Value *v);

typedef struct EntrySum {
    uint64_t sum;
} EntrySum;

static void add_entry_hash(void *ctx, Value *key, Value *value) {
    Hasher h;
    hasher_init_process(&h);
    hash_into(&h, key);
    if (value) hash_into(&h, value);
    ((EntrySum *)ctx)->sum += hasher_finish(&h);
}

static void hash_into(Hasher *h, Value *v) {
    stack_guard_check();
again:
    switch (v->type) {
        case TYPE_CONS: {
            hasher_write_u8(h, HASH_TAG_LIST);
            hasher_write_u64(h, (uint64_t)list_length(v));
            for (Value *rest = v; !is_nil(rest); rest = list_tail(rest)) {
                hash_into(h, list_head(rest));
            }
            break;
        }
        case TYPE_INT:
            hasher_write_u8(h, HASH_TAG_INT);
            hasher_write_u64(h, (uint64_t)v->data.as_int);
            break;
        case TYPE_FLOAT: {
            // -0.0 and 0.0 are equal (values_equal uses C's ==), so they hash
            // alike. Floats are never NaN, so every other float's bits are
            // its own.
            double f = v->data.as_float;
            uint64_t bits = 0;
            if (f != 0.0) memcpy(&bits, &f, sizeof bits);
            hasher_write_u8(h, HASH_TAG_FLOAT);
            hasher_write_u64(h, bits);
            break;
        }
        case TYPE_BOOLEAN:
            hasher_write_u8(h, HASH_TAG_BOOLEAN);
            hasher_write_u8(h, v->data.as_boolean ? 1 : 0);
            break;
        case TYPE_STRING: {
            hasher_write_u8(h, HASH_TAG_STRING);
            hasher_write(h, utstring_body(v->data.as_string), utstring_len(v->data.as_string));
            hasher_write_u8(h, 0xff);
            break;
        }
        case TYPE_SYMBOL: {
            UT_string *key = v->data.as_symbol;
            hasher_write_u8(h, HASH_TAG_SYMBOL);
            hasher_write_u64(h, (uint64_t)utstring_len(key));
            hasher_write(h, utstring_body(key), utstring_len(key));
            break;
        }
        case TYPE_DICT:
        case TYPE_SET: {
            EntrySum acc = {0};
            champ_foreach(v->data.as_champ, add_entry_hash, &acc);
            hasher_write_u8(h, v->type == TYPE_DICT ? HASH_TAG_DICT : HASH_TAG_SET);
            hasher_write_u64(h, (uint64_t)v->data.as_champ->size);
            hasher_write_u64(h, acc.sum);
            break;
        }
        case TYPE_RECORD: {
            // The type's name but not its module: equal values always agree
            // on it, and two types of one name in one dict are rare
            const Record *record = v->data.as_record;
            const Variant *variant = record->variant;
            hasher_write_u8(h, HASH_TAG_RECORD);
            UT_string name = name_spelling(variant->type->name);
            hasher_write_u64(h, (uint64_t)utstring_len(&name));
            hasher_write(h, utstring_body(&name), utstring_len(&name));
            hasher_write_u64(h, (uint64_t)variant->index);
            hasher_write_u64(h, (uint64_t)variant->field_count);
            if (variant->field_count == 0) break;
            for (size_t i = 0; i + 1 < variant->field_count; i++) hash_into(h, record->fields[i]);
            v = record->fields[variant->field_count - 1];  // a chain nested in the last field takes no stack
            goto again;
        }
        default:
            assert(!"value_hash of an unhashable value");
            break;
    }
}

uint64_t value_hash(Value *v) {
    Hasher h;
    hasher_init_process(&h);
    hash_into(&h, v);
    return hasher_finish(&h);
}

typedef struct FirstUnhashable {
    Value *found;
} FirstUnhashable;

static void check_dict_value(void *ctx, Value *key, Value *value) {
    (void)key;
    FirstUnhashable *acc = ctx;
    if (!acc->found) acc->found = value_unhashable_part(value);
}

Value *value_unhashable_part(Value *v) {
    stack_guard_check();
again:
    switch (v->type) {
        case TYPE_INT:
        case TYPE_FLOAT:
        case TYPE_BOOLEAN:
        case TYPE_STRING:
        case TYPE_SYMBOL:
        case TYPE_SET:  // members were checked when they were added
            return NULL;
        case TYPE_CONS:
            for (Value *rest = v; !is_nil(rest); rest = list_tail(rest)) {
                Value *bad = value_unhashable_part(list_head(rest));
                if (bad) return bad;
            }
            return NULL;
        case TYPE_DICT: {
            // Keys were checked when they were added; values weren't.
            FirstUnhashable acc = {NULL};
            champ_foreach(v->data.as_champ, check_dict_value, &acc);
            return acc.found;
        }
        case TYPE_RECORD: {
            const Record *record = v->data.as_record;
            size_t count = record->variant->field_count;
            if (!(record->variant->type->derives & DERIVE_HASH)) return v;
            if (count == 0) return NULL;
            for (size_t i = 0; i + 1 < count; i++) {
                Value *bad = value_unhashable_part(record->fields[i]);
                if (bad) return bad;
            }
            v = record->fields[count - 1];
            goto again;
        }
        default:  // TYPE_FUNCTION, TYPE_MACRO, TYPE_VARIADIC_MARKER, TYPE_EVAL_ENV
            return v;
    }
}
