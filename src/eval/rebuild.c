// Rebuilding code: see rebuild.h.

#include "eval/rebuild.h"
#include "types/srcpos.h"

// Append `item` to the copy, in a cell positioned like `cell`.
static void rebuild_append(GC *gc, Rebuild *rb, Value *item, Value *cell) {
    Value *copy = gc_alloc_cons_value(gc, item, NIL);
    srcpos_set(copy, srcpos_of(cell));
    if (rb->result == NULL) {
        rb->result = copy;
    } else {
        rb->end->data.as_cons->cdr = copy;
    }
    rb->end = copy;
}

void rebuild_copy_to(GC *gc, Rebuild *rb, Value *stop) {
    for (; rb->next != stop; rb->next = list_tail(rb->next)) {
        rebuild_append(gc, rb, list_head(rb->next), rb->next);
    }
}

void rebuild_set(GC *gc, Rebuild *rb, Value *cell, Value *item) {
    if (item == list_head(cell)) return;
    size_t roots = gc_root_depth(gc);
    GC_ROOT(gc, item);
    rebuild_copy_to(gc, rb, cell);
    rebuild_append(gc, rb, item, cell);
    rb->next = list_tail(cell);
    gc_root_restore(gc, roots);
}

Value *with_item(GC *gc, Value *list, Value *cell, Value *item) {
    if (item == list_head(cell)) return list;
    Rebuild rb = rebuild_start(list);
    size_t roots = gc_root_depth(gc);
    rebuild_root(gc, &rb);
    rebuild_set(gc, &rb, cell, item);
    gc_root_restore(gc, roots);
    return rebuild_done(&rb);
}

Value *with_tail(GC *gc, Value *list, Value *cell, Value *tail) {
    if (tail == list_tail(cell)) return list;
    Rebuild rb = rebuild_start(list);
    size_t roots = gc_root_depth(gc);
    rebuild_root(gc, &rb);
    GC_ROOT(gc, tail);
    rebuild_copy_to(gc, &rb, list_tail(cell));
    rb.next = tail;
    gc_root_restore(gc, roots);
    return rebuild_done(&rb);
}
