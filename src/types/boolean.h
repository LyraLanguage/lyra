#pragma once

#include "types/value.h"

extern Value TRUE_VALUE;
extern Value FALSE_VALUE;

extern Value *TRUE;
extern Value *FALSE;

#include <stdbool.h>

// The single rule every conditional uses: only false and nil are falsy.
bool is_truthy(Value *value);

Value *truthiness(Value *value);

Value *boolean_not(Value *boolean);

Value *boolean_and(Value *left, Value *right);

Value *boolean_or(Value *left, Value *right);