#include "types/srcpos.h"
#include "gc/gc.h"
#include "panic/stack_guard.h"
#include "types/list.h"
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <uthash.h>

// Process-wide tables: positions are plain numbers in values, so every
// interpreter (GC) in the process shares one set of ids. Neither table holds
// GC pointers. Their memory lives until the process exits.

SrcLoc srcpos_current = {0, 0, 0};
uint32_t srcpos_expanding = 0;

static void *checked_alloc(void *p) {
    if (!p) {
        fputs("lyra: out of memory recording source positions\n", stderr);
        abort();
    }
    return p;
}

// ---- Interned names: source paths and macro names --------------------------

typedef struct Name {
    char *text;        // the hash key
    uint32_t id;       // index into `names`, from 1
    UT_hash_handle hh;
} Name;

static Name *names_by_text = NULL;
static const char **names = NULL;  // names[id]; names[0] unused
static size_t names_count = 1;
static size_t names_capacity = 0;

static uint32_t intern_name(const char *text) {
    Name *found;
    HASH_FIND_STR(names_by_text, text, found);
    if (found) return found->id;
    if (names_count >= names_capacity) {
        size_t capacity = names_capacity ? names_capacity * 2 : 64;
        names = checked_alloc(realloc((void *)names, capacity * sizeof *names));
        names_capacity = capacity;
    }
    Name *name = checked_alloc(malloc(sizeof *name));
    size_t length = strlen(text);
    name->text = checked_alloc(malloc(length + 1));
    memcpy(name->text, text, length + 1);
    name->id = (uint32_t)names_count;
    names[names_count++] = name->text;
    HASH_ADD_KEYPTR(hh, names_by_text, name->text, length, name);
    return name->id;
}

static const char *name_text(uint32_t id) {
    return id != 0 && id < names_count ? names[id] : NULL;
}

// Source ids share the name table but must fit GCObject.source (16 bits).
uint16_t srcpos_source_id(const char *name) {
    uint32_t id = intern_name(name);
    return id <= UINT16_MAX ? (uint16_t)id : 0;
}

const char *srcpos_source_name(uint16_t id) {
    return name_text(id);
}

// ---- Values ------------------------------------------------------------------

void srcpos_set(Value *v, SrcLoc loc) {
    if (gc_is_static_value(v)) return;
    GCObject *header = (GCObject *)v - 1;
    v->pos = loc.pos;
    header->expansion = loc.expansion;
    header->source = loc.source;
}

// ---- Expansion records ---------------------------------------------------------

// One macro expansion. The key fields come first and are compared as bytes
// for deduplication, so records are zeroed before they are filled in.
//
// A chain (a record, its parent, and so on outwards) holds at most
// SRCPOS_EXPANSION_DEPTH_MAX records. Opening an expansion inside a full
// chain drops the chain's outermost record instead: the new record's parent
// is a copy of the old chain without it (`trimmed`), and every record of such
// a copy is marked `truncated`. A macro that re-expands itself would
// otherwise get a new record per iteration, since each has a new parent
// (#288); with the cap its chains repeat after the first
// SRCPOS_EXPANSION_DEPTH_MAX iterations and deduplication finds them. Panics
// print only the innermost CHAIN_MAX records, which the cap keeps exact.
typedef struct Expansion {
    uint32_t name;            // the macro's print name (intern_name)
    uint32_t call_pos;        // the call form's position...
    uint32_t call_expansion;  // ...the expansion it came from (the parent)...
    uint16_t call_source;     // ...and its source
    uint16_t truncated;       // 1 if outer records were dropped (always 0 or 1)
    uint32_t id;
    uint32_t depth;           // records in the chain from this one out, >= 1
    uint32_t trimmed;         // the chain minus its outermost record, or TRIMMED_UNKNOWN
    UT_hash_handle hh;
} Expansion;

#define EXPANSION_KEY_SIZE (offsetof(Expansion, truncated) + sizeof(uint16_t))
#define TRIMMED_UNKNOWN UINT32_MAX

_Static_assert(SRCPOS_EXPANSION_DEPTH_MAX >= 2, "a trimmed chain must keep a record");

static Expansion *expansions_by_key = NULL;
static Expansion **expansions = NULL;  // expansions[id]; [0] unused
static size_t expansions_count = 1;
static size_t expansions_capacity = 0;

static Expansion *expansion_record(uint32_t id) {
    return id != 0 && id < expansions_count ? expansions[id] : NULL;
}

