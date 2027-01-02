#pragma once

#include "types/value.h"

#include "eval/closure.h"
#include "panic/panic.h"

// Apply `callable` to `arguments` (already evaluated for a function,
// unevaluated for a macro) and return the result. Defined in eval.c, as the
// entry into the evaluator's tail-call loop. An intrinsic that wants this
// call in its own tail position returns apply_tail(...) instead (eval.h).
Value *call(GC *gc, Closure *closure, Callable *callable, Value *arguments);

// Bind a derived callable's processed parameter list to `args` in `closure`
// (destructuring, variadics). Panics on an arity or destructuring mismatch.
void assign_args(GC *gc, Closure *closure, Value *params, Value *args, const char *callee);

// The operand `x` of the spread form `(%spread x)` (reader_is_spread in
// reader/parser.h), panicking if the form doesn't have exactly one: only a
// hand-written `(%spread)` or `(%spread a b)` can.
Value *spread_operand(Value *form);

// True for a `_` or `*_` entry of a processed parameter list: a throwaway
// that takes its argument(s) but binds no name and uses no frame slot.
bool is_throwaway_param(Value *param);

// The number of names a processed parameter list binds (destructuring
// patterns counted by their leaves): the inline slots its call frame needs.
size_t count_param_slots(Value *params);

// How many values `params`, a processed parameter list or pattern, takes;
// `*at_least` if a rest parameter takes any more.
int count_params(Value *params, bool *at_least);

// A new frame under `parent`, sized for `params` plus `extra_slots` (the
// body's definitions, Derived.local_count), with `args` bound to them
// (assign_args).
Closure *bind_args(GC *gc, Closure *parent, Value *params, Value *args, size_t extra_slots, const char *callee);

// Run derived macro `macro`'s body against the (unevaluated) arguments of
// the call `form`, written in `closure`, in a child of its definition closure and return the
// expansion, without evaluating it. If `form` has a source position, the
// expansion gets an expansion record (types/srcpos.h), the transformer runs
// with it as srcpos_expanding, and the expansion's unpositioned lists and
// symbols are replaced by copies positioned at the call (srcpos_stamp_expansion).
// `*record` gets the id of that record, or 0. Doesn't count towards the limit:
// expand_one_level does.
Value *expand_derived_macro(GC *gc, Closure *closure, Callable *macro, Value *form, uint32_t *record);

// How deep macro expansion may go (#370). An expansion that never ends always
// goes ever deeper, along a chain at one position or nested in itself.
#define EXPANSION_DEPTH_MAX 1024

// How many expansions some code came out of, one inside or after the other.
// It belongs to the code, not to the interpreter: calls side by side don't
// add up, and code that runs while other code is expanded starts at zero.
//
// For the panic, the levels are split into runs, each belonging to a call the
// user wrote: a call from a template is in the run of the call whose
// expansion it is in, and a call the user wrote in that one's arguments
// starts a run of its own. The panic blames the longest run. A macro that
// calls itself keeps its run going, whatever it repeats of its arguments on
// the way, while the calls in those arguments make short runs.
typedef struct ExpansionDepth {
    uint32_t levels;
    uint32_t run_levels;      // those of the current run
    uint32_t longest_levels;  // those of the longest run before it, 0 if none
    uint32_t run;             // the expansion record (types/srcpos.h) of the current run's first call
    uint32_t longest;         // that of the longest run before it
    SrcLoc call;              // where the current run's first call is
} ExpansionDepth;

// expand_derived_macro for a call that came out of `*depth` expansions, which
// becomes the expansion's own depth. Panics at EXPANSION_DEPTH_MAX.
Value *expand_one_level(GC *gc, Closure *closure, Callable *macro, Value *form, ExpansionDepth *depth);

// Expand `form` one step if its head is a symbol bound (in `closure`) to a
// derived macro. Anything else -- atoms, nil, non-macro heads, intrinsic
// macros/special forms -- is returned unchanged. `*expanded` (may be NULL)
// reports whether an expansion happened. Returns NULL on expansion error.
Value *macroexpand_1(GC *gc, Closure *closure, Value *form, bool *expanded);

// Repeatedly apply macroexpand_1 at the head until the form is no longer a
// derived-macro call, at most EXPANSION_DEPTH_MAX times: then it panics.
// Subforms are not expanded.
Value *macroexpand(GC *gc, Closure *closure, Value *form, bool *expanded);

// Macros (and special forms) are compile-time only (#120): one is used by
// writing its name at the head of a call, never applied at run time. Panics
// for an attempt to apply `macro` anyway (`apply` on one, or a call whose head
// expression evaluated to one); `prefix` starts the message, e.g. "apply: ".
LYRA_NORETURN void panic_macro_as_value(const char *prefix, Callable *macro);

// panic_macro_as_value for a call whose head is a local (a parameter, a
// pattern variable or a name a body defines) holding a macro or special
// form: the message says so, since under the macro's own name, e.g.
// `(define f (k))` in a body, then `(f 3)` (#341), it looks like a call by
// name.
LYRA_NORETURN void panic_macro_in_local(Callable *macro);

// Whether `symbol` is the name `macro` was defined under (Callable.name), or
// that name as a template wrote it (eval/names.h). A macro reached through an
// alias is a run-time value (#120).
bool is_macro_own_name(Callable *macro, Value *symbol);
