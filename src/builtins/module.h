#pragma once

#include "types/value.h"
#include "gc/gc.h"
#include <stddef.h>

// The module loader (intrinsics_module.c, #122). `import` and `export` are
// intrinsics (intrinsics.h); this is the one thing the host has to tell it.

// Record that the program running in `root` (a root closure) is the file at
// `path`: its string imports are relative to that file's directory, its
// libraries are in the `lib/` directory beside it, and importing it again
// from a module it imports is a cycle. Without it (the REPL, `-c`), paths
// are relative to the working directory.
void module_set_entry_file(GC *gc, Closure *root, const char *path);

// How many modules the program root `program` has loaded (for tests).
size_t module_loaded_count(GC *gc, Closure *program);
