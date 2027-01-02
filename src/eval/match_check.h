#pragma once

// Whether a `match` that names constructors covers every variant (#409).

#include "gc/gc.h"
#include "types/value.h"

// Panic if the clauses `clauses` of a `match`, expanded, so with constructors in
// place of their names in the patterns (eval/body.c), leave out a case:
//
// - Where some pattern names a constructor, every constructor of its type must
//   be covered. "Where" is a position, as in "the second element of a list of
//   two", and is the same in every clause, whatever else a clause asks for: the
//   order of a list's elements or of a constructor's fields makes no difference.
// - A constructor pattern's fields must be covered whatever they hold: a
//   literal or a value pattern (`,expr`) there needs something for the rest,
//   and a list pattern one for every other length.
// - Around constructor patterns, lists are taken as tuples. In each position
//   there, only what some clause accepts must be covered, though in every
//   combination: the lengths of the list patterns, the literals, or anything if
//   some clause has a variable. So `((0 (Some x)) 1)` needs a clause for
//   `(0 (None))`, but none for other numbers or for lists of three.
//
// Constructors, lists and both booleans each count as complete by themselves,
// though a value could be of another type: only a literal in the same position
// says so.
//
// Patterns can combine in so many ways that checking them all would take
// minutes or more. After a second or two the check gives up with a panic that
// asks for a clause for `_`, which makes it immediate.
//
// A malformed clause or pattern is left for `match` to report.
//
// The message shows a case that is missed. `check` says whether a clause for it
// could be written: it returns NULL if the name of `constructor` means it in the
// `match`, and otherwise what stands in the way, with what to do about that in
// `*fix`, both to go in the middle of a sentence.
typedef const char *(*ConstructorNameCheck)(GC *gc, Value *constructor, void *ctx, const char **fix);
void check_match_covers(GC *gc, Value *clauses, ConstructorNameCheck check, void *ctx);
