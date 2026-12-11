#include "types/eval_env.h"

Value *make_eval_env(GC *gc, Closure *root) {
    // gc_alloc_value keeps `root` alive across the allocation
    return gc_alloc_value(gc, TYPE_EVAL_ENV, (ValueData){.as_eval_env = root});
}
