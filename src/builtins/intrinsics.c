// The core ordinary functions: `not`, lists, symbols and type predicates.
// Arithmetic is in intrinsics_math.c, strings out, files and the process in
// intrinsics_io.c, and the special forms in intrinsics_forms.c.

#include "builtins/intrinsics.h"
#include "builtins/intrinsics_args.h"
#include "types/repr.h"
#include "types/list.h"
#include "types/boolean.h"
#include "types/int.h"
#include "types/float.h"
#include "types/function.h"
#include "types/macro.h"
#include "types/symbol.h"
#include "types/string.h"
#include <stdio.h>
#include <string.h>
#include "panic/panic.h"

// An ordinary function: the argument is already evaluated.
Value *intrinsic_not(GC *gc, Closure *closure, Value *args) {
    (void)gc;
    (void)closure;
    int length = list_length(args);
    if (length != 1) {
        lyra_panic("not expects exactly 1 argument, but got %d", length);
    }
    return boolean_not(truthiness(list_head(args)));
}

Value *intrinsic_car(GC *gc, Closure *closure, Value *args) {
    (void)closure;
    // (car list) -- (car nil) is nil
    expect_arity("car", args, 1);
    Value *list = list_index(args, 0);
    expect_list(gc, "car", list);
    return list_head(list);
}

Value *intrinsic_cdr(GC *gc, Closure *closure, Value *args) {
    (void)closure;
    // (cdr list) -- (cdr nil) is nil
    expect_arity("cdr", args, 1);
    Value *list = list_index(args, 0);
    expect_list(gc, "cdr", list);
    return list_tail(list);
}

Value *intrinsic_cons(GC *gc, Closure *closure, Value *args) {
    (void)closure;
    // (cons elem list)
    expect_arity("cons", args, 2);
    Value *elem = list_index(args, 0);
    Value *list = list_index(args, 1);
    expect_list(gc, "cons", list);
    return list_append(gc, elem, list);
}

Value *intrinsic_list(GC *gc, Closure *closure, Value *args) {
    (void)closure;
    // (list *items): always a fresh copy, since `(apply list xs)` passes xs itself as args
    return list_copy(gc, args);
}

Value *intrinsic_gensym(GC *gc, Closure *closure, Value *args) {
    (void)closure;
    expect_arity("gensym", args, 0);
    // Fresh uninterned symbol. Its identity, not its name, makes it unique;
    // the numbered print name (G__0, G__1, ...) only keeps expansions readable.
    char name[32];
    snprintf(name, sizeof name, "G__%zu", gc->gensym_counter++);
    return make_uninterned_symbol(gc, name);
}

// (unique), (unique 'name) or (unique "name"): a fresh uninterned symbol,
// equal only to itself. The optional name is only for printing; without one
// the print name is "unique".
Value *intrinsic_unique(GC *gc, Closure *closure, Value *args) {
    (void)closure;
    int argc = list_length(args);
    if (argc > 1) {
        lyra_panic("unique expects at most 1 argument, but got %d", argc);
    }
    if (argc == 0) {
        return make_uninterned_symbol(gc, "unique");
    }
    Value *name = list_head(args);
    if (name->type != TYPE_SYMBOL && name->type != TYPE_STRING) {
        lyra_panic("unique expects a symbol or string name, but got %s", utstring_body(repr(gc, name)));
    }
    // Symbol names never contain NUL (symbol.h), so a string name with one is
    // rejected, as `symbol` does, rather than silently truncated.
    if (name->type == TYPE_STRING &&
        memchr(utstring_body(name->data.as_string), 0, utstring_len(name->data.as_string))) {
        lyra_panic("unique: a symbol name cannot contain a NUL byte");
    }
    // Same field either way; for a symbol, utstring_body stops at an
    // uninterned key's NUL, giving its print name
    return make_uninterned_symbol(gc, utstring_body(name->data.as_string));
}

