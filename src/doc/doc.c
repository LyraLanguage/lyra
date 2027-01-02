// Documentation lookup and rendering; see doc.h. The docs themselves are in
// doc_builtins.c.
#include "doc/doc.h"
#include <stdlib.h>
#include <string.h>
#include "eval/closure.h"
#include "eval/eval.h"
#include "builtins/intrinsics.h"
#include "panic/panic.h"
#include "platform/platform_file.h"
#include "types/repr.h"
#include "types/list.h"
#include "types/record.h"
#include "types/string.h"
#include "types/symbol.h"

#define WRAP_WIDTH 80

const char *doc_kind_name(DocKind kind) {
    switch (kind) {
        case DOC_FUNCTION: return "function";
        case DOC_MACRO: return "macro";
        case DOC_SPECIAL_FORM: return "special form";
        case DOC_VALUE: return "value";
        case DOC_LITERAL: return "literal";
    }
    return "?";
}

bool doc_is_internal(const char *name) {
    return name[0] == '%';
}

const BuiltinDoc *doc_builtin(const char *name) {
    for (size_t i = 0; i < builtin_doc_count; i++) {
        if (strcmp(builtin_docs[i].name, name) == 0) return &builtin_docs[i];
    }
    return NULL;
}

static char *dup_bytes(const char *s, size_t len) {
    char *copy = malloc(len + 1);
    if (copy == NULL) {
        fputs("lyra: out of memory\n", stderr);
        abort();
    }
    memcpy(copy, s, len);
    copy[len] = '\0';
    return copy;
}

static char *dup_str(const char *s) {
    return s ? dup_bytes(s, strlen(s)) : NULL;
}

// Look `name` up in `closure` and its parents. The key is a plain (non-GC)
// UT_string, so this allocates no GC objects.
static Value *lookup_var(Closure *closure, const char *name) {
    UT_string key;
    utstring_init(&key);
    utstring_bincpy(&key, name, strlen(name));
    Value *value = get_var(closure, &key);
    utstring_done(&key);
    return value;
}

static Callable *callable_of(Value *value) {
    if (value == NULL) return NULL;
    if (value->type == TYPE_FUNCTION) return value->data.as_function;
    if (value->type == TYPE_MACRO) return value->data.as_macro;
    return NULL;
}

static Value *string_value(GC *gc, const char *text) {
    UT_string *s = gc_alloc_string(gc);
    utstring_bincpy(s, text, strlen(text));
    return make_string(gc, s);
}

// ---- Attaching -------------------------------------------------------------

void doc_attach_builtins(GC *gc, Closure *global) {
    size_t roots = gc_root_depth(gc);
    GC_ROOT(gc, global);
    for (size_t i = 0; i < builtin_doc_count; i++) {
        const BuiltinDoc *entry = &builtin_docs[i];
        // Each callable is reachable from `global`, so it survives the
        // allocations below; each string is reachable once it's stored.
        Callable *callable = callable_of(lookup_var(global, entry->name));
        if (callable == NULL) continue;
        callable->doc = string_value(gc, entry->doc);
        if (entry->signature != NULL &&
            (callable->type == INTRINSIC_FUNCTION || callable->type == INTRINSIC_MACRO)) {
            callable->signature = string_value(gc, entry->signature);
        }
    }
    gc_root_restore(gc, roots);
}

bool doc_set(Value *callable, Value *doc) {
    Callable *c = callable_of(callable);
    if (c == NULL) return false;
    c->doc = doc;
    return true;
}

// ---- Lookup ----------------------------------------------------------------

// A derived callable's parameter list as written: `*rest` markers get their
// star back and destructuring patterns print as nested lists.
static void render_params(UT_string *out, Value *params) {
    utstring_printf(out, "(");
    bool first = true;
    for (Value *p = params; !is_nil(p); p = list_tail(p)) {
        if (!first) utstring_printf(out, " ");
        first = false;
        Value *param = list_head(p);
        if (param->type == TYPE_CONS) {
            render_params(out, param);
        } else if (param->type == TYPE_VARIADIC_MARKER) {
            utstring_printf(out, "*%s", utstring_body(param->data.as_symbol));
        } else if (param->type == TYPE_SYMBOL) {
            // utstring_body stops at an uninterned key's NUL: the print name
            utstring_printf(out, "%s", utstring_body(param->data.as_symbol));
        } else {
            utstring_printf(out, "?");
        }
    }
    utstring_printf(out, ")");
}

