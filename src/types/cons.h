#pragma once

#include "types/value.h"
#include "gc/gc.h"

Cons *make_cons(GC *gc, Value *car, Value *cdr);
