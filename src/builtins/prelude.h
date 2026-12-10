#pragma once

#include "eval/closure.h"
#include "gc/gc.h"

void prelude(GC *gc, Closure *closure);
