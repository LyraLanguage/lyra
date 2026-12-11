#include "types/boolean.h"
#include <stdbool.h>
#include "types/value.h"
#include "types/list.h"

Value TRUE_VALUE = {.type = TYPE_BOOLEAN, .data = {.as_boolean = true}};
Value FALSE_VALUE = {.type = TYPE_BOOLEAN, .data = {.as_boolean = false}};

Value *TRUE = &TRUE_VALUE;
Value *FALSE = &FALSE_VALUE;

bool is_truthy(Value *value) {
    // The one truthiness rule: only `false` and `nil` are falsy (#64).
    // NULL is treated as falsy too, defensively.
    if (value == NULL || value == NIL) return false;
    if (value->type == TYPE_BOOLEAN) return value->data.as_boolean;
    if (value->type == TYPE_CONS && value->data.as_cons == NULL) return false;
    return true;
}

Value *truthiness(Value *value) {
    return is_truthy(value) ? TRUE : FALSE;
}

Value *boolean_not(Value *boolean) {
    return boolean->data.as_boolean ? FALSE : TRUE;
}

Value *boolean_and(Value *left, Value *right) {
    return left->data.as_boolean ? right : FALSE;
}

Value *boolean_or(Value *left, Value *right) {
    return !left->data.as_boolean ? right : TRUE;
}
