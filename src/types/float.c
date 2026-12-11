#include "types/float.h"
#include "gc/gc.h"

Value *make_float(GC *gc, float value) {
    Value *result = gc_alloc_value(gc, TYPE_FLOAT, (ValueData){.as_float = value});
    return result;
}