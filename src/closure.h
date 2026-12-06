#pragma once

#include "types/value.h"
#include "gc.h"

// A closure with no inline slots: every binding goes into its hash table.
// Right for the global closure and other long-lived scopes with many names.
Closure *make_closure(GC *gc, Closure *parent);

// A closure with room for `slots` inline bindings, for a call frame whose
// binding count is known up front (a lambda's parameters). Bindings beyond
// that still work; they spill into the hash table.
Closure *make_frame(GC *gc, Closure *parent, size_t slots);

// Bind `key` to `value` in `closure` itself (never a parent), replacing any
// existing binding of `key` there.
void set_var(GC *gc, Closure *closure, UT_string *key, Value *value);

// Look `key` up in `closure`, then its parents. NULL if unbound.
Value *get_var(Closure *closure, UT_string *key);

// get_var, also reporting in `*frame` the closure the binding was found in
// (NULL if unbound).
Value *get_var_frame(Closure *closure, UT_string *key, Closure **frame);

// Remove `closure`'s own binding of `key`, if any.
void del_var(Closure *closure, UT_string *key);
