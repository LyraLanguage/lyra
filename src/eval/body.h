#pragma once

// Static block scope for `define` (#121): bodies and top-level forms.
//
// A `define` (or `define-macro`) is allowed only where it defines a name for
// a whole scope: at the top level of a body (a `lambda`'s, so `fn`'s and
// `let`'s too, or a `match` clause's) or of a file, the REPL or an
// evaluation context. A form counts as being there if it is written there,
// sits in a `begin` that is (`begin` makes no scope), or is a macro call
// that expands to such a form. Anywhere else (an `if` branch, an argument)
// the `define` special form itself panics when it runs.
//
// A body's definitions are found when its `lambda` is evaluated
// (scan_body), or a `match` clause's when the clause is chosen: body-level
// macro calls are expanded then, once, and memoized as usual
// (Cons.expansion). Every call frame binds all of them to UNINITIALIZED
// (closure.h) before the body's first form runs, so each covers the whole
// body, letrec*-style: reading one before its `define` has run is an error,
// not a read of an outer binding.

#include <stdbool.h>
#include <stddef.h>
#include "types/value.h"
#include "gc/gc.h"

typedef enum FormKind {
    FORM_EXPRESSION,    // anything else: evaluate it
    FORM_DEFINE,        // (define name value)
    FORM_DEFINE_MACRO,  // (define-macro name transformer)
    FORM_BEGIN          // (begin form ...): its forms are at the same level
} FormKind;

// What `form`, written at body or top level in `closure`, is: follows its
// memoized expansion at the head, and returns the form that decides it in
// `*resolved` (`form` itself if it isn't a macro call). With `expand`, a
// derived-macro call at the head that has no memo yet is expanded and
// memoized first, by the evaluator's rules (by its own name, not through a
// parameter), and so on until the head is no macro call.
FormKind resolve_form(GC *gc, Closure *closure, Value *form, bool expand, Value **resolved);

// The names the body `body` of a `lambda` with processed parameter list
// `params`, being evaluated in `closure`, defines at body level: the name
// symbols, in order, or nil; `*count` gets how many. Expands (and memoizes)
// body-level macro calls whose head isn't shadowed by a parameter or an
// earlier definition. Panics, at definition time, if a name is defined
// twice or is also a parameter, or a definition is malformed.
Value *scan_body(GC *gc, Closure *closure, Value *params, Value *body, size_t *count);

// scan_body for the body of a `match` clause, whose pattern variables are
// bound in `frame`: they count as its parameters.
Value *scan_clause_body(GC *gc, Closure *frame, Value *body, size_t *count);

// Run the body `body`, whose definitions scan_body found to be `locals`, in
// `frame`: binds `locals` to UNINITIALIZED, then runs the forms in order, a
// body-level definition binding its name. With `tail`, the last form is
// requested with eval_tail; without, its value is returned.
Value *eval_scoped_body(GC *gc, Closure *frame, Value *body, Value *locals, bool tail);

// Run `derived`'s body in `frame`, its call frame with the parameters bound:
// binds the body's definitions to UNINITIALIZED, then runs the forms in
// order, a body-level definition binding its name. With `tail`, the last
// form is requested with eval_tail (for `run`); without, its value is
// returned (a macro transformer's body).
Value *eval_lambda_body(GC *gc, Closure *frame, Derived *derived, bool tail);

// Evaluate `form` as a top-level form of `closure`: a program root (the
// REPL, a `-c` string, an evaluation context, a test's global closure) or a
// module's frame, where definitions are allowed. A definition at a file's
// top level is checked against the file's earlier ones (module.h).
Value *eval_top_level(GC *gc, Closure *closure, Value *form);

// eval_top_level with the last expression in tail position (`%eval`).
Value *eval_top_level_tail(GC *gc, Closure *closure, Value *form);