static char *derived_signature(const char *name, Value *params) {
    UT_string out;
    utstring_init(&out);
    utstring_printf(&out, "(%s", name);
    if (!is_nil(params)) {
        UT_string list;
        utstring_init(&list);
        render_params(&list, params);
        // Splice the list's contents after the name: "(name a b)"
        utstring_printf(&out, " ");
        utstring_bincpy(&out, utstring_body(&list) + 1, utstring_len(&list) - 1);
        utstring_done(&list);
    } else {
        utstring_printf(&out, ")");
    }
    char *result = dup_bytes(utstring_body(&out), utstring_len(&out));
    utstring_done(&out);
    return result;
}

bool doc_lookup(Closure *closure, const char *name, DocEntry *entry) {
    memset(entry, 0, sizeof *entry);
    const BuiltinDoc *builtin = doc_builtin(name);
    Value *value = lookup_var(closure, name);

    if (value == NULL) {
        // Only the reader's literals are documented but unbound.
        if (builtin == NULL || builtin->kind != DOC_LITERAL) return false;
        entry->name = dup_str(name);
        entry->kind = builtin->kind;
        entry->signature = dup_str(builtin->signature);
        entry->doc = dup_str(builtin->doc);
        entry->group = builtin->group;
        return true;
    }

    entry->name = dup_str(name);
    Callable *callable = callable_of(value);
    if (callable == NULL) {
        entry->kind = DOC_VALUE;
        if (builtin != NULL && builtin->kind == DOC_VALUE) {
            entry->doc = dup_str(builtin->doc);
            entry->group = builtin->group;
        }
        return true;
    }

    switch (callable->type) {
        case INTRINSIC_FUNCTION:
        case CONSTRUCTOR:
        case FIELD_READER:
        case DERIVED_FUNCTION: entry->kind = DOC_FUNCTION; break;
        case INTRINSIC_MACRO: entry->kind = DOC_SPECIAL_FORM; break;
        case DERIVED_MACRO: entry->kind = DOC_MACRO; break;
    }
    if (callable->signature != NULL) {
        UT_string *s = callable->signature->data.as_string;
        entry->signature = dup_bytes(utstring_body(s), utstring_len(s));
    } else if (callable->type == DERIVED_FUNCTION || callable->type == DERIVED_MACRO) {
        entry->signature = derived_signature(name, callable->data.as_derived.params);
    } else if (callable->type == CONSTRUCTOR) {
        Variant *variant = callable->data.as_constructor;
        entry->signature = derived_signature(name, variant->field_names);
        if (callable->doc == NULL) {
            UT_string s;
            utstring_init(&s);
            utstring_printf(&s, "A constructor of the type `%s`.", utstring_body(variant->type->name));
            entry->doc = dup_bytes(utstring_body(&s), utstring_len(&s));
            utstring_done(&s);
        }
    } else if (callable->type == FIELD_READER) {
        UT_string s;
        utstring_init(&s);
        utstring_printf(&s, "(%s value)", name);
        entry->signature = dup_bytes(utstring_body(&s), utstring_len(&s));
        utstring_clear(&s);
        utstring_printf(&s, "Read the field `%s` of a value.", utstring_body(callable->data.as_field->data.as_symbol));
        entry->doc = dup_bytes(utstring_body(&s), utstring_len(&s));
        utstring_done(&s);
    }
    if (callable->doc != NULL && callable->doc->type == TYPE_STRING) {
        UT_string *s = callable->doc->data.as_string;
        entry->doc = dup_bytes(utstring_body(s), utstring_len(s));
        if (builtin != NULL) entry->group = builtin->group;
    }
    return true;
}

void doc_entry_free(DocEntry *entry) {
    free(entry->name);
    free(entry->signature);
    free(entry->doc);
    memset(entry, 0, sizeof *entry);
}

// ---- Names -----------------------------------------------------------------

typedef struct NameList {
    char **names;
    size_t count;
    size_t capacity;
} NameList;

