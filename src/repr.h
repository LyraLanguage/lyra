#pragma once

#include <utstring.h>
#include "types/value.h"

UT_string *repr(GC *gc, Value *val);

// Appends val's text form (what `repr` returns) to out without allocating on
// the GC heap. Used by `string`, `print` and `write` for values other than strings, symbols
// and ints.
void repr_append(Value *val, UT_string *out);
