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

// How many modules the program root `program` has loaded (for tests).
size_t module_loaded_count(GC *gc, Closure *program);
