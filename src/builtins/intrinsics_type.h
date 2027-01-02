#pragma once

// The special form `type`, which defines a type (#409). The values themselves
// are in types/record.h.

#include "gc/gc.h"
#include "panic/panic.h"
#include "types/record.h"
#include <stdbool.h>
#include "types/value.h"

// Whether `clause`, in a `type` form, is its `(deriving ...)` clause.
bool is_deriving_clause(Value *clause);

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
