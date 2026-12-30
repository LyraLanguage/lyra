#pragma once

#include "types/value.h"
#include "eval/closure.h"

// Core intrinsic functions
Value *intrinsic_lambda(GC *gc, Closure *closure, Value *args);
Value *intrinsic_let(GC *gc, Closure *closure, Value *args);
Value *intrinsic_if(GC *gc, Closure *closure, Value *args);
Value *intrinsic_define(GC *gc, Closure *closure, Value *args);
Value *intrinsic_define_macro(GC *gc, Closure *closure, Value *args);

// Definitions where they are allowed (#121, eval/body.h): `args` is the tail
// of a `(define name value)` / `(define-macro name transformer)` form, which
// is performed in `closure` and its value returned. `top_level`: a top-level
// definition, checked against the file's earlier ones first
// (module_note_definition). The `define` and `define-macro` special forms
// themselves are reached only from where definitions aren't allowed, and
// panic.
Value *perform_define(GC *gc, Closure *closure, Value *args, bool top_level);
Value *perform_define_macro(GC *gc, Closure *closure, Value *args, bool top_level);

// Check a `define` / `define-macro` form's tail `args` (arity, a symbol name
// that is no literal or `_`), panicking with the form's own message, and
// return the name symbol.
Value *check_define_args(GC *gc, Value *args);
Value *check_define_macro_args(GC *gc, Value *args);

// Check the tail `args` of a `let` form: a list of bindings, each a list of a
// name (or a destructuring pattern) and a value. Panics with `let`'s own
// message, at the binding, if it isn't. The expander calls it, and checks for
// special forms' names and repeated ones itself; intrinsic_let checks nothing.
void check_let_args(GC *gc, Value *args);

// Quoting. The evaluator calls the first two itself, without looking the name
// up; the last two are reached only outside a template, and panic.
Value *intrinsic_quote(GC *gc, Closure *closure, Value *args);
Value *intrinsic_quasiquote(GC *gc, Closure *closure, Value *args);
Value *intrinsic_unquote(GC *gc, Closure *closure, Value *args);
Value *intrinsic_unquote_splicing(GC *gc, Closure *closure, Value *args);

// Boolean operators
Value *intrinsic_and(GC *gc, Closure *closure, Value *args);
Value *intrinsic_or(GC *gc, Closure *closure, Value *args);
Value *intrinsic_not(GC *gc, Closure *closure, Value *args);

// Arithmetic intrinsics
Value *intrinsic_add(GC *gc, Closure *closure, Value *args);
Value *intrinsic_sub(GC *gc, Closure *closure, Value *args);
Value *intrinsic_mul(GC *gc, Closure *closure, Value *args);
Value *intrinsic_div(GC *gc, Closure *closure, Value *args);
Value *intrinsic_divmod(GC *gc, Closure *closure, Value *args);
Value *intrinsic_floor_div(GC *gc, Closure *closure, Value *args);
Value *intrinsic_floor_mod(GC *gc, Closure *closure, Value *args);

// Comparison intrinsics
Value *intrinsic_eq(GC *gc, Closure *closure, Value *args);
Value *intrinsic_lt(GC *gc, Closure *closure, Value *args);
Value *intrinsic_lt_eq(GC *gc, Closure *closure, Value *args);
Value *intrinsic_gt(GC *gc, Closure *closure, Value *args);
Value *intrinsic_gt_eq(GC *gc, Closure *closure, Value *args);

// List intrinsics
Value *intrinsic_car(GC *gc, Closure *closure, Value *args);
Value *intrinsic_cdr(GC *gc, Closure *closure, Value *args);
Value *intrinsic_cons(GC *gc, Closure *closure, Value *args);
Value *intrinsic_list(GC *gc, Closure *closure, Value *args);
Value *intrinsic_apply(GC *gc, Closure *closure, Value *args);

// Symbol generation
Value *intrinsic_gensym(GC *gc, Closure *closure, Value *args);
Value *intrinsic_unique(GC *gc, Closure *closure, Value *args);
Value *intrinsic_expand_macro_once(GC *gc, Closure *closure, Value *args);
Value *intrinsic_expand_macro(GC *gc, Closure *closure, Value *args);

// Type predicates
Value *intrinsic_is_list(GC *gc, Closure *closure, Value *args);
Value *intrinsic_is_int(GC *gc, Closure *closure, Value *args);
Value *intrinsic_is_float(GC *gc, Closure *closure, Value *args);
Value *intrinsic_is_boolean(GC *gc, Closure *closure, Value *args);
Value *intrinsic_is_string(GC *gc, Closure *closure, Value *args);
Value *intrinsic_is_symbol(GC *gc, Closure *closure, Value *args);
Value *intrinsic_is_function(GC *gc, Closure *closure, Value *args);
Value *intrinsic_is_macro(GC *gc, Closure *closure, Value *args);
Value *intrinsic_is_special_form(GC *gc, Closure *closure, Value *args);
Value *intrinsic_is_nil(GC * gc, Closure *closure, Value *args);

// File I/O
Value *intrinsic_load_file(GC *gc, Closure *closure, Value *args);
Value *intrinsic_eval_string(GC *gc, Closure *closure, Value *args);  // %eval-string

// Output
Value *intrinsic_print(GC *gc, Closure *closure, Value *args);
Value *intrinsic_write(GC *gc, Closure *closure, Value *args);
void intrinsic_set_print_stream(FILE *stream);  // NULL restores stdout (used by tests)
FILE *intrinsic_print_stream(void);  // where print/write (and doc) write

