#pragma once

// What `get`, `assoc` and `<` do with a value of a type defined with `type`
// (#409). The values themselves are in types/record.h.

#include "gc/gc.h"
#include "panic/panic.h"
#include "types/value.h"

// `(get record name)`, with all of its arguments in `args`, and `(assoc record
// name value)`. Both panic if `record` has no field `name`.
Value *record_get(GC *gc, Value *record, Value *args);
Value *record_assoc(GC *gc, Value *record, Value *name, Value *value);

// Panic because `record` has no field `name`, a symbol, for the built-in `caller`
// (NULL if none complains), listing those it has.
LYRA_NORETURN void panic_no_field(GC *gc, const char *caller, Value *record, Value *name);

// How `a` and `b` compare, for the comparison `name`: negative, 0 or positive.
// Values of a type that derives Order compare by their case, in the order the
// type lists them, then by their fields, first to last. Panics if they, or two
// fields it gets to, have no order.
int record_order(GC *gc, const char *name, Value *a, Value *b);
