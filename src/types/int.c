#include "types/int.h"
#include "gc/gc.h"

Value *make_int(GC *gc, int value) {
    Value *result = gc_alloc_value(gc, TYPE_INT, (ValueData){.as_int = value});
    return result;
}