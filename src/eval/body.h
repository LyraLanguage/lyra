#pragma once

// Static block scope for `define` (#121): bodies and top-level forms.
//
// A `define` (or `define-macro`) is allowed only where it defines a name for
// a whole scope: at the top level of a body (a `lambda`'s, so `fn`'s too, a
// `let`'s or a `match` clause's) or of a file, the REPL or an
// evaluation context. A form counts as being there if it is written there,
// sits in a `begin` that is (`begin` makes no scope), or is a macro call
// that expands to such a form. Anywhere else (an `if` branch, an argument)
// the `define` special form itself panics when it runs.
//
// Macros are expanded eagerly (#167): every macro call in a top-level form
// is expanded before the form runs, by a walker that knows each special
// form's syntax and the lexical scope. It returns new code, sharing the parts
// without macro calls, and never writes into the code it is given, which may
// be data or be shared with code in another scope (#355). A top-level `begin` is split: each of its forms is expanded and run
// before the next is expanded. A `define-macro` anywhere but a top level is
// an error at expansion time, and so is a `type` (#409).
//
// A body's definitions are found when it is expanded, with its body-level
// macro calls expanded first, and again (in the expanded code) when its
// `lambda` is evaluated (scan_body), a `let`'s when it is, or a `match`
// clause's when the clause is chosen. Every such frame binds all of them to UNINITIALIZED
// (closure.h) before the body's first form runs, so each covers the whole
// body, letrec*-style: reading one before its `define` has run is an error,
// not a read of an outer binding.

#include <stdbool.h>
#include <stddef.h>
#include "types/value.h"
#include "gc/gc.h"
#include "eval/call.h"

// Where a `define-macro` may be written (#167, Q2), for its panics.
#define DEFINE_MACRO_PLACE \
    "only allowed at the top level of a file or the REPL, or in a `begin` there, not inside a function or an expression"

typedef enum FormKind {
    FORM_EXPRESSION,    // anything else: evaluate it
    FORM_DEFINE,        // (define name value)
    FORM_DEFINE_MACRO,  // (define-macro name transformer)
    FORM_TYPE,          // (type name constructor ...)
    FORM_BEGIN          // (begin form ...): its forms are at the same level
} FormKind;

// What `form`, written at body or top level in `closure`, is. With `expand`,
// a derived-macro call at the head is expanded first, by the evaluator's
// rules (by its own name, not through a parameter), and so on until the head
// is no macro call. `*resolved` gets the form that decides it: the last
// expansion, or `form` itself if it isn't a macro call. `*depth` is how many
// expansions `form` came out of, and becomes how many `*resolved` did.
FormKind resolve_form(GC *gc, Closure *closure, Value *form, bool expand, ExpansionDepth *depth, Value **resolved);

// The names the body `body` of a `lambda` with processed parameter list
// `params`, being evaluated in `closure`, defines at body level: the name
// symbols, in order, or nil; `*count` gets how many. The expander has
// already expanded the body, so this expands nothing. Panics if a name is
// defined twice or is also a parameter, or a definition is malformed (the
// expander has already checked the same).
Value *scan_body(GC *gc, Closure *closure, Value *params, Value *body, size_t *count);

// scan_body for the body of a `let` with the bindings `bindings` (as
// written, and checked by check_let_args): their names count as its parameters.
Value *scan_let_body(GC *gc, Closure *closure, Value *bindings, Value *body, size_t *count);

// scan_body for the body of a `match` clause, whose pattern variables are
// bound in `frame`: they count as its parameters.
Value *scan_clause_body(GC *gc, Closure *frame, Value *body, size_t *count);

// Run the body `body`, whose definitions scan_body (or its kin) found to be `locals`, in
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

// eval_top_level for a form that came out of `depth` expansions (resolve_form).
Value *eval_top_level_expansion(GC *gc, Closure *closure, Value *form, const ExpansionDepth *depth);

// eval_top_level with the last expression in tail position (`%eval`).
Value *eval_top_level_tail(GC *gc, Closure *closure, Value *form);

// `form`, an expression in `closure` (not a top-level form), with every
// macro call in it expanded: what to evaluate in its place. `form` itself is
// unchanged, and is returned if it has no macro call. eval_top_level does
// this itself; `%eval-string` in a body uses it.
Value *expand_expression(GC *gc, Closure *closure, Value *form);

// The special forms, by how their arguments are read. What reads code without
// running it, the expander's walker (body.c) and name_plain_code (plain_code.c),
// switches over this, so that a new kind can't be forgotten in one of them.
typedef enum SyntaxKind {
    SYNTAX_LAMBDA,       // (lambda params body...): a body, in a scope with the parameters
    SYNTAX_LET,          // (let ((name value) ...) body...): the values, then a body in a scope with the names
    SYNTAX_MATCH,        // (match expr (pattern body...) ...): value patterns, then each clause's body
    SYNTAX_DICT,         // (dict (key value) ...): both halves of each pair
    SYNTAX_DEFINE,       // not at a body's or file's top level: left alone, it panics when it runs
    SYNTAX_DEFINE_MACRO, // not at a top level: an error now (Q2)
    SYNTAX_TYPE,         // not at a top level: an error now, as a `define-macro` is
    SYNTAX_EXPRESSIONS,  // (if ...), (and ...), (or ...), (begin ...): every argument
    SYNTAX_INERT         // no expressions: (doc name), (import ...), (export ...), or read elsewhere (`quote`'s kin)
} SyntaxKind;

// Whether `symbol` is a special form's name, and the kind of that form.
bool special_form_syntax(Value *symbol, SyntaxKind *kind);

// The constructor that the symbol `name` names at the top level `closure` is in,
// or NULL. A file's constructors are known before it runs (#400), so `name` may
// stand above their `type`. As for a macro, only the constructor's own name
// counts, not a variable that holds it.
Value *constructor_named(GC *gc, Closure *closure, Value *name);

// Whether the expander knows the syntax of special form `value` (an
// intrinsic macro), so it expands the macro calls inside one. For the test
// that keeps it in step with the special forms.
bool expand_knows_special_form(Value *value);

// Whether `symbol` is a special form's name, which is reserved: nothing can
// bind it (#399).
bool is_special_form_name(Value *symbol);

// Panic, at `name`'s position, if it is a special form's name. Every binding
// form calls it before binding `name`: the expander for parameters, `let` and
// `match` patterns, and `define`, `define-macro`, `import` and `export`.
void reject_special_form_binding(Value *name);
