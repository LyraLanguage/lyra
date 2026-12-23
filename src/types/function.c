#include "types/function.h"
#include "types/value.h"
#include "gc/gc.h"

Value *make_function(GC *gc, Callable *function) {
    // gc_alloc_value keeps `function` alive across the allocation
    Value *result = gc_alloc_value(gc, TYPE_FUNCTION, (ValueData){.as_function = function});
    return result;
}

Value *make_derived_function(GC *gc, Derived derived) {
    size_t roots = gc_root_depth(gc);
    GC_ROOT(gc, derived.closure);
    GC_ROOT(gc, derived.params);
    GC_ROOT(gc, derived.definition);
    GC_ROOT(gc, derived.locals);
    Callable *callable = gc_alloc_callable(gc);
    gc_root_restore(gc, roots);
    callable->type = DERIVED_FUNCTION;
    callable->data.as_derived = derived;
    Value *function = make_function(gc, callable);
    return function;
}

Value *make_intrinsic_function(GC *gc, Intrinsic intrinsic) {
    Callable *callable = gc_alloc_callable(gc);
    callable->type = INTRINSIC_FUNCTION;
    callable->data.as_intrinsic = intrinsic;
    Value *function = make_function(gc, callable);
    return function;
}
