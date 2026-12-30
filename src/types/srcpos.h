#pragma once

// Source positions that survive macro expansion (#66, option (c)).
//
// Every Value can carry where it was written, stored in struct padding so it
// costs no memory on 64-bit targets:
//   - `Value.pos` (value.h): line and column, packed into 32 bits; 0 = none.
//   - `GCObject.source` (the Value's header): which named source the line
//     and column are in (a file path), 0 = unnamed (`-c` code, the REPL,
//     `read` strings).
//   - `GCObject.expansion`: 0 for a form written in the source, otherwise the
//     id of the macro expansion that produced the value. The expansion table
//     records each expansion's macro name, the position of its call, and so
//     on outwards (the call form's own expansion), which gives the
//     "in expansion of `m` at ..." lines of a panic.
//
// Who writes positions:
//   - The reader stamps every value it reads (reader/parser.c), except while
//     reading the prelude, so prelude code has none and errors in it are
//     reported at the user's call instead.
//   - Quasiquote gives each list it builds its template's position, and
//     inside a macro's transformer, copies each positioned template symbol,
//     so the copy carries the current expansion (eval/eval.c).
//   - When a transformer returns, expand_derived_macro replaces the parts of
//     the expansion that have no position (lists and symbols) with copies
//     carrying the call's position and the new expansion id
//     (srcpos_stamp_expansion), so code a macro builds with `cons`/`list`
//     falls back to the call site. Copies, not in-place stamps: those parts
//     may be shared with other code or data, which must not pick up this
//     call's position.
//   - Where the macro expander copies code around an expansion, the copies
//     keep the original's positions (eval/body.c). Other list operations make
//     values without one.
//
// Positions are never part of a value: `=`, hashing and `repr` ignore them.
//
// Panics: `run` tracks the innermost positioned form being evaluated
// (srcpos_current) and expand_derived_macro the expansion whose transformer
// is running (srcpos_expanding). A panic formats both into its location
// lines (srcpos_format_location, called from panic.c, which never
// allocates), and a panic handler restores them to their values when it
// was installed.

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "types/value.h"

// Packing of Value.pos: line << SRCPOS_COLUMN_BITS | column. A line past
// SRCPOS_MAX_LINE gets no position; a column past SRCPOS_MAX_COLUMN is
// stored as SRCPOS_MAX_COLUMN.
#define SRCPOS_COLUMN_BITS 12
#define SRCPOS_MAX_COLUMN ((1u << SRCPOS_COLUMN_BITS) - 1)
#define SRCPOS_MAX_LINE ((1u << (32 - SRCPOS_COLUMN_BITS)) - 1)

// A value's whole position. All zero means none.
typedef struct SrcLoc {
    uint32_t pos;        // Value.pos
    uint32_t expansion;  // GCObject.expansion
    uint16_t source;     // GCObject.source
} SrcLoc;

static inline uint32_t srcpos_make(size_t line, size_t column) {
    if (line == 0 || line > SRCPOS_MAX_LINE) return 0;
    if (column > SRCPOS_MAX_COLUMN) column = SRCPOS_MAX_COLUMN;
    return (uint32_t)line << SRCPOS_COLUMN_BITS | (uint32_t)column;
}

static inline size_t srcpos_line(uint32_t pos) {
    return pos >> SRCPOS_COLUMN_BITS;
}

static inline size_t srcpos_column(uint32_t pos) {
    return pos & SRCPOS_MAX_COLUMN;
}

// The position of `v`. Only a GC-allocated Value can have one (srcpos_set
// never writes a static), so a nonzero `pos` means `v` has a header.
static inline SrcLoc srcpos_of(const Value *v) {
    SrcLoc loc = {0, 0, 0};
    if (v->pos != 0) {
        const GCObject *header = (const GCObject *)v - 1;
        loc.pos = v->pos;
        loc.expansion = header->expansion;
        loc.source = header->source;
    }
    return loc;
}

// Give `v` the position `loc`. Does nothing to the statics (nil, true,
// false, missing), which are shared and have no header.
void srcpos_set(Value *v, SrcLoc loc);

// The id of the source named `name` (a file path), registering it on first
// use. Ids are never reused, and the same name always gets the same id, so
// the table grows only with distinct names. 0 (unnamed) if the table is full.
uint16_t srcpos_source_id(const char *name);

// The name registered for `id`, or NULL for 0 or an unknown id.
const char *srcpos_source_name(uint16_t id);

// The most records one expansion chain keeps. Opening an expansion inside a
// chain this deep drops the chain's outermost record, so a macro that
// re-expands itself (a loop) stops growing the table after this many
// iterations (#288), at the cost of an approximate count past the lines a
// panic prints ("... and at least N more expansions").
#define SRCPOS_EXPANSION_DEPTH_MAX 256

// Record that macro `name` (its print name) is being expanded at the call
// whose position is `call_site`, and return the expansion's id. A record
// identical to an existing one (same name, call position and enclosing
// chain) gets the existing id, so re-expanding the same code (`%eval` of the
// same form in a loop) doesn't grow the table. 0 (no expansion) only if the
// table is full, after 2^32 - 1 records.
uint32_t srcpos_open_expansion(const char *name, SrcLoc call_site);

// The macro name recorded for expansion `id`, with its call's position in
// `*call_site`; NULL, and `*call_site` unchanged, if there is no such record.
const char *srcpos_expansion_call(uint32_t id, SrcLoc *call_site);

// `expansion` with every list cell and symbol that has no position replaced
// by a copy positioned at `loc`, walking into lists. Values that already
// have a position (the caller's arguments, template output) are kept and not
// walked into; other unpositioned atoms are kept as they are. Never changes
// an existing value, because an unpositioned one may be shared: a list held
// in a global, a symbol in a prelude macro's template. Returns `expansion`
// itself if nothing needed a position (or `loc` has none). Allocates.
Value *srcpos_stamp_expansion(GC *gc, Value *expansion, SrcLoc loc);

// ---- Dynamic state, for panic locations ----

// The innermost positioned form `run` is evaluating; all zero if none.
extern SrcLoc srcpos_current;

// The expansion whose transformer is running, 0 if none.
extern uint32_t srcpos_expanding;

// Write the location lines of a panic raised now into `buf` (capacity
// `cap`, always NUL-terminated): "  at <where>", then one
// "  in expansion of `m` at <where>" per enclosing expansion, then
// "  while expanding `m` at <where>" if a transformer is running. Each chain
// of expansion lines stops after 32 with "  ... and N more expansions" (or
// "at least N" if the chain was cut at SRCPOS_EXPANSION_DEPTH_MAX). Lines are
// separated by '\n' with none after the last; empty if nothing is known.
// Never allocates. Returns the length written.
size_t srcpos_format_location(char *buf, size_t cap);

// Format one position as it appears in those lines: "FILE:LINE:COLUMN" for
// a named source, "line LINE, column COLUMN" otherwise. For tests.
size_t srcpos_format_where(char *buf, size_t cap, SrcLoc loc);

// " (first at WHERE)" for the position of `first`, the earlier of two uses of
// a name, or "" if it has none. For messages.
void srcpos_format_first(char *buf, size_t cap, Value *first);

// How many expansion records exist (for tests of the table's growth).
size_t srcpos_expansion_count(void);
