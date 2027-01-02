#include "eval/closure.h"
#include "gc/gc.h"
#include "eval/names.h"
#include <string.h>

// Environment frames (see Closure in types/value.h): a frame's bindings are
// its inline `slots` plus, only if they overflowed, the `defs` hash table.
// set_var keeps each key in exactly one of the two.

// A symbol no reader or `symbol` call can make (its key has the uninterned
// layout with a non-numeric suffix, like `missing`'s), so that if it ever
// leaked it couldn't pass for a user's value.
static char uninitialized_key_bytes[] = "uninitialized\0builtin";
static UT_string UNINITIALIZED_KEY = {.d = uninitialized_key_bytes, .n = sizeof uninitialized_key_bytes,
                                      .i = sizeof uninitialized_key_bytes - 1};
static Value UNINITIALIZED_VALUE = {.type = TYPE_SYMBOL, .data = {.as_symbol = &UNINITIALIZED_KEY}};
Value *const UNINITIALIZED = &UNINITIALIZED_VALUE;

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
static bool key_eq(const UT_string *a, const UT_string *b) {
    return a == b || (utstring_len(a) == utstring_len(b) &&
                      memcmp(utstring_body(a), utstring_body(b), utstring_len(a)) == 0);
}

static Binding *find_slot(Closure *closure, const UT_string *key) {
    for (size_t i = 0; i < closure->count; i++) {
        if (key_eq(closure->slots[i].key, key)) {
            return &closure->slots[i];
        }
    }
    return NULL;
}

static Variable *find_def(Closure *closure, const UT_string *key) {
    Variable *def = NULL;
    if (closure->defs != NULL) {
        HASH_FIND(hh, closure->defs, utstring_body(key), utstring_len(key), def);
    }
    return def;
}

static void bind_var(GC *gc, Closure *closure, UT_string *key, Value *value, bool is_local) {
    Binding *slot = find_slot(closure, key);
    if (slot != NULL) {
        slot->value = value;
        slot->is_local = is_local;
        return;
    }

    Variable *def = find_def(closure, key);
    if (def != NULL) {
        def->value = value;
        def->is_local = is_local;
        return;
    }

    if (closure->count < closure->capacity) {
        slot = &closure->slots[closure->count++];
        slot->key = key;
        slot->value = value;
        slot->is_local = is_local;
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
    def->is_local = is_local;
    if (closure->defs == NULL) gc_note_table(gc, closure);
    HASH_ADD_KEYPTR(hh, closure->defs, utstring_body(key), utstring_len(key), def);
}

void set_var(GC *gc, Closure *closure, UT_string *key, Value *value) {
    bind_var(gc, closure, key, value, false);
}

void set_local(GC *gc, Closure *closure, UT_string *key, Value *value) {
    bind_var(gc, closure, key, value, true);
}

void declare_local(GC *gc, Closure *closure, UT_string *key) {
    if (closure->count < closure->capacity) {
        Binding *slot = &closure->slots[closure->count++];
        slot->key = key;
        slot->value = UNINITIALIZED;
        slot->is_local = true;
        return;
    }
    bind_var(gc, closure, key, UNINITIALIZED, true);
}

// find_binding_closure for exactly `key`, tags included.
static Closure *find_exact(Closure *closure, const UT_string *key) {
    for (; closure != NULL; closure = closure->parent) {
        if (find_slot(closure, key) != NULL || find_def(closure, key) != NULL) {
            return closure;
        }
    }
    return NULL;
}

UT_string name_locate(Closure **closure, const UT_string *key) {
    UT_string view = *key;
    for (NameTag tag; (tag = name_tag(&view)) != NAME_PLAIN;) {
        if (tag == NAME_MARKED && find_exact(*closure, &view) != NULL) break;
        *closure = name_home(&view);
        view = name_untag(&view);
        if (tag == NAME_PINNED) break;  // that very binding, even one that is marked
    }
    return view;
}

Closure *find_binding_closure(Closure *closure, UT_string *key) {
    if (name_tag(key) == NAME_PLAIN) return find_exact(closure, key);
    UT_string view = name_locate(&closure, key);
    return find_exact(closure, &view);
}

Value *get_var_binding(Closure *closure, UT_string *key, bool *is_local) {
    UT_string view;
    if (name_tag(key) != NAME_PLAIN) {
        view = name_locate(&closure, key);
        key = &view;
    }
    for (; closure != NULL; closure = closure->parent) {
        Binding *slot = find_slot(closure, key);
        if (slot != NULL) {
            *is_local = slot->is_local;
            return slot->value;
        }
        Variable *def = find_def(closure, key);
        if (def != NULL) {
            *is_local = def->is_local;
            return def->value;
        }
    }
    *is_local = false;
    return NULL;
}

Value *get_var(Closure *closure, UT_string *key) {
    bool is_local;
    Value *value = get_var_binding(closure, key, &is_local);
    return value == UNINITIALIZED ? NULL : value;
}

Value *get_own_var(Closure *closure, UT_string *key) {
    Binding *slot = find_slot(closure, key);
    Value *value = NULL;
    if (slot != NULL) {
        value = slot->value;
    } else {
        Variable *def = find_def(closure, key);
        value = def != NULL ? def->value : NULL;
    }
    return value == UNINITIALIZED ? NULL : value;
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
