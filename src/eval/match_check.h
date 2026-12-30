#pragma once

// Whether a `match` that names constructors covers every variant (#409).

#include "gc/gc.h"
#include "types/value.h"

// Panic if the clauses `clauses` of a `match`, expanded, so with constructors in
// place of their names in the patterns (eval/body.c), leave out a case:
//
// - Where some pattern names a constructor, every constructor of its type must
//   be covered.
// - A constructor pattern's fields must be covered whatever they hold: a
//   literal or a value pattern (`,expr`) there needs something for the rest,
//   and a list pattern one for every other length.
// - Around constructor patterns, lists are taken as tuples: a list pattern
//   there needs none for other lengths, nor a literal one for other values.
//
// Constructors, lists and both booleans each count as complete by themselves,
// though a value could be of another type: only a literal beside them says so.
//
// A malformed clause or pattern is left for `match` to report.
//
// The message shows a case that is missed. `check` says whether a clause for it
// could be written: it returns NULL if the name of `constructor` means it in the
// `match`, and otherwise what stands in the way and what to do about that, to
// go between "but" and "or add a clause for `_`".
typedef const char *(*ConstructorNameCheck)(GC *gc, Value *constructor, void *ctx);
void check_match_covers(GC *gc, Value *clauses, ConstructorNameCheck check, void *ctx);
