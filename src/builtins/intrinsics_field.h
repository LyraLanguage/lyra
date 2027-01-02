#pragma once

// The special form `.`, which reads fields of values of user-defined types
// (#479): `p.x` is read as `(. p x)`, and `.x` as `(. x)`, a function that reads
// field `x`. The values themselves are in types/record.h.

#include "gc/gc.h"
#include "panic/panic.h"
#include "types/value.h"

// Panic unless `form`, which is headed by `.`, is a well-formed field read. The
// expander calls it, so that a malformed one is an error even where it never runs.
void check_field_read(GC *gc, Value *form);

// The special form itself, which relies on that check.
Value *intrinsic_field(GC *gc, Closure *closure, Value *args);

// What the function `.name` does with its arguments `args`, which the caller
// keeps alive.
Value *apply_field_reader(GC *gc, Value *name, Value *args);

// Panic if `target`, which a form is about to bind or define, is a field read,
// such as `a.b`.
void reject_field_binding(Value *target);

// Panic, at `form`, because the call `form` has a field read in its head:
// `(x.f a)`. It will call the function `f` with `x` (#480).
LYRA_NORETURN void panic_field_call(GC *gc, Value *form);
