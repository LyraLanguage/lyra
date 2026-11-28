#pragma once

#include <stdbool.h>
#include <stddef.h>
#include "types/value.h"



// Initialize the garbage collector
void gc_init(GC *gc);

// Allocate a new Value through the GC
Value *gc_alloc_value(GC *gc, ValueType type, ValueData data);
Cons *gc_alloc_cons(GC *gc);
// A closure with room for `capacity` inline bindings (see Closure in value.h).
Closure *gc_alloc_closure(GC *gc, size_t capacity);
Callable *gc_alloc_callable(GC *gc);
Variable *gc_alloc_variable(GC *gc);
UT_string *gc_alloc_string(GC *gc);
// A dict/set trie node with room for `nslots` slots.
ChampNode *gc_alloc_champ_node(GC *gc, size_t nslots);

// Sweep phase: free all unmarked objects
void gc_sweep(GC *gc);

// Run a full mark-and-sweep cycle
void gc_collect(GC *gc, Closure *root_closure);

// Clean up all GC-managed memory
void gc_free_all(GC *gc);