// Type predicates
Value *intrinsic_is_list(GC *gc, Closure *closure, Value *args) {
    (void)gc;
    (void)closure;
    expect_arity("is-list", args, 1);
    Value *val = list_head(args);
    return val->type == TYPE_CONS ? TRUE : FALSE;
}

Value *intrinsic_is_int(GC *gc, Closure *closure, Value *args) {
    (void)gc;
    (void)closure;
    expect_arity("is-int", args, 1);
    Value *val = list_head(args);
    return val->type == TYPE_INT ? TRUE : FALSE;
}

Value *intrinsic_is_float(GC *gc, Closure *closure, Value *args) {
    (void)gc;
    (void)closure;
    expect_arity("is-float", args, 1);
    Value *val = list_head(args);
    return val->type == TYPE_FLOAT ? TRUE : FALSE;
}

Value *intrinsic_is_boolean(GC *gc, Closure *closure, Value *args) {
    (void)gc;
    (void)closure;
    expect_arity("is-boolean", args, 1);
    Value *val = list_head(args);
    return val->type == TYPE_BOOLEAN ? TRUE : FALSE;
}

Value *intrinsic_is_string(GC *gc, Closure *closure, Value *args) {
    (void)gc;
    (void)closure;
    expect_arity("is-string", args, 1);
    Value *val = list_head(args);
    return val->type == TYPE_STRING ? TRUE : FALSE;
}

Value *intrinsic_is_symbol(GC *gc, Closure *closure, Value *args) {
    (void)gc;
    (void)closure;
    expect_arity("is-symbol", args, 1);
    Value *val = list_head(args);
    return val->type == TYPE_SYMBOL ? TRUE : FALSE;
}

Value *intrinsic_is_function(GC *gc, Closure *closure, Value *args) {
    (void)gc;
    (void)closure;
    expect_arity("is-function", args, 1);
    Value *val = list_head(args);
    return val->type == TYPE_FUNCTION ? TRUE : FALSE;
}

Value *intrinsic_is_macro(GC *gc, Closure *closure, Value *args) {
    (void)gc;
    (void)closure;
    expect_arity("is-macro", args, 1);
    Value *val = list_head(args);
    // Special forms are intrinsic macros underneath; is-macro leaves them to is-special-form (#151).
    return val->type == TYPE_MACRO && val->data.as_macro->type != INTRINSIC_MACRO ? TRUE : FALSE;
}

Value *intrinsic_is_special_form(GC *gc, Closure *closure, Value *args) {
    (void)gc;
    (void)closure;
    expect_arity("is-special-form", args, 1);
    Value *val = list_head(args);
    return val->type == TYPE_MACRO && val->data.as_macro->type == INTRINSIC_MACRO ? TRUE : FALSE;
}

Value *intrinsic_is_nil(GC *gc, Closure *closure, Value *args) {
    (void)gc;
    (void)closure;
    expect_arity("is-nil", args, 1);
    Value *val = list_head(args);
    return is_nil(val) ? TRUE : FALSE;
}

Value *intrinsic_symbol(GC *gc, Closure *closure, Value *args) {
    (void)closure;
    // Polymorphic symbol constructor:
    // (symbol "foo") => 'foo  - string to symbol

    expect_arity("symbol", args, 1);

    Value *arg = list_index(args, 0);
    UT_string *sym = gc_alloc_string(gc);

    switch (arg->type) {
        case TYPE_STRING:
            if (memchr(utstring_body(arg->data.as_string), 0, utstring_len(arg->data.as_string))) {
                lyra_panic("symbol: a symbol name cannot contain a NUL byte");
            }
            utstring_concat(sym, arg->data.as_string);
            break;
        case TYPE_SYMBOL:
            // Symbol to symbol is identity
            return arg;
        default:
            lyra_panic("symbol: cannot convert %s to a symbol", utstring_body(repr(gc, arg)));
    }

    return make_symbol(gc, sym);
}
