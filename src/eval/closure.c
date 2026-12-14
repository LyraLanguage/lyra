#include "eval/closure.h"
#include "gc/gc.h"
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

static void bind_var(GC *gc, Closure *closure, UT_string *key, Value *value, bool is_param) {
    Binding *slot = find_slot(closure, key);
    if (slot != NULL) {
        slot->value = value;
        slot->is_param = is_param;
        return;
    }

    Variable *def = find_def(closure, key);
    if (def != NULL) {
        def->value = value;
        def->is_param = is_param;
        return;
    }

    if (closure->count < closure->capacity) {
        slot = &closure->slots[closure->count++];
        slot->key = key;
        slot->value = value;
        slot->is_param = is_param;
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
    def->is_param = is_param;
    HASH_ADD_KEYPTR(hh, closure->defs, utstring_body(key), utstring_len(key), def);
}

void set_var(GC *gc, Closure *closure, UT_string *key, Value *value) {
    bind_var(gc, closure, key, value, false);
}

void set_param(GC *gc, Closure *closure, UT_string *key, Value *value) {
    bind_var(gc, closure, key, value, true);
}

Value *get_var_binding(Closure *closure, UT_string *key, bool *is_param) {
    for (; closure != NULL; closure = closure->parent) {
        Binding *slot = find_slot(closure, key);
        if (slot != NULL) {
            *is_param = slot->is_param;
            return slot->value;
        }
        Variable *def = find_def(closure, key);
        if (def != NULL) {
            *is_param = def->is_param;
            return def->value;
        }
    }
    *is_param = false;
    return NULL;
}

Value *get_var(Closure *closure, UT_string *key) {
    bool is_param;
    return get_var_binding(closure, key, &is_param);
}

Value *get_own_var(Closure *closure, UT_string *key) {
    Binding *slot = find_slot(closure, key);
    if (slot != NULL) {
        return slot->value;
    }
    Variable *def = find_def(closure, key);
    return def != NULL ? def->value : NULL;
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
