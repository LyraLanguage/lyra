#pragma once

#include <utstring.h>
#include "types/value.h"

UT_string *repr(GC *gc, Value *val);

// Appends val's text form (what `repr` returns) to out without allocating on
// the GC heap. Used by `string` and `print` for non-string, non-symbol values.
void repr_append(Value *val, UT_string *out);
