#include "types/float.h"
#include "gc/gc.h"
#include <assert.h>
#include <math.h>

// Lyra floats are never NaN (#17, #218): every operation that could make one
// checks first and panics, so a NaN here is an interpreter bug.
Value *make_float(GC *gc, double value) {
    assert(!isnan(value));
    Value *result = gc_alloc_value(gc, TYPE_FLOAT, (ValueData){.as_float = value});
    return result;
}