// The id of the record with these key fields, adding it if there is none.
// 0 if the table is full: ids must fit GCObject.expansion (32 bits).
static uint32_t intern_expansion(uint32_t name, uint32_t call_pos, uint16_t call_source,
                                 uint32_t parent, bool truncated) {
    Expansion key;
    memset(&key, 0, sizeof key);
    key.name = name;
    key.call_pos = call_pos;
    key.call_expansion = parent;
    key.call_source = call_source;
    key.truncated = truncated ? 1 : 0;

    Expansion *found;
    HASH_FIND(hh, expansions_by_key, &key, EXPANSION_KEY_SIZE, found);
    if (found) return found->id;
    if (expansions_count >= UINT32_MAX) return 0;

    if (expansions_count >= expansions_capacity) {
        size_t capacity = expansions_capacity ? expansions_capacity * 2 : 64;
        expansions = checked_alloc(realloc(expansions, capacity * sizeof *expansions));
        expansions_capacity = capacity;
    }
    const Expansion *parent_record = expansion_record(parent);
    Expansion *record = checked_alloc(malloc(sizeof *record));
    *record = key;
    record->id = (uint32_t)expansions_count;
    record->depth = parent_record ? parent_record->depth + 1 : 1;
    record->trimmed = TRIMMED_UNKNOWN;
    expansions[expansions_count++] = record;
    HASH_ADD(hh, expansions_by_key, name, EXPANSION_KEY_SIZE, record);
    return record->id;
}

// The chain starting at `id` without its outermost record, as a truncated
// chain (0 if `id` is the outermost). Memoized in the record, so a loop
// computes each one once; the recursion is at most SRCPOS_EXPANSION_DEPTH_MAX
// deep.
static uint32_t trimmed_chain(uint32_t id) {
    Expansion *e = expansion_record(id);
    if (e == NULL || e->call_expansion == 0) return 0;
    if (e->trimmed != TRIMMED_UNKNOWN) return e->trimmed;
    uint32_t parent = trimmed_chain(e->call_expansion);
    uint32_t trimmed = intern_expansion(e->name, e->call_pos, e->call_source, parent, true);
    e->trimmed = trimmed;  // records are separate allocations: `e` is still valid
    return trimmed;
}

uint32_t srcpos_open_expansion(const char *name, SrcLoc call_site) {
    uint32_t parent = call_site.expansion;
    const Expansion *parent_record = expansion_record(parent);
    bool truncated = parent_record != NULL && parent_record->truncated;
    if (parent_record != NULL && parent_record->depth >= SRCPOS_EXPANSION_DEPTH_MAX) {
        parent = trimmed_chain(parent);
        truncated = true;
    }
    return intern_expansion(intern_name(name), call_site.pos, call_site.source, parent, truncated);
}

const char *srcpos_expansion_call(uint32_t id, SrcLoc *call_site) {
    const Expansion *e = expansion_record(id);
    if (e == NULL) return NULL;
    call_site->pos = e->call_pos;
    call_site->expansion = e->call_expansion;
    call_site->source = e->call_source;
    return name_text(e->name);
}

size_t srcpos_expansion_count(void) {
    return expansions_count - 1;
}

// Copies rather than stamps in place: an unpositioned value in an expansion
// may be shared (a list held in a global, a symbol in a prelude macro's
// template), and stamping it would give every later expansion this call's
// position, since only values without one are stamped (#266 review).
Value *srcpos_stamp_expansion(GC *gc, Value *expansion, SrcLoc loc) {
    // Recursion follows the nesting of the expansion, which the program
    // controls.
    stack_guard_check();
    if (loc.pos == 0 || expansion->pos != 0 || gc_is_static_value(expansion)) return expansion;
    if (expansion->type == TYPE_SYMBOL) {
        Value *copy = gc_alloc_value(gc, TYPE_SYMBOL, expansion->data);
        srcpos_set(copy, loc);
        return copy;
    }
    if (expansion->type != TYPE_CONS) return expansion;  // other atoms: shared, unpositioned

    // Copy the spine up to the first cell that has a position (a tail taken
    // from elsewhere), which is shared, like a nil or dotted end. `expansion`
    // keeps every cell still to be copied alive, `result` the copy.
    Value *result = NULL;
    Value *end = NULL;
    size_t roots = gc_root_depth(gc);
    GC_ROOT(gc, expansion);
    GC_ROOT(gc, result);
    Value *cell = expansion;
    while (cell->type == TYPE_CONS && !is_nil(cell) && (cell == expansion || cell->pos == 0)) {
        Value *item = srcpos_stamp_expansion(gc, list_head(cell), loc);
        Value *copy = gc_alloc_cons_value(gc, item, NIL);  // keeps item alive
        srcpos_set(copy, loc);
        if (result == NULL) {
            result = copy;
        } else {
            end->data.as_cons->cdr = copy;
        }
        end = copy;
        cell = list_tail(cell);
    }
    end->data.as_cons->cdr = cell;
    gc_root_restore(gc, roots);
    return result;
}

