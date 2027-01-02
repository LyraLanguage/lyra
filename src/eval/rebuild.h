#pragma once

// Rebuilding code. The expander never writes into the code it is given: the
// same conses can be data the program holds, or code in another scope, module
// or function, where they expand differently (#355). It returns a new list
// where something changed, sharing every part that didn't. A copied cell keeps
// its position.

#include "types/value.h"
#include "types/list.h"
#include "gc/gc.h"

// `list` with some of its elements replaced: copied up to the last cell
// replaced, and only if there is one. The user roots `list` and `result`
// (rebuild_root).
typedef struct Rebuild {
    Value *list;    // the original
    Value *next;    // its first cell not copied yet
    Value *result;  // the copy so far, or NULL
    Value *end;     // the copy's last cell
} Rebuild;

static inline Rebuild rebuild_start(Value *list) {
    Rebuild rb = {list, list, NULL, NULL};
    return rb;
}

static inline void rebuild_root(GC *gc, Rebuild *rb) {
    GC_ROOT(gc, rb->list);
    GC_ROOT(gc, rb->result);
}

// Copy the original's cells up to `stop`, which isn't copied.
void rebuild_copy_to(GC *gc, Rebuild *rb, Value *stop);

// Put `item` in place of the element at `cell`, a cell of the original after
// the ones already replaced.
void rebuild_set(GC *gc, Rebuild *rb, Value *cell, Value *item);

// The new list, or the original if nothing changed.
static inline Value *rebuild_done(Rebuild *rb) {
    if (rb->result == NULL) return rb->list;
    rb->end->data.as_cons->cdr = rb->next;  // share the rest (nil, or a dotted end, too)
    return rb->result;
}

// `list` with `item` in place of the element at its cell `cell`.
Value *with_item(GC *gc, Value *list, Value *cell, Value *item);

// `list` with `tail` in place of what follows its cell `cell`.
Value *with_tail(GC *gc, Value *list, Value *cell, Value *tail);
