#include "types/macro.h"

// gc_alloc_value keeps the new Callable alive across the Value's allocation.

Value *make_intrinsic_macro(GC *gc, Intrinsic intrinsic_macro) {
    Callable *callable = gc_alloc_callable(gc);
    *callable = (Callable){
        .type = INTRINSIC_MACRO,
        .data.as_intrinsic = intrinsic_macro
    };

    Value *value = gc_alloc_value(gc, TYPE_MACRO, (ValueData){.as_macro = callable});

    return value;
}

Value *make_derived_macro(GC *gc, Derived derived) {
    size_t roots = gc_root_depth(gc);
    GC_ROOT(gc, derived.closure);
    GC_ROOT(gc, derived.params);
    GC_ROOT(gc, derived.definition);
    GC_ROOT(gc, derived.locals);
    Callable *callable = gc_alloc_callable(gc);
    gc_root_restore(gc, roots);
    *callable = (Callable){
        .type = DERIVED_MACRO,
        .data.as_derived = derived
    };

    Value *value = gc_alloc_value(gc, TYPE_MACRO, (ValueData){.as_macro = callable});

    return value;
}
