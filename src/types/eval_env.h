#pragma once

#include "types/value.h"
#include "gc/gc.h"

// An evaluation context (TYPE_EVAL_ENV) for `%eval`: an opaque value that
// owns `root`, the context's own global closure. Marking the value marks
// `root` and through it everything defined in the context.
Value *make_eval_env(GC *gc, Closure *root);