// ---- Formatting ----------------------------------------------------------------

// Append to a fixed buffer, keeping it NUL-terminated and never overrunning.
typedef struct Out {
    char *buf;
    size_t cap;
    size_t len;
} Out;

static void out_printf(Out *out, const char *fmt, ...) {
    if (out->cap == 0 || out->len >= out->cap - 1) return;
    va_list args;
    va_start(args, fmt);
    int n = vsnprintf(out->buf + out->len, out->cap - out->len, fmt, args);
    va_end(args);
    if (n < 0) return;
    out->len += (size_t)n;
    if (out->len > out->cap - 1) out->len = out->cap - 1;
}

static void out_where(Out *out, uint32_t pos, uint16_t source) {
    const char *name = srcpos_source_name(source);
    if (name) {
        out_printf(out, "%s:%zu:%zu", name, srcpos_line(pos), srcpos_column(pos));
    } else {
        out_printf(out, "line %zu, column %zu", srcpos_line(pos), srcpos_column(pos));
    }
}

size_t srcpos_format_where(char *buf, size_t cap, SrcLoc loc) {
    Out out = {buf, cap, 0};
    if (cap > 0) buf[0] = '\0';
    out_where(&out, loc.pos, loc.source);
    return out.len;
}

// The most expansion lines one chain prints; the rest are counted.
#define CHAIN_MAX 32

_Static_assert(SRCPOS_EXPANSION_DEPTH_MAX > CHAIN_MAX, "the lines a panic prints must be exact");

static void out_line_start(Out *out) {
    if (out->len > 0) out_printf(out, "\n");
    out_printf(out, "  ");
}

// "<verb> `m` at <call site>" for expansion `id`, then "in expansion of"
// for each enclosing one, at most CHAIN_MAX lines, then a count of the rest.
// The count comes from the record's depth, so a panic never walks the whole
// chain. A truncated chain dropped records the count can't know, so it says
// "at least".
static void out_chain(Out *out, uint32_t id, const char *verb) {
    const Expansion *first = expansion_record(id);
    if (first == NULL) return;
    const Expansion *e = first;
    for (size_t shown = 0; e != NULL && shown < CHAIN_MAX; shown++) {
        out_line_start(out);
        out_printf(out, "%s `%s`", shown == 0 ? verb : "in expansion of", name_text(e->name));
        if (e->call_pos != 0) {
            out_printf(out, " at ");
            out_where(out, e->call_pos, e->call_source);
        }
        e = expansion_record(e->call_expansion);
    }
    size_t more = e != NULL ? e->depth : 0;
    if (first->truncated) {
        more++;
        out_line_start(out);
        out_printf(out, "... and at least %zu more expansion%s", more, more == 1 ? "" : "s");
    } else if (more > 0) {
        out_line_start(out);
        out_printf(out, "... and %zu more expansion%s", more, more == 1 ? "" : "s");
    }
}

size_t srcpos_format_location(char *buf, size_t cap) {
    Out out = {buf, cap, 0};
    if (cap > 0) buf[0] = '\0';
    SrcLoc here = srcpos_current;
    if (here.pos != 0) {
        out_line_start(&out);
        out_printf(&out, "at ");
        out_where(&out, here.pos, here.source);
        out_chain(&out, here.expansion, "in expansion of");
    }
    out_chain(&out, srcpos_expanding, "while expanding");
    return out.len;
}

void srcpos_format_first(char *buf, size_t cap, Value *first) {
    buf[0] = '\0';
    SrcLoc loc = srcpos_of(first);
    if (loc.pos == 0) return;
    char where[256];
    srcpos_format_where(where, sizeof where, loc);
    snprintf(buf, cap, " (first at %s)", where);
}
