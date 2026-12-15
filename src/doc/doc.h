#pragma once

// Built-in documentation lookup (issue #98): what `lyra doc`, `(doc name)`
// and the generated Markdown reference (docs/reference/) show.
//
// Where documentation lives:
// - Functions and macros carry it on their Callable (`doc`, plus `signature`
//   for intrinsics; types/value.h). Docs travel with the value, so a function
//   bound under a second name, or imported from a module, keeps them.
// - Special forms the evaluator handles itself (`quote`, `quasiquote`, ...),
//   the reader's literals (`true`, `nil`, `inf`, ...) and value bindings
//   (`missing`, ...) have no Callable; their docs are read from the builtin
//   table by name.
// - The builtin table (doc_builtins.c) holds the docs of everything the
//   prelude defines, C intrinsics and Lyra definitions alike, and
//   doc_attach_builtins copies them onto the callables at startup.
//
// Doc text format: the first line is a one-line summary; the rest (after a
// blank line) is detail. Paragraphs are separated by blank lines, a line
// starting with "- " is a list item, and `backticks` mark code. Lines are not
// pre-wrapped: the terminal printer wraps them and Markdown reflows them.

#include <stdbool.h>
#include <stdio.h>
#include "types/value.h"
#include "gc/gc.h"

typedef enum DocKind {
    DOC_FUNCTION,
    DOC_MACRO,
    DOC_SPECIAL_FORM,
    DOC_VALUE,
    DOC_LITERAL,  // reader syntax for a value, not a binding: `true`, `nil`, `inf` (#93)
} DocKind;

// "function", "macro", "special form", "value" or "literal".
const char *doc_kind_name(DocKind kind);

// One group of related bindings: a section of `lyra doc --all` and one file
// of the Markdown reference (`id`.md).
typedef struct DocGroup {
    const char *id;
    const char *title;
    const char *intro;  // a sentence or two shown at the top of the group's page
} DocGroup;

// One entry of the builtin table.
typedef struct BuiltinDoc {
    const char *name;
    const char *group;      // a DocGroup id
    DocKind kind;
    // Intrinsics and evaluator special forms: the parameter list(s) as
    // written, one form per line. NULL for values, and for Lyra definitions,
    // whose parameter list is read from the function itself.
    const char *signature;
    const char *doc;
} BuiltinDoc;

extern const DocGroup doc_groups[];
extern const size_t doc_group_count;
extern const BuiltinDoc builtin_docs[];
extern const size_t builtin_doc_count;

// The table entry for `name`, or NULL.
const BuiltinDoc *doc_builtin(const char *name);

// Whether `name` is internal: it starts with `%` (DESIGN.md "Naming"), like
// `%eval`. Internal names are hidden from the user: they have no table entry
// and are left out of `lyra doc --all`, the Markdown reference and "did you
// mean" suggestions. `lyra doc %eval` still finds the binding itself.
bool doc_is_internal(const char *name);

// Copy the table's docs onto the callables bound in `global` (end of prelude).
void doc_attach_builtins(GC *gc, Closure *global);

// Set the doc of the function or macro `callable` to `doc` (a string Value).
// Returns false, changing nothing, if `callable` is not a function or macro.
// This is the hook for attaching docstrings at definition time.
bool doc_set(Value *callable, Value *doc);

// Everything known about one name, as `lyra doc` shows it. The strings are
// malloc'd (doc_entry_free releases them); none of it is GC-managed.
typedef struct DocEntry {
    char *name;
    DocKind kind;
    char *signature;      // one form per line, or NULL (values)
    char *doc;            // NULL if undocumented
    const char *group;    // a DocGroup id, or NULL if the name isn't in the table
} DocEntry;

// Look `name` up as seen from `closure` (bindings first, then the table's
// unbound special forms). Returns false if the name is unknown. Allocates no
// GC objects.
bool doc_lookup(Closure *closure, const char *name, DocEntry *entry);
void doc_entry_free(DocEntry *entry);

// `lyra doc NAME` / `(doc name)`: print `name`'s entry to `out`. If the name
// is unknown, print a "not found" line with close matches and return false.
bool doc_print(FILE *out, Closure *closure, const char *name);

// The "not found" message for `name`, with close matches (edit distance or
// substring) from the names visible in `closure`.
void doc_print_not_found(FILE *out, Closure *closure, const char *name);

// `lyra doc --all`: every global binding (plus the evaluator's special
// forms) with kind, parameter list and summary, one line each, by group.
void doc_print_all(FILE *out, Closure *global);

// `lyra doc --markdown DIR`: write the reference (index.md and one file per
// group) into the existing directory `dir`. Returns false (with a message on
// stderr) if a file can't be written.
bool doc_write_markdown(Closure *global, const char *dir);

// The Markdown anchor of `name` ("<=" is "lt-eq", "-" is "minus"); exposed
// so the tests can check anchors are unique.
void doc_anchor(const char *name, char *buf, size_t size);

// The `doc` special form: (doc name) prints name's documentation.
Value *intrinsic_doc(GC *gc, Closure *closure, Value *args);
