#pragma once

#include "types/value.h"
#include "eval/closure.h"
#include "gc/gc.h"

Value *eval_s_expr(GC *gc, Closure *closure, Value *expr);

// Proper tail calls (see ARCHITECTURE.md "Tail Calls"). An intrinsic special
// form whose result is the value of evaluating `expr` in `closure`, or of
// applying `callable` to `args`, returns `eval_tail(...)` / `apply_tail(...)`
// instead of evaluating it itself. The evaluator then continues with that
// work in its own loop, without growing the C stack. The returned marker
// must be returned straight back to the evaluator: don't inspect it, store it
// or call anything else after making the request.
Value *eval_tail(Closure *closure, Value *expr);
Value *apply_tail(Closure *closure, Callable *callable, Value *args);

// Evaluate all but the last form of `body` (a list of forms) in `closure`
// and request the last one with eval_tail. An empty body is nil.
Value *eval_body_tail(GC *gc, Closure *closure, Value *body);

Value *eval(GC *gc, Closure *closure, char *lyra);