static bool names_contain(const NameList *list, const char *name) {
    for (size_t i = 0; i < list->count; i++) {
        if (strcmp(list->names[i], name) == 0) return true;
    }
    return false;
}

static void names_add(NameList *list, const char *name, size_t len) {
    char *copy = dup_bytes(name, len);
    if (strlen(copy) != len || names_contain(list, copy)) {  // NUL: an uninterned key
        free(copy);
        return;
    }
    if (list->count == list->capacity) {
        list->capacity = list->capacity ? list->capacity * 2 : 64;
        char **grown = realloc(list->names, list->capacity * sizeof(char *));
        if (grown == NULL) abort();
        list->names = grown;
    }
    list->names[list->count++] = copy;
}

static void names_free(NameList *list) {
    for (size_t i = 0; i < list->count; i++) free(list->names[i]);
    free(list->names);
    memset(list, 0, sizeof *list);
}

static int compare_names(const void *a, const void *b) {
    return strcmp(*(char *const *)a, *(char *const *)b);
}

static Closure *root_of(Closure *closure) {
    while (closure->parent != NULL) closure = closure->parent;
    return closure;
}

// Every documentable name `closure` can see: the bindings of each frame
// from `closure` up to its root, except internal ones (so a program's own
// names as well as the prelude's, #286), then the table's literals, which
// aren't bound. Sorted. `--all` and `--markdown` pass the root, so
// they list only the prelude.
static NameList all_names(Closure *closure) {
    NameList list = {0};
    for (Closure *frame = closure; frame != NULL; frame = frame->parent) {
        for (size_t i = 0; i < frame->count; i++) {
            UT_string *key = frame->slots[i].key;
            if (doc_is_internal(utstring_body(key))) continue;
            names_add(&list, utstring_body(key), utstring_len(key));
        }
        for (Variable *v = frame->defs; v != NULL; v = v->hh.next) {
            if (doc_is_internal(utstring_body(v->key))) continue;
            names_add(&list, utstring_body(v->key), utstring_len(v->key));
        }
    }
    for (size_t i = 0; i < builtin_doc_count; i++) {
        if (builtin_docs[i].kind == DOC_LITERAL) {
            names_add(&list, builtin_docs[i].name, strlen(builtin_docs[i].name));
        }
    }
    if (list.count > 0) qsort(list.names, list.count, sizeof(char *), compare_names);
    return list;
}

// ---- Terminal output -------------------------------------------------------

// Length of the first line of `text`.
static size_t first_line_length(const char *text) {
    const char *nl = strchr(text, '\n');
    return nl ? (size_t)(nl - text) : strlen(text);
}

// Print one line of doc text, word-wrapped at WRAP_WIDTH. A list item ("- ")
// continues indented under its text; an indented line (code) is never wrapped.
static void print_wrapped_line(FILE *out, const char *line, size_t len) {
    if (len == 0 || line[0] == ' ' || len <= WRAP_WIDTH) {
        fwrite(line, 1, len, out);
        fputc('\n', out);
        return;
    }
    size_t indent = (len >= 2 && line[0] == '-' && line[1] == ' ') ? 2 : 0;
    size_t col = 0;
    size_t i = 0;
    bool line_start = true;
    while (i < len) {
        while (i < len && line[i] == ' ') i++;
        size_t start = i;
        while (i < len && line[i] != ' ') i++;
        size_t word = i - start;
        if (word == 0) break;
        if (!line_start && col + 1 + word > WRAP_WIDTH) {
            fputc('\n', out);
            for (size_t k = 0; k < indent; k++) fputc(' ', out);
            col = indent;
            line_start = true;
        }
        if (!line_start) {
            fputc(' ', out);
            col++;
        }
        fwrite(line + start, 1, word, out);
        col += word;
        line_start = false;
    }
    fputc('\n', out);
}

static void print_wrapped(FILE *out, const char *text) {
    const char *p = text;
    for (;;) {
        const char *nl = strchr(p, '\n');
        size_t len = nl ? (size_t)(nl - p) : strlen(p);
        print_wrapped_line(out, p, len);
        if (!nl) break;
        p = nl + 1;
    }
}

