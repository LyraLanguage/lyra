#pragma once

#include "types/value.h"
#include "gc/gc.h"
#include "types/record.h"
#include <stdbool.h>
#include <stddef.h>

// The module loader (intrinsics_module.c, #122). `import` and `export` are
// intrinsics (intrinsics.h); this is the one thing the host has to tell it.

// A new interpreter's program: a root closure P with the one run of the
// prelude, and a child frame of P for the program's own definitions, which
// is returned and is where the program runs (main.c: a script, `-c` code or
// the REPL). So a user's `(define reverse ...)` shadows the prelude's
// `reverse` for the user's code only, while the prelude's own functions keep
// resolving their helpers in P (#286). The caller roots the result for the
// interpreter's life; P is reachable from it.
Closure *module_new_program(GC *gc);

// A new program sharing the prelude of the program that `closure` belongs
// to: a fresh child frame of the root of `closure`'s chain (P), without
// running the prelude again (#346). A `%make-eval-env` context; a module's
// frame is built the same way. Nothing is ever written into P after
// module_new_program, so every program sees the same prelude.
Closure *module_new_context(GC *gc, Closure *closure);

// Record that the program running in `root` (a program's frame, from
// module_new_program, or a root closure) is the file at
// `path`: its string imports are relative to that file's directory, its
// libraries are in the `lib/` directory beside it, and importing it again
// from a module it imports is a cycle. Without it (the REPL, `-c`), paths
// are relative to the working directory.
void module_set_entry_file(GC *gc, Closure *root, const char *path);

// Running a file directly (main.c, file mode). Its content decides its
// kind (#122, Q20 (d)): only definitions make it a module, anything else a
// script. Evaluate each top-level form of the entry file with
// module_eval_entry_form, which returns whether the form was a definition,
// then call module_finish_entry with whether they all were. For a module
// that calls its `main` with no arguments, if it defines one (a `main` that
// isn't a function panics); a script has run already.
bool module_eval_entry_form(GC *gc, Closure *root, Value *form);
void module_finish_entry(GC *gc, Closure *root, bool is_module);

// `forms` (a list of top-level forms of one unit: a file, a `-c` string or
// a REPL entry) reordered so its literal `import` forms (a list whose head is
// bound to the `import` special form in `closure`) come first, each group in
// its written order (#122, Q25). An `import` inside a top-level `begin` or
// one a macro call expands to isn't literal: it takes effect where it is. Every unit hoists its imports
// before anything else runs, as the compiler will.
Value *module_hoist_imports(GC *gc, Closure *closure, Value *forms);

// Whether `closure` is a top level where definitions go: a program's frame
// (module_new_program, module_new_context), a root closure, or a module's
// frame.
bool module_is_top_level(GC *gc, Closure *closure);

// Defining a name twice at a file's top level is an error (#121); only the
// REPL (and an evaluation context) may redefine. module_track_definitions
// marks `defs` (the top level of a file or `-c` code being run) so that
// module_note_definition, which every top-level definition and import calls
// before binding `name` (a symbol) in `defs`, panics if `defs` already got
// `name` from one. It does nothing for a top level that isn't marked.
void module_track_definitions(GC *gc, Closure *defs);
void module_note_definition(GC *gc, Closure *defs, Value *name);

// A definition covers its whole file (#400). module_declare_file binds each
// name that `forms`, the file's top-level forms, visibly define to
// UNINITIALIZED (eval/closure.h) in `defs`, its top level, unless `defs`
// binds it already. So using one before its definition has run is an error,
// not a read of the prelude's binding. Visibly: by a `define`,
// `define-macro`, `type` (its constructors), `fn` or `import`, or one in a
// top-level `begin`. A `type` form is read then, so a malformed one panics
// before the file runs. What
// another macro call defines isn't known until the call is expanded, so
// whoever expands a top-level form declares it too (module_declare_form),
// before running it. Both do nothing for a top level that isn't marked: the
// REPL and contexts are exempt. But module_declare_form declares a name that a
// macro's template defines for itself (eval/names.h) in any top level.
void module_declare_file(GC *gc, Closure *defs, Value *forms);
void module_declare_form(GC *gc, Closure *defs, Value *form);

// The prelude's names that the code of the file with the top level `defs`
// mentions so far: a list of symbols, each at its first mention, which the
// expander (eval/body.c) keeps up to date. NULL for a top level that isn't
// marked. If a macro call further down the file defines one of them,
// module_declare_form panics: the code above meant the built-in, and what
// the call defines couldn't be known (#400, Q1).
Value *module_mentions(GC *gc, Closure *defs);
void module_set_mentions(GC *gc, Closure *defs, Value *names);

// The type that `form`, a `type` form of the file with the top level `defs`, was
// read as when it was declared, or NULL if it wasn't: `defs` isn't marked.
RecordType *module_declared_type(GC *gc, Closure *defs, Value *form);

// The constructor called `name` of a type that the file with the top level `defs`
// is known to define, whose `type` form may not have run yet, or NULL.
Value *module_declared_constructor(GC *gc, Closure *defs, const UT_string *key);

// The pattern of a `match` in the file with the top level `defs` uses `name`,
// which is no constructor as far as is known. If it turns out to be one, that is
// an error, since the pattern means something else then. Does nothing if `defs`
// isn't marked.
void module_note_pattern_name(GC *gc, Closure *defs, Value *name);

// Keep `type`, which the top level `defs` defines, under its name for messages, in
// place of an earlier one of that name.
void module_keep_type(GC *gc, Closure *defs, RecordType *type);

// What to add to the message that the variable `name`, used in `closure`, is
// undefined: that it is a type, with its constructors, or "" if it isn't one. The
// text lasts until the next allocation.
const char *module_type_note(GC *gc, Closure *closure, Value *name);

// module_note_definition for a type's name, which is apart from the names of
// variables: a file can define a type `Point` and a constructor `Point`.
void module_note_type(GC *gc, Closure *defs, Value *name);

// What identifies the file with the top level `defs`, a string, or NULL for the
// REPL, `-c` and contexts. A type is identified by it and the type's name.
Value *module_file_id(GC *gc, Closure *defs);

// How many modules the program root `program` has loaded (for tests).
size_t module_loaded_count(GC *gc, Closure *program);
