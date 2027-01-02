#pragma once

#include <utstring.h>
#include "types/value.h"

UT_string *repr(GC *gc, Value *val);

// `repr` cut after REPR_SHORT_MAX bytes, with "..." if anything is missing: for
// error messages, which name values of any size.
#define REPR_SHORT_MAX 80
UT_string *repr_short(GC *gc, Value *val);

// Its text, which nothing keeps alive: for the arguments of a panic.
static inline const char *repr_of(GC *gc, Value *val) {
    return utstring_body(repr_short(gc, val));
}

// Appends val's text form (what `repr` returns) to out without allocating on
// the GC heap. Used by `string`, `print` and `write` for values other than strings, symbols
// and ints.
void repr_append(Value *val, UT_string *out);