// Panics (see panic.h)
Value *intrinsic_panic(GC *gc, Closure *closure, Value *args);
Value *intrinsic_panic_with_status(GC *gc, Closure *closure, Value *args);

// Process (see program_args.h)
Value *intrinsic_command_line_args(GC *gc, Closure *closure, Value *args);
Value *intrinsic_exit(GC *gc, Closure *closure, Value *args);

// Variable access

// Sequencing
Value *intrinsic_begin(GC *gc, Closure *closure, Value *args);

// Type constructors
Value *intrinsic_int(GC *gc, Closure *closure, Value *args);
Value *intrinsic_truncate(GC *gc, Closure *closure, Value *args);
Value *intrinsic_floor(GC *gc, Closure *closure, Value *args);
Value *intrinsic_ceiling(GC *gc, Closure *closure, Value *args);
Value *intrinsic_round(GC *gc, Closure *closure, Value *args);
Value *intrinsic_float(GC *gc, Closure *closure, Value *args);
Value *intrinsic_string(GC *gc, Closure *closure, Value *args);
Value *intrinsic_symbol(GC *gc, Closure *closure, Value *args);

// Whole-file I/O
Value *intrinsic_read_file(GC *gc, Closure *closure, Value *args);
Value *intrinsic_write_file(GC *gc, Closure *closure, Value *args);

// Module system
Value *intrinsic_import(GC *gc, Closure *closure, Value *args);  // intrinsics_module.c
Value *intrinsic_export(GC *gc, Closure *closure, Value *args);
Value *intrinsic_list_directory(GC *gc, Closure *closure, Value *args);

// Pattern matching
Value *intrinsic_match(GC *gc, Closure *closure, Value *args);

// Reader (intrinsics_read.c): the parser as data-returning functions
Value *intrinsic_read(GC *gc, Closure *closure, Value *args);
Value *intrinsic_read_many(GC *gc, Closure *closure, Value *args);
Value *intrinsic_source_position(GC *gc, Closure *closure, Value *args);  // %source-position

// Evaluation contexts (intrinsics_eval.c): `%make-eval-env`, `%eval`
Value *intrinsic_make_eval_env(GC *gc, Closure *closure, Value *args);
Value *intrinsic_eval(GC *gc, Closure *closure, Value *args);

// Dicts and sets (intrinsics_dict.c)
extern Value *MISSING;  // the `missing` symbol: what `get` returns for an absent key
Value *intrinsic_dict(GC *gc, Closure *closure, Value *args);  // special form
Value *intrinsic_set(GC *gc, Closure *closure, Value *args);
Value *intrinsic_get(GC *gc, Closure *closure, Value *args);
Value *intrinsic_assoc(GC *gc, Closure *closure, Value *args);
Value *intrinsic_dissoc(GC *gc, Closure *closure, Value *args);
Value *intrinsic_contains(GC *gc, Closure *closure, Value *args);
Value *intrinsic_count(GC *gc, Closure *closure, Value *args);
Value *intrinsic_set_add(GC *gc, Closure *closure, Value *args);
Value *intrinsic_set_remove(GC *gc, Closure *closure, Value *args);
Value *intrinsic_union(GC *gc, Closure *closure, Value *args);
Value *intrinsic_intersection(GC *gc, Closure *closure, Value *args);
Value *intrinsic_difference(GC *gc, Closure *closure, Value *args);
Value *intrinsic_keys(GC *gc, Closure *closure, Value *args);
Value *intrinsic_values(GC *gc, Closure *closure, Value *args);
Value *intrinsic_entries(GC *gc, Closure *closure, Value *args);
Value *intrinsic_members(GC *gc, Closure *closure, Value *args);
Value *intrinsic_is_dict(GC *gc, Closure *closure, Value *args);
Value *intrinsic_is_set(GC *gc, Closure *closure, Value *args);
// The trie hash of `key`, after checking it can be a key at all. `role` is
// "dict key" or "set member".
uint64_t checked_hash(GC *gc, const char *name, const char *role, Value *key);

// Strings (intrinsics_string.c)
int string_compare(Value *a, Value *b);  // bytewise: -1, 0 or 1
Value *intrinsic_byte(GC *gc, Closure *closure, Value *args);
Value *intrinsic_slice(GC *gc, Closure *closure, Value *args);
Value *intrinsic_find(GC *gc, Closure *closure, Value *args);
Value *intrinsic_starts_with(GC *gc, Closure *closure, Value *args);
Value *intrinsic_ends_with(GC *gc, Closure *closure, Value *args);
Value *intrinsic_parse_int(GC *gc, Closure *closure, Value *args);
Value *intrinsic_bytes(GC *gc, Closure *closure, Value *args);
Value *intrinsic_from_bytes(GC *gc, Closure *closure, Value *args);
Value *intrinsic_join(GC *gc, Closure *closure, Value *args);
Value *intrinsic_repr(GC *gc, Closure *closure, Value *args);

// Panic if `target`, about to be bound, is a reader literal (`true`, `nil`,
// `inf`, ...) or an interned symbol spelled like a reserved word (#93). Every
// binding form calls it (intrinsics_forms.c, intrinsics_module.c), and also
// reject_special_form_binding (eval/body.h).
void reject_literal_binding(Value *target);
