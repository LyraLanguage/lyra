#pragma once

#include "types/value.h"
#include "gc/gc.h"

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

// set_var for a run-time binding: a lambda parameter (and so a `let`
// binding) or a `match` pattern variable. The binding is flagged, so the
// evaluator can refuse a macro reached through it (#120). set_var (`define`
// and the like) clears the flag again.
void set_param(GC *gc, Closure *closure, UT_string *key, Value *value);

// Look `key` up in `closure`, then its parents. NULL if unbound.
Value *get_var(Closure *closure, UT_string *key);

// get_var, also reporting in `*is_param` whether the binding found was made
// by set_param (false if unbound).
Value *get_var_binding(Closure *closure, UT_string *key, bool *is_param);

// `closure`'s own binding of `key` (never a parent's), or NULL if it has
// none. The module loader uses it to tell a module's definitions from the
// prelude it sees through its parent.
Value *get_own_var(Closure *closure, UT_string *key);

// Remove `closure`'s own binding of `key`, if any.
void del_var(Closure *closure, UT_string *key);
