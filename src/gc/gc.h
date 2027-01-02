#pragma once

#include <stdbool.h>
#include <stddef.h>
#include "types/value.h"
#include "types/record.h"

// Mark-and-sweep collector with precise roots (gc/README.md, "The
// rooting rule"). Any allocation may run a collection, so every GC object a C
// frame still needs after a call that may allocate must be reachable from a
// root: the shadow stack below, the pending tail call (gc->pending), or the
// closure passed to gc_collect.

// Initialize the garbage collector
void gc_init(GC *gc);

// Allocate a new Value through the GC. If `type` carries a pointer in `data`
// (a string, symbol, callable or trie), that object is kept alive across the
// allocation, so wrapping a fresh, unrooted object is safe. Not for TYPE_CONS.
Value *gc_alloc_value(GC *gc, ValueType type, ValueData data);
// A list cell: a TYPE_CONS Value and its Cons, in one GC object, holding
// `car` and `cdr` (both kept alive across the allocation). The only way to
// make one.
Value *gc_alloc_cons_value(GC *gc, Value *car, Value *cdr);
// A closure with room for `capacity` inline bindings (see Closure in value.h).
Closure *gc_alloc_closure(GC *gc, size_t capacity);
Callable *gc_alloc_callable(GC *gc);
Variable *gc_alloc_variable(GC *gc);
UT_string *gc_alloc_string(GC *gc);
// A dict/set trie node with room for `nslots` slots.
ChampNode *gc_alloc_champ_node(GC *gc, size_t nslots);
// A value of a user-defined type (types/record.h): a TYPE_RECORD Value and its
// Record, in one GC object, with every field NULL. The caller fills them in
// before it allocates again. Keeps `variant` alive.
Value *gc_alloc_record_value(GC *gc, Variant *variant);
RecordType *gc_alloc_record_type(GC *gc);
Variant *gc_alloc_variant(GC *gc);

// Whether `v` is one of the static Values (nil, true, false, missing), which
// have no GCObject header and are shared by everything.
bool gc_is_static_value(const Value *v);

// Tell the GC that `closure` is about to get its first entry in `defs`: the
// table is uthash's own memory, which the GC must release with the closure.
void gc_note_table(GC *gc, Closure *closure);

// Sweep phase: free all unmarked objects
void gc_sweep(GC *gc);

// Run a full mark-and-sweep cycle. The roots are the shadow stack,
// the pending tail call and `root_closure` (may be NULL).
void gc_collect(GC *gc, Closure *root_closure);

// Clean up all GC-managed memory
void gc_free_all(GC *gc);

// Turn collection during allocation on (the default) or off. With it off,
// only explicit gc_collect calls collect. For unit tests that build data
// structures directly in C and hold more unrooted pointers than is practical
// to root; the interpreter never turns it off.
void gc_set_auto_collect(GC *gc, bool on);

// ---- Roots: the shadow stack -------------------------------------------------
//
// The shadow stack holds the *addresses* of C variables that point to GC
// objects (a `Value **`, `Closure **`, ... passed as `void **`), not the
// objects themselves. The mark phase reads each variable's current value, so
// a rooted variable can be reassigned freely while it is rooted, and a
// future moving collector can update the variables in place. A slot may hold
// NULL or a static (nil, true, ...); both are skipped.
//
// Usage: note the depth on entry, root the locals, and restore the depth on
// every way out of the function:
//
//     size_t roots = gc_root_depth(gc);
//     GC_ROOT(gc, list);
//     GC_ROOT(gc, item);
//     ...
//     gc_root_restore(gc, roots);
//     return list;
//
// A rooted variable must stay in scope until the depth is restored below its
// slot. A panic longjmps past these restores; the panic handler restores the
// depth saved when it was installed (panic_push), so nothing stale survives.

void gc_root_grow(GC *gc);

static inline void gc_push_root(GC *gc, void **slot) {
    if (gc->root_count == gc->root_capacity) gc_root_grow(gc);
    gc->roots[gc->root_count++] = slot;
}

static inline size_t gc_root_depth(const GC *gc) {
    return gc->root_count;
}

static inline void gc_root_restore(GC *gc, size_t depth) {
    gc->root_count = depth;
}

// Root the pointer variable `var` (any GC object pointer type). The sizeof
// rejects non-pointers at compile time without evaluating anything.
#define GC_ROOT(gc, var) ((void)sizeof(*(var)), gc_push_root((gc), (void **)&(var)))
