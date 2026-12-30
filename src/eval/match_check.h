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
// A malformed clause or pattern is left for `match` to report.
void check_match_covers(GC *gc, Value *clauses);
