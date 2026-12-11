#include "types/cons.h"

Cons *make_cons(GC *gc, Value *car, Value *cdr) {
    size_t roots = gc_root_depth(gc);
    GC_ROOT(gc, car);
    GC_ROOT(gc, cdr);
    Cons *result = gc_alloc_cons(gc);
    gc_root_restore(gc, roots);
    result -> car = car;
    result -> cdr = cdr;
    return result;
}
