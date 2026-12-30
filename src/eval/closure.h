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

// set_var for a local: a lambda parameter, a `let` or
// `match` pattern variable, or a name a body defines. The binding is
// flagged, so the evaluator can refuse a macro reached through it: a local
// is bound at run time, and a macro can only be called through its
// top-level definition (#120, #341). set_var (a top-level definition and
// the like) clears the flag again.
void set_local(GC *gc, Closure *closure, UT_string *key, Value *value);

// The value of a name whose `define` hasn't run yet. A call frame binds every
// name its body defines to it before the body starts (declare_local, #121),
// and a file's frame every name the file is known to define
// (module_declare_file, #400), so a definition covers the whole body or file
// (letrec*): reading it early is an error, never a fallback to an outer
// binding. A static, like nil; only get_var_binding ever returns it, and no
// Lyra value can be it.
extern Value *const UNINITIALIZED;

// Bind `key` in `closure` to UNINITIALIZED. `key` must not be bound there
// already (scan_body checks a body's names are distinct, and from its
// parameters), so it is appended without a lookup.
void declare_local(GC *gc, Closure *closure, UT_string *key);

// Look `key` up in `closure`, then its parents. NULL if unbound, and NULL
// for a name that is still UNINITIALIZED: it shadows any outer binding but
// has no value yet.
Value *get_var(Closure *closure, UT_string *key);

// The raw lookup: like get_var, but returns UNINITIALIZED for a name whose
// `define` hasn't run, and reports in `*is_local` whether the binding found
// is a local (set_local or declare_local; false if unbound). Only the evaluator uses it, to
// tell "used before its definition" from "undefined".
Value *get_var_binding(Closure *closure, UT_string *key, bool *is_local);

// Where the tagged `key` (a name from a macro's template, eval/names.h), used
// in `closure`, is looked up: moves `*closure` there and returns the key to
// find, a view of the same bytes. A pinned name goes to its module. A marked
// one stays if something here binds it, and otherwise goes to the module its
// template is in. get_var, get_var_binding and find_binding_closure do this
// themselves for such a key.
UT_string name_locate(Closure **closure, const UT_string *key);

// The closure in `closure`'s chain that binds `key` (the innermost), or NULL.
Closure *find_binding_closure(Closure *closure, UT_string *key);

// `closure`'s own binding of `key` (never a parent's), or NULL if it has
// none (or it is still UNINITIALIZED). The module loader uses it to tell a
// module's definitions from the prelude it sees through its parent.
Value *get_own_var(Closure *closure, UT_string *key);

// Remove `closure`'s own binding of `key`, if any.
void del_var(Closure *closure, UT_string *key);
