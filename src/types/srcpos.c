#include "types/srcpos.h"
#include "gc/gc.h"
#include "panic/stack_guard.h"
#include "types/list.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <uthash.h>

// Process-wide tables: positions are plain numbers in values, so every
// interpreter (GC) in the process shares one set of ids. No table holds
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
    uint16_t bare_source;    // the source of this name without a text, 0 if none yet
    uint16_t newest_source;  // the last one added with a text, 0 if none
    UT_hash_handle hh;
} Name;

static Name *names_by_text = NULL;
static Name **names = NULL;  // names[id]; names[0] unused
static size_t names_count = 1;
static size_t names_capacity = 0;

static uint32_t intern_name(const char *text) {
    Name *found;
    HASH_FIND_STR(names_by_text, text, found);
    if (found) return found->id;
    if (names_count >= names_capacity) {
        size_t capacity = names_capacity ? names_capacity * 2 : 64;
        names = checked_alloc(realloc(names, capacity * sizeof *names));
        names_capacity = capacity;
    }
    Name *name = checked_alloc(malloc(sizeof *name));
    size_t length = strlen(text);
    name->text = checked_alloc(malloc(length + 1));
    memcpy(name->text, text, length + 1);
    name->id = (uint32_t)names_count;
    name->bare_source = name->newest_source = 0;
    names[names_count++] = name;
    HASH_ADD_KEYPTR(hh, names_by_text, name->text, length, name);
    return name->id;
}

static const char *name_text(uint32_t id) {
    return id != 0 && id < names_count ? names[id]->text : NULL;
}

// ---- Sources ---------------------------------------------------------------

typedef struct Source {
    uint32_t name;      // intern_name
    char *text;         // a copy, NULL if the text isn't known
    size_t length;
    size_t first_line;  // the number of the text's first line
} Source;

static Source *sources = NULL;  // sources[id]; sources[0] unused
static size_t sources_count = 1;
static size_t sources_capacity = 0;

static Source *source_record(uint16_t id) {
    return id != 0 && id < sources_count ? &sources[id] : NULL;
}

// Ids only a source without a text can get, so that a program that has read
// very many texts can still name the files it imports after that.
#define SOURCES_KEPT_FOR_NAMES 1024

// Returns 0 if the table is full: ids must fit GCObject.source (16 bits).
static uint16_t new_source(Source source) {
    if (sources_count > UINT16_MAX - (source.text != NULL ? SOURCES_KEPT_FOR_NAMES : 0)) return 0;
    if (sources_count >= sources_capacity) {
        size_t capacity = sources_capacity ? sources_capacity * 2 : 64;
        sources = checked_alloc(realloc(sources, capacity * sizeof *sources));
        sources_capacity = capacity;
    }
    sources[sources_count] = source;
    return (uint16_t)sources_count++;
}

uint16_t srcpos_source_id(const char *name) {
    uint32_t name_id = intern_name(name);  // before reading `names`, which it may move
    Name *n = names[name_id];
    if (n->bare_source == 0) n->bare_source = new_source((Source){n->id, NULL, 0, 1});
    return n->bare_source;
}

uint16_t srcpos_add_source(const char *name, const char *text, size_t length, size_t first_line) {
    uint32_t name_id = intern_name(name);  // before reading `names`, which it may move
    Name *n = names[name_id];
    const Source *newest = source_record(n->newest_source);
    if (newest != NULL && newest->length == length && newest->first_line == first_line &&
        memcmp(newest->text, text, length) == 0) {
        return n->newest_source;
    }
    char *copy = checked_alloc(malloc(length > 0 ? length : 1));
    memcpy(copy, text, length);
    uint16_t id = new_source((Source){n->id, copy, length, first_line});
    if (id == 0) {
        free(copy);
        return srcpos_source_id(name);
    }
    n->newest_source = id;
    return id;
}

const char *srcpos_source_name(uint16_t id) {
    const Source *source = source_record(id);
    return source != NULL ? name_text(source->name) : "<string>";
}

const char *srcpos_source_text(uint16_t id, size_t *length, size_t *first_line) {
    const Source *source = source_record(id);
    if (source == NULL || source->text == NULL) return NULL;
    *length = source->length;
    *first_line = source->first_line;
    return source->text;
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
// SRCPOS_EXPANSION_DEPTH_MAX iterations and deduplication finds them. A
// panic lists only the innermost 32 records, which the cap keeps exact.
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

bool srcpos_expansion(uint32_t id, SrcExpansion *out) {
    const Expansion *e = expansion_record(id);
    if (e == NULL) return false;
    out->name = name_text(e->name);
    out->call_site = (SrcLoc){e->call_pos, e->call_expansion, e->call_source};
    out->depth = e->depth;
    out->truncated = e->truncated;
    return true;
}

// ---- Formatting ----------------------------------------------------------------

void srcpos_format_where(char *buf, size_t cap, SrcLoc loc) {
    snprintf(buf, cap, "%s:%zu:%zu", srcpos_source_name(loc.source), srcpos_line(loc.pos), srcpos_column(loc.pos));
}

void srcpos_format_first(char *buf, size_t cap, Value *first) {
    buf[0] = '\0';
    SrcLoc loc = srcpos_of(first);
    if (loc.pos == 0) return;
    char where[256];
    srcpos_format_where(where, sizeof where, loc);
    snprintf(buf, cap, " (first at %s)", where);
}
