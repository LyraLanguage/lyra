#include "closure.h"
#include "gc.h"
#include <string.h>

// Environment frames (see Closure in types/value.h): a frame's bindings are
// its inline `slots` plus, only if they overflowed, the `defs` hash table.
// set_var keeps each key in exactly one of the two.

Closure *make_closure(GC *gc, Closure *parent) {
    return make_frame(gc, parent, 0);
}

Closure *make_frame(GC *gc, Closure *parent, size_t slots) {
    size_t roots = gc_root_depth(gc);
    GC_ROOT(gc, parent);
    Closure *result = gc_alloc_closure(gc, slots);
    gc_root_restore(gc, roots);
    result->parent = parent;
    return result;
}

// Keys are symbol identity keys, compared by bytes like the hash table does
// (embedded NULs count, see symbol.h). The pointer check is just a shortcut.
static bool key_eq(UT_string *a, UT_string *b) {
    return a == b || (utstring_len(a) == utstring_len(b) &&
                      memcmp(utstring_body(a), utstring_body(b), utstring_len(a)) == 0);
}

static Binding *find_slot(Closure *closure, UT_string *key) {
    for (size_t i = 0; i < closure->count; i++) {
        if (key_eq(closure->slots[i].key, key)) {
            return &closure->slots[i];
        }
    }
    return NULL;
}

static Variable *find_def(Closure *closure, UT_string *key) {
    Variable *def = NULL;
    if (closure->defs != NULL) {
        HASH_FIND(hh, closure->defs, utstring_body(key), utstring_len(key), def);
    }
    return def;
}

void set_var(GC *gc, Closure *closure, UT_string *key, Value *value) {
    Binding *slot = find_slot(closure, key);
    if (slot != NULL) {
        slot->value = value;
        return;
    }

    Variable *def = find_def(closure, key);
    if (def != NULL) {
        def->value = value;
        return;
    }

    if (closure->count < closure->capacity) {
        slot = &closure->slots[closure->count++];
        slot->key = key;
        slot->value = value;
        return;
    }

    size_t roots = gc_root_depth(gc);
    GC_ROOT(gc, closure);
    GC_ROOT(gc, key);
    GC_ROOT(gc, value);
    def = gc_alloc_variable(gc);
    gc_root_restore(gc, roots);
    def->key = key;
    def->value = value;
    HASH_ADD_KEYPTR(hh, closure->defs, utstring_body(key), utstring_len(key), def);
}

Value *get_var_frame(Closure *closure, UT_string *key, Closure **frame) {
    for (; closure != NULL; closure = closure->parent) {
        Binding *slot = find_slot(closure, key);
        if (slot != NULL) {
            *frame = closure;
            return slot->value;
        }
        Variable *def = find_def(closure, key);
        if (def != NULL) {
            *frame = closure;
            return def->value;
        }
    }
    *frame = NULL;
    return NULL;
}

Value *get_var(Closure *closure, UT_string *key) {
    Closure *frame;
    return get_var_frame(closure, key, &frame);
}

void del_var(Closure *closure, UT_string *key) {
    Binding *slot = find_slot(closure, key);
    if (slot != NULL) {
        // Close the gap, so slots [0, count) stay the live ones.
        Binding *end = &closure->slots[closure->count];
        memmove(slot, slot + 1, (size_t)(end - (slot + 1)) * sizeof(Binding));
        closure->count--;
        return;
    }

    Variable *def = find_def(closure, key);
    if (def != NULL) {
        HASH_DELETE(hh, closure->defs, def);
    }
}
