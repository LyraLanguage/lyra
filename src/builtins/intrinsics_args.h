#pragma once

// Argument checks shared by the files of ordinary functions and special forms.
// `static inline`, so they cost no call in any of them.

#include "types/value.h"
#include "types/list.h"
#include "types/repr.h"
#include "panic/panic.h"

// The text of `v`'s repr, for a panic message.
static inline const char *repr_of(GC *gc, Value *v) {
    return utstring_body(repr(gc, v));
}

// ---- Argument validation helpers --------------------------------------
// Wrong arity and wrong types are programmer errors, so they panic.

static inline const char *plural_args(int n) {
    return n == 1 ? "argument" : "arguments";
}

// Panic unless `args` has exactly `n` elements.
static inline void expect_arity(const char *name, Value *args, int n) {
    int got = list_length(args);
    if (got != n) {
        lyra_panic("%s expects exactly %d %s, but got %d", name, n, plural_args(n), got);
    }
}

// Panic unless `v` is a list (a cons cell or nil).
static inline void expect_list(GC *gc, const char *name, Value *v) {
    if (v->type != TYPE_CONS) {
        lyra_panic("%s expects a list, but got %s", name, utstring_body(repr(gc, v)));
    }
}

// Panic with "<name> expects <what>, but got <repr of v>". `what` includes
// its article, e.g. "a string path".
LYRA_NORETURN static inline void panic_expected(GC *gc, const char *name, const char *what, Value *v) {
    lyra_panic("%s expects %s, but got %s", name, what, utstring_body(repr(gc, v)));
}
