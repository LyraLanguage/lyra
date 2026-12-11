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
typedef struct Expansion {
    uint32_t name;            // the macro's print name (intern_name)
    uint32_t call_pos;        // the call form's position...
    uint32_t call_expansion;  // ...the expansion it came from (the parent)...
    uint16_t call_source;     // ...and its source
    uint16_t unused;          // zero padding, part of the key
    uint32_t id;
    UT_hash_handle hh;
} Expansion;

#define EXPANSION_KEY_SIZE (offsetof(Expansion, unused) + sizeof(uint16_t))

static Expansion *expansions_by_key = NULL;
static Expansion **expansions = NULL;  // expansions[id]; [0] unused
static size_t expansions_count = 1;
static size_t expansions_capacity = 0;

uint32_t srcpos_open_expansion(const char *name, SrcLoc call_site) {
    Expansion key;
    memset(&key, 0, sizeof key);
    key.name = intern_name(name);
    key.call_pos = call_site.pos;
    key.call_expansion = call_site.expansion;
    key.call_source = call_site.source;

    Expansion *found;
    HASH_FIND(hh, expansions_by_key, &key, EXPANSION_KEY_SIZE, found);
    if (found) return found->id;

    if (expansions_count >= expansions_capacity) {
        size_t capacity = expansions_capacity ? expansions_capacity * 2 : 64;
        expansions = checked_alloc(realloc(expansions, capacity * sizeof *expansions));
        expansions_capacity = capacity;
    }
    Expansion *record = checked_alloc(malloc(sizeof *record));
    *record = key;
    record->id = (uint32_t)expansions_count;
    expansions[expansions_count++] = record;
    HASH_ADD(hh, expansions_by_key, name, EXPANSION_KEY_SIZE, record);
    return record->id;
}

size_t srcpos_expansion_count(void) {
    return expansions_count - 1;
}

static const Expansion *expansion_record(uint32_t id) {
    return id != 0 && id < expansions_count ? expansions[id] : NULL;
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

static void out_line_start(Out *out) {
    if (out->len > 0) out_printf(out, "\n");
    out_printf(out, "  ");
}

// "<verb> `m` at <call site>" for expansion `id`, then "in expansion of"
// for each enclosing one.
static void out_chain(Out *out, uint32_t id, const char *verb) {
    size_t shown = 0;
    for (const Expansion *e = expansion_record(id); e != NULL; e = expansion_record(e->call_expansion)) {
        if (shown == CHAIN_MAX) {
            size_t more = 0;
            for (; e != NULL; e = expansion_record(e->call_expansion)) more++;
            out_line_start(out);
            out_printf(out, "... and %zu more expansion%s", more, more == 1 ? "" : "s");
            return;
        }
        out_line_start(out);
        out_printf(out, "%s `%s`", shown == 0 ? verb : "in expansion of", name_text(e->name));
        if (e->call_pos != 0) {
            out_printf(out, " at ");
            out_where(out, e->call_pos, e->call_source);
        }
        shown++;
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
