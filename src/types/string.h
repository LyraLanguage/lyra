#include "types/value.h"
#include "gc/gc.h"
#include <utstring.h>

Value *make_string(GC *gc, UT_string *value);