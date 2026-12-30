#pragma once

// User-defined types (#409): the `type` form, and what `get`, `assoc` and `<`
// do with a value of one. The values themselves are in types/record.h.

#include "gc/gc.h"
#include "panic/panic.h"
#include "types/record.h"
#include "types/value.h"

// The type that the form `(type name clause ...)` defines in the file with the
// id `module` (a string, or NULL). Panics if the form is malformed, at the part
// that is. Evaluates nothing and binds nothing.
RecordType *read_type_form(GC *gc, Value *form, Value *module);

// Perform the `type` form `form`, written at the top level `closure`: bind its
// constructors there. The evaluator calls it (eval/body.c), as it does
// perform_define.
Value *perform_type(GC *gc, Closure *closure, Value *form);

// Panic because the `type` form `form` isn't at a top level.
LYRA_NORETURN void panic_type_not_top_level(Value *form);

// The special form itself, which is reached only from where a type can't be
// defined, and panics.
Value *intrinsic_type(GC *gc, Closure *closure, Value *args);

// `(get record name)`, with all of its arguments in `args`, and `(assoc record
// name value)`. Both panic if `record` has no field `name`.
Value *record_get(GC *gc, Value *record, Value *args);
Value *record_assoc(GC *gc, Value *record, Value *name, Value *value);

// How `a` and `b` compare, for the comparison `name`: negative, 0 or positive.
// Values of a type that derives Order compare by their case, in the order the
// type lists them, then by their fields, first to last. Panics if they, or two
// fields it gets to, have no order.
int record_order(GC *gc, const char *name, Value *a, Value *b);