bool doc_print(FILE *out, Closure *closure, const char *name) {
    DocEntry entry;
    if (!doc_lookup(closure, name, &entry)) return false;
    fprintf(out, "%s: %s\n", entry.name, doc_kind_name(entry.kind));
    if (entry.signature != NULL) {
        const char *p = entry.signature;
        for (;;) {
            size_t len = first_line_length(p);
            fprintf(out, "  %.*s\n", (int)len, p);
            if (p[len] == '\0') break;
            p += len + 1;
        }
    }
    fputc('\n', out);
    print_wrapped(out, entry.doc != NULL ? entry.doc : "(no documentation)");
    doc_entry_free(&entry);
    return true;
}

// Levenshtein distance, for "did you mean" suggestions.
static size_t edit_distance(const char *a, const char *b) {
    size_t la = strlen(a), lb = strlen(b);
    size_t *row = malloc((lb + 1) * sizeof(size_t));
    if (row == NULL) abort();
    for (size_t j = 0; j <= lb; j++) row[j] = j;
    for (size_t i = 1; i <= la; i++) {
        size_t diag = row[0];
        row[0] = i;
        for (size_t j = 1; j <= lb; j++) {
            size_t above = row[j];
            size_t best = diag + (a[i - 1] == b[j - 1] ? 0 : 1);
            if (above + 1 < best) best = above + 1;
            if (row[j - 1] + 1 < best) best = row[j - 1] + 1;
            row[j] = best;
            diag = above;
        }
    }
    size_t d = row[lb];
    free(row);
    return d;
}

void doc_print_not_found(FILE *out, Closure *closure, const char *name) {
    fprintf(out, "doc: nothing named `%s`\n", name);
    NameList names = all_names(closure);
    size_t shown = 0;
    // Close spellings first, then names containing the query.
    for (int pass = 0; pass < 2 && shown < 8; pass++) {
        for (size_t i = 0; i < names.count && shown < 8; i++) {
            const char *candidate = names.names[i];
            size_t limit = strlen(name) <= 4 ? 1 : 2;
            bool close = edit_distance(name, candidate) <= limit;
            bool contains = strlen(name) >= 2 && strstr(candidate, name) != NULL;
            if (pass == 0 ? !close : (close || !contains)) continue;
            fprintf(out, shown == 0 ? "Did you mean: %s" : ", %s", candidate);
            shown++;
        }
    }
    if (shown > 0) fputc('\n', out);
    fprintf(out, "`lyra doc --all` lists every name.\n");
    names_free(&names);
}

// One line of `--all`: name, kind, parameter list(s) and summary.
static void print_summary_line(FILE *out, const DocEntry *entry) {
    fprintf(out, "  %-18s %-14s", entry->name, doc_kind_name(entry->kind));
    if (entry->signature != NULL) {
        for (const char *s = entry->signature; *s; s++) {
            if (*s == '\n') {
                fputs(" | ", out);
            } else {
                fputc(*s, out);
            }
        }
        fputs("  ", out);
    }
    const char *summary = entry->doc != NULL ? entry->doc : "(no documentation)";
    fwrite(summary, 1, first_line_length(summary), out);
    fputc('\n', out);
}

// Calls `visit` for each documented name in reference order: group by group
// in table order, then any other global bindings by name ("Other").
typedef void (*EntryVisitor)(const DocGroup *group, bool group_start, const DocEntry *entry, void *ctx);

static const DocGroup OTHER_GROUP = {"other", "Other", "Global bindings without built-in documentation."};

static void visit_entries(Closure *global, EntryVisitor visit, void *ctx) {
    for (size_t g = 0; g < doc_group_count; g++) {
        bool start = true;
        for (size_t i = 0; i < builtin_doc_count; i++) {
            if (strcmp(builtin_docs[i].group, doc_groups[g].id) != 0) continue;
            DocEntry entry;
            if (!doc_lookup(global, builtin_docs[i].name, &entry)) continue;
            visit(&doc_groups[g], start, &entry, ctx);
            start = false;
            doc_entry_free(&entry);
        }
    }
    NameList names = all_names(global);
    bool start = true;
    for (size_t i = 0; i < names.count; i++) {
        if (doc_builtin(names.names[i]) != NULL) continue;
        DocEntry entry;
        if (!doc_lookup(global, names.names[i], &entry)) continue;
        visit(&OTHER_GROUP, start, &entry, ctx);
        start = false;
        doc_entry_free(&entry);
    }
    names_free(&names);
}

