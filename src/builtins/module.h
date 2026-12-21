#pragma once

#include "types/value.h"
#include "gc/gc.h"
#include <stdbool.h>
#include <stddef.h>

// The module loader (intrinsics_module.c, #122). `import` and `export` are
// intrinsics (intrinsics.h); this is the one thing the host has to tell it.

// Record that the program running in `root` (a root closure) is the file at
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

// Whether `closure` is a top level where definitions go: a program root (no
// parent) or a module's frame.
bool module_is_top_level(GC *gc, Closure *closure);

// Defining a name twice at a file's top level is an error (#121); only the
// REPL (and an evaluation context) may redefine. module_track_definitions
// marks `defs` (the top level of a file or `-c` code being run) so that
// module_note_definition, which every top-level definition and import calls
// before binding `name` (a symbol) in `defs`, panics if `defs` already got
// `name` from one. It does nothing for a top level that isn't marked.
void module_track_definitions(GC *gc, Closure *defs);
void module_note_definition(GC *gc, Closure *defs, Value *name);

// How many modules the program root `program` has loaded (for tests).
size_t module_loaded_count(GC *gc, Closure *program);