static void visit_print_all(const DocGroup *group, bool group_start, const DocEntry *entry, void *ctx) {
    FILE *out = ctx;
    if (group_start) fprintf(out, "%s\n", group->title);
    print_summary_line(out, entry);
}

void doc_print_all(FILE *out, Closure *global) {
    visit_entries(root_of(global), visit_print_all, out);
}

// ---- Markdown --------------------------------------------------------------

// The anchor (and fragment) for a name: letters, digits, '-' and '_' are
// kept, other characters become words, joined with '-'. "<=" is "lt-eq",
// "*args*" is "star-args-star", "-" is "minus".
static void anchor_of(const char *name, char *buf, size_t size) {
    size_t n = 0;
    bool has_alnum = false;
    for (const char *c = name; *c; c++) {
        if ((*c >= 'a' && *c <= 'z') || (*c >= 'A' && *c <= 'Z') || (*c >= '0' && *c <= '9')) has_alnum = true;
    }
    buf[0] = '\0';
    for (const char *c = name; *c && n + 12 < size; c++) {
        char ch = *c;
        bool plain = (ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z') || (ch >= '0' && ch <= '9') ||
                     ch == '_' || (ch == '-' && has_alnum);
        if (plain) {
            buf[n++] = ch;
            continue;
        }
        const char *word;
        char hex[8];
        switch (ch) {
            case '+': word = "plus"; break;
            case '-': word = "minus"; break;
            case '*': word = "star"; break;
            case '/': word = "slash"; break;
            case '<': word = "lt"; break;
            case '>': word = "gt"; break;
            case '=': word = "eq"; break;
            case '?': word = "q"; break;
            case '!': word = "bang"; break;
            case '.': word = "dot"; break;
            case '%': word = "percent"; break;
            default:
                snprintf(hex, sizeof hex, "x%02x", (unsigned char)ch);
                word = hex;
        }
        if (n > 0 && buf[n - 1] != '-') buf[n++] = '-';
        for (const char *w = word; *w; w++) buf[n++] = *w;
        if (c[1] != '\0' && c[1] != '-') buf[n++] = '-';
    }
    buf[n] = '\0';
}

// Exposed for the tests (anchors must be unique).
void doc_anchor(const char *name, char *buf, size_t size) {
    anchor_of(name, buf, size);
}

// The group page a name's section is on, or NULL if it's not documented.
static const char *group_of_name(Closure *global, const char *name) {
    const BuiltinDoc *builtin = doc_builtin(name);
    if (builtin != NULL) return builtin->group;
    if (doc_is_internal(name)) return NULL;  // no page to link to
    return lookup_var(global, name) != NULL ? OTHER_GROUP.id : NULL;
}

// Write `text` (one line of doc text) with every `name` span that names a
// documented binding turned into a link. `self` is the entry being written
// (not linked to itself), `page` the group page being written.
static void write_linked(FILE *out, Closure *global, const char *text, size_t len,
                         const char *self, const char *page) {
    if (len > 0 && text[0] == ' ') {  // an indented code line: verbatim
        fwrite(text, 1, len, out);
        return;
    }
    size_t i = 0;
    while (i < len) {
        if (text[i] != '`') {
            fputc(text[i++], out);
            continue;
        }
        const char *close = memchr(text + i + 1, '`', len - i - 1);
        if (close == NULL) {
            fwrite(text + i, 1, len - i, out);
            return;
        }
        size_t span = (size_t)(close - (text + i + 1));
        char *name = dup_bytes(text + i + 1, span);
        const char *group = span > 0 ? group_of_name(global, name) : NULL;
        if (group != NULL && (self == NULL || strcmp(name, self) != 0)) {
            char anchor[128];
            anchor_of(name, anchor, sizeof anchor);
            if (page != NULL && strcmp(group, page) == 0) {
                fprintf(out, "[`%s`](#%s)", name, anchor);
            } else {
                fprintf(out, "[`%s`](%s.md#%s)", name, group, anchor);
            }
        } else {
            fwrite(text + i, 1, span + 2, out);
        }
        free(name);
        i += span + 2;
    }
}

static void write_linked_text(FILE *out, Closure *global, const char *text,
                              const char *self, const char *page) {
    const char *p = text;
    for (;;) {
        const char *nl = strchr(p, '\n');
        size_t len = nl ? (size_t)(nl - p) : strlen(p);
        write_linked(out, global, p, len, self, page);
        fputc('\n', out);
        if (!nl) break;
        p = nl + 1;
    }
}

static FILE *open_output(const char *dir, const char *file) {
    UT_string path;
    utstring_init(&path);
    utstring_printf(&path, "%s/%s", dir, file);
    FILE *f = platform_fopen_utf8(utstring_body(&path), "wb");
    if (f == NULL) fprintf(stderr, "Error: could not write '%s'\n", utstring_body(&path));
    utstring_done(&path);
    return f;
}

typedef struct PageWriter {
    Closure *global;
    const char *dir;
    FILE *out;                 // the open group page, or NULL
    const DocGroup *group;     // its group
    bool ok;
} PageWriter;

static const char *GENERATED_NOTE =
    "<!-- Generated by `lyra doc --markdown docs/reference`. Do not edit: change the docs in "
    "src/doc/doc_builtins.c and regenerate. -->\n\n";

static void close_page(PageWriter *w) {
    if (w->out != NULL) {
        if (fclose(w->out) != 0) w->ok = false;
        w->out = NULL;
    }
}

static void visit_write_page(const DocGroup *group, bool group_start, const DocEntry *entry, void *ctx) {
    PageWriter *w = ctx;
    if (group_start) {
        close_page(w);
        char file[128];
        snprintf(file, sizeof file, "%s.md", group->id);
        w->out = open_output(w->dir, file);
        w->group = group;
        if (w->out == NULL) {
            w->ok = false;
            return;
        }
        fputs(GENERATED_NOTE, w->out);
        fprintf(w->out, "# %s\n\n[Reference index](index.md)\n\n", group->title);
        write_linked_text(w->out, w->global, group->intro, NULL, group->id);
        fputc('\n', w->out);
    }
    if (w->out == NULL) return;
    FILE *out = w->out;
    char anchor[128];
    anchor_of(entry->name, anchor, sizeof anchor);
    fprintf(out, "<a id=\"%s\"></a>\n\n## `%s`\n\n*%s*\n\n", anchor, entry->name, doc_kind_name(entry->kind));
    if (entry->signature != NULL) {
        fprintf(out, "```lisp\n%s\n```\n\n", entry->signature);
    }
    write_linked_text(out, w->global, entry->doc != NULL ? entry->doc : "(no documentation)",
                      entry->name, w->group->id);
    fputc('\n', out);
}

// Index rows, sorted by name.
typedef struct IndexRow {
    char *name;
    const char *group;
    DocKind kind;
    char *summary;
} IndexRow;

typedef struct IndexBuilder {
    IndexRow *rows;
    size_t count;
    size_t capacity;
} IndexBuilder;

static void visit_index(const DocGroup *group, bool group_start, const DocEntry *entry, void *ctx) {
    (void)group_start;
    IndexBuilder *b = ctx;
    if (b->count == b->capacity) {
        b->capacity = b->capacity ? b->capacity * 2 : 128;
        IndexRow *grown = realloc(b->rows, b->capacity * sizeof(IndexRow));
        if (grown == NULL) abort();
        b->rows = grown;
    }
    IndexRow *row = &b->rows[b->count++];
    row->name = dup_str(entry->name);
    row->group = group->id;
    row->kind = entry->kind;
    row->summary = entry->doc ? dup_bytes(entry->doc, first_line_length(entry->doc)) : dup_str("");
}

static int compare_rows(const void *a, const void *b) {
    return strcmp(((const IndexRow *)a)->name, ((const IndexRow *)b)->name);
}

// A table cell: '|' would end the cell.
static void write_cell(FILE *out, Closure *global, const char *text, const char *self) {
    size_t len = strlen(text);
    char *escaped = malloc(len * 2 + 1);
    if (escaped == NULL) abort();
    size_t n = 0;
    for (size_t i = 0; i < len; i++) {
        if (text[i] == '|') escaped[n++] = '\\';
        escaped[n++] = text[i];
    }
    write_linked(out, global, escaped, n, self, NULL);
    free(escaped);
}

static bool write_index(Closure *global, const char *dir) {
    IndexBuilder b = {0};
    visit_entries(global, visit_index, &b);
    if (b.count > 0) qsort(b.rows, b.count, sizeof(IndexRow), compare_rows);

    FILE *out = open_output(dir, "index.md");
    bool ok = out != NULL;
    if (out != NULL) {
        fputs(GENERATED_NOTE, out);
        fputs("# Lyra reference\n\n"
              "Every built-in name: special forms, functions, macros, values and literals. "
              "From a terminal, `lyra doc NAME` shows one entry and `lyra doc --all` lists "
              "them all; in the REPL, `(doc name)` shows one.\n\n"
              "## Groups\n\n", out);
        for (size_t g = 0; g < doc_group_count; g++) {
            fprintf(out, "- [%s](%s.md): ", doc_groups[g].title, doc_groups[g].id);
            write_linked(out, global, doc_groups[g].intro, first_line_length(doc_groups[g].intro), NULL, NULL);
            fputc('\n', out);
        }
        bool other = false;
        for (size_t i = 0; i < b.count; i++) other = other || strcmp(b.rows[i].group, OTHER_GROUP.id) == 0;
        if (other) fprintf(out, "- [%s](%s.md): %s\n", OTHER_GROUP.title, OTHER_GROUP.id, OTHER_GROUP.intro);

        fputs("\n## All names\n\n| Name | Kind | Summary |\n| --- | --- | --- |\n", out);
        for (size_t i = 0; i < b.count; i++) {
            char anchor[128];
            anchor_of(b.rows[i].name, anchor, sizeof anchor);
            fprintf(out, "| [`%s`](%s.md#%s) | %s | ", b.rows[i].name, b.rows[i].group, anchor,
                    doc_kind_name(b.rows[i].kind));
            write_cell(out, global, b.rows[i].summary, b.rows[i].name);
            fputs(" |\n", out);
        }
        if (fclose(out) != 0) ok = false;
    }
    for (size_t i = 0; i < b.count; i++) {
        free(b.rows[i].name);
        free(b.rows[i].summary);
    }
    free(b.rows);
    return ok;
}

bool doc_write_markdown(Closure *global, const char *dir) {
    global = root_of(global);
    // The index goes first: if `dir` can't be written to, that is one error,
    // not one per page.
    if (!write_index(global, dir)) return false;
    PageWriter w = {global, dir, NULL, NULL, true};
    visit_entries(global, visit_write_page, &w);
    close_page(&w);
    return w.ok;
}

// ---- (doc name) ------------------------------------------------------------

#define DOC_HINT "write the name as it is, as in `(doc foldl)`"

Value *intrinsic_doc(GC *gc, Closure *closure, Value *args) {
    (void)gc;
    int argc = list_length(args);
    if (argc != 1) {
        lyra_panic_with_hint(DOC_HINT, "doc expects exactly 1 argument, but got %d", argc);
    }
    Value *name = list_head(args);
    // (doc 'foldl) works too: unwrap the quote.
    if (name->type == TYPE_CONS && !is_nil(name) && symbol_is(list_head(name), "quote") &&
        list_length(name) == 2) {
        name = list_index(name, 1);
    }
    FILE *out = intrinsic_print_stream();
    // A literal is a value by the time `doc` sees it: (doc true), (doc nil)
    const char *literal = value_literal_name(name);
    if (literal != NULL) {
        doc_print(out, closure, literal);
        fflush(out);
        return NIL;
    }
    if (name->type != TYPE_SYMBOL || !symbol_is_interned(name)) {
        lyra_panic_with_hint(DOC_HINT, "doc expects a name, but got %s", repr_of(gc, name));
    }
    bool is_local;
    if (get_var_binding(closure, name->data.as_symbol, &is_local) == UNINITIALIZED) {
        panic_used_before_definition(closure, name);
    }
    const char *key = utstring_body(name->data.as_symbol);
    if (!doc_print(out, closure, key)) {
        doc_print_not_found(out, closure, key);
    }
    fflush(out);
    return NIL;
}
