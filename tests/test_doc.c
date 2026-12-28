// Tests for built-in documentation (src/doc/doc.h, src/doc/doc_builtins.c): the
// builtin table's completeness and consistency, lookup, the terminal output
// of `lyra doc` and `(doc name)`, and the Markdown reference. Whether the
// committed docs/reference/ is up to date is checked by cli_process_test.
#include <check.h>
#include <stdlib.h>
#include <stdio.h>
#include <string.h>
#include <stdbool.h>
#include "doc/doc.h"
#include "eval/eval.h"
#include "eval/body.h"
#include "reader/parser.h"
#include "builtins/prelude.h"
#include "builtins/module.h"
#include "eval/closure.h"
#include "gc/gc.h"
#include "builtins/intrinsics.h"
#include "panic/panic.h"
#include "types/value.h"
#include "types/list.h"
#include "types/int.h"
#include "test_support.h"
#ifdef _WIN32
#include <direct.h>
#else
#include <sys/stat.h>
#include <unistd.h>
#endif

typedef struct Interp {
    GC gc;
    Closure *global;
} Interp;

static void interp_init(Interp *in) {
    gc_init(&in->gc);
    in->global = module_new_program(&in->gc);  // the program shape main.c runs
    GC_ROOT(&in->gc, in->global);
}

static void interp_free(Interp *in) {
    gc_free_all(&in->gc);
}

static Value *run(Interp *in, const char *src) {
    Value *parsed = parse(&in->gc, src);
    ck_assert_msg(parsed != NULL, "parse failed: %s", src);
    Value *result = eval_top_level(&in->gc, in->global, parsed);
    ck_assert_msg(result != NULL, "evaluation failed: %s", src);
    return result;
}

static bool eval_panics(Interp *in, const char *src) {
    Value *parsed = parse(&in->gc, src);
    ck_assert_msg(parsed != NULL, "parse failed: %s", src);
    PanicHandler handler;
    panic_push(&handler, &in->gc);
    if (setjmp(handler.env) == 0) {
        eval_top_level(&in->gc, in->global, parsed);
        panic_pop(&handler);
        return false;
    }
    return true;
}

#define ck_assert_panics(in, src, expected)                                    \
    do {                                                                       \
        bool panicked_ = eval_panics((in), (src));                             \
        ck_assert_msg(panicked_, "expected a panic from: %s", (src));          \
        ck_assert_str_eq(panic_message(), (expected));                         \
    } while (0)

// Everything written to a temporary FILE, as a malloc'd string.
static char *slurp(FILE *f) {
    fflush(f);
    long size = ftell(f);
    rewind(f);
    char *buf = malloc((size_t)size + 1);
    size_t n = fread(buf, 1, (size_t)size, f);
    buf[n] = '\0';
    return buf;
}

// What `(doc ...)` source prints.
static char *doc_output(Interp *in, const char *src) {
    FILE *f = tmpfile();
    ck_assert_ptr_nonnull(f);
    intrinsic_set_print_stream(f);
    Value *result = run(in, src);
    intrinsic_set_print_stream(NULL);
    ck_assert_msg(is_nil(result), "doc should return nil");
    char *text = slurp(f);
    fclose(f);
    return text;
}

static void assert_contains(const char *text, const char *needle) {
    ck_assert_msg(strstr(text, needle) != NULL, "expected [%s] in:\n%s", needle, text);
}

static void make_dir(const char *path) {
#ifdef _WIN32
    _mkdir(path);
#else
    mkdir(path, 0777);
#endif
}

static void remove_dir(const char *path) {
#ifdef _WIN32
    _rmdir(path);
#else
    rmdir(path);
#endif
}

static char *read_page(const char *dir, const char *file) {
    char path[256];
    snprintf(path, sizeof path, "%s/%s", dir, file);
    FILE *f = fopen(path, "rb");
    ck_assert_msg(f != NULL, "%s was not written", path);
    fseek(f, 0, SEEK_END);
    char *text = slurp(f);
    fclose(f);
    return text;
}

// ---- The table ---------------------------------------------------------------

// The prelude's root, where the built-ins are bound: the program runs in a
// frame under it (module_new_program).
static Closure *prelude_root(Closure *closure) {
    while (closure->parent != NULL) closure = closure->parent;
    return closure;
}

// Whether the prelude binds `name` itself.
static bool is_global_binding(Closure *global, const char *name, UT_string **key_out) {
    global = prelude_root(global);
    for (size_t i = 0; i < global->count; i++) {
        if (strcmp(utstring_body(global->slots[i].key), name) == 0) {
            if (key_out) *key_out = global->slots[i].key;
            return true;
        }
    }
    for (Variable *v = global->defs; v != NULL; v = v->hh.next) {
        if (strcmp(utstring_body(v->key), name) == 0) {
            if (key_out) *key_out = v->key;
            return true;
        }
    }
    return false;
}

// Every global the prelude defines has an entry: adding a built-in without
// documenting it fails here. Internal `%` names are the exception: they must
// not have one (they're hidden from the user; src/builtins/README.md describes them).
static void check_documented(const char *name) {
    if (doc_is_internal(name)) {
        ck_assert_msg(doc_builtin(name) == NULL, "internal `%s` has an entry in src/doc/doc_builtins.c", name);
    } else {
        ck_assert_msg(doc_builtin(name) != NULL, "`%s` has no entry in src/doc/doc_builtins.c", name);
    }
}

START_TEST(test_every_global_is_documented)
{
    Interp in; interp_init(&in);
    Closure *root = prelude_root(in.global);
    ck_assert_ptr_ne(root, in.global);
    for (Variable *v = root->defs; v != NULL; v = v->hh.next) {
        check_documented(utstring_body(v->key));
    }
    for (size_t i = 0; i < root->count; i++) {
        check_documented(utstring_body(root->slots[i].key));
    }
    interp_free(&in);
}
END_TEST

// Internal names (`%eval`, `%make-eval-env`, `%eval-string`) are hidden: not
// in --all, the Markdown reference or suggestions, but a direct lookup works.
START_TEST(test_internal_names_hidden)
{
    Interp in; interp_init(&in);
    ck_assert(doc_is_internal("%eval"));
    ck_assert(!doc_is_internal("eval"));

    FILE *f = tmpfile();
    doc_print_all(f, in.global);
    char *out = slurp(f);
    fclose(f);
    ck_assert_msg(strchr(out, '%') == NULL, "--all shows an internal name");
    free(out);

    out = doc_output(&in, "(doc eval)");
    assert_contains(out, "doc: nothing named `eval`");
    ck_assert_msg(strchr(out, '%') == NULL, "an internal name was suggested:\n%s", out);
    free(out);

    DocEntry e;
    ck_assert(doc_lookup(in.global, "%eval", &e));
    ck_assert_int_eq(e.kind, DOC_FUNCTION);
    ck_assert_ptr_null(e.group);
    doc_entry_free(&e);

    const char *dir = "test_doc_internal";
    make_dir(dir);
    ck_assert(doc_write_markdown(in.global, dir));
    char *pages[64];
    size_t n = 0;
    pages[n++] = read_page(dir, "index.md");
    for (size_t g = 0; g < doc_group_count && n < 64; g++) {
        char file[128];
        snprintf(file, sizeof file, "%s.md", doc_groups[g].id);
        pages[n++] = read_page(dir, file);
    }
    for (size_t i = 0; i < n; i++) {
        ck_assert_msg(strstr(pages[i], "`%") == NULL, "the reference mentions an internal name");
        free(pages[i]);
    }
    for (size_t g = 0; g < doc_group_count; g++) {
        char file[128];
        snprintf(file, sizeof file, "%s/%s.md", dir, doc_groups[g].id);
        remove(file);
    }
    char index[128];
    snprintf(index, sizeof index, "%s/index.md", dir);
    remove(index);
    remove_dir(dir);
    interp_free(&in);
}
END_TEST

// Each entry's kind matches its binding, signatures are present exactly for
// intrinsics and the evaluator's forms, and the text follows the format.
START_TEST(test_table_entries_are_consistent)
{
    Interp in; interp_init(&in);
    for (size_t i = 0; i < builtin_doc_count; i++) {
        const BuiltinDoc *e = &builtin_docs[i];
        ck_assert_msg(doc_builtin(e->name) == e, "`%s` has two entries", e->name);

        bool group_found = false;
        for (size_t g = 0; g < doc_group_count; g++) {
            if (strcmp(doc_groups[g].id, e->group) == 0) group_found = true;
        }
        ck_assert_msg(group_found, "`%s` names unknown group %s", e->name, e->group);

        DocEntry entry;
        ck_assert_msg(doc_lookup(in.global, e->name, &entry), "`%s` not found", e->name);
        ck_assert_msg(entry.kind == e->kind, "`%s` is a %s but documented as a %s", e->name,
                      doc_kind_name(entry.kind), doc_kind_name(e->kind));
        ck_assert_msg(entry.doc != NULL && strcmp(entry.doc, e->doc) == 0, "`%s` lost its doc", e->name);
        ck_assert_msg(entry.group != NULL && strcmp(entry.group, e->group) == 0, "`%s` group", e->name);

        bool bound = is_global_binding(in.global, e->name, NULL);
        Value *value = NULL;
        if (bound) {
            UT_string *key;
            is_global_binding(in.global, e->name, &key);
            value = get_var(in.global, key);
        }
        bool intrinsic = value != NULL &&
            ((value->type == TYPE_FUNCTION && value->data.as_function->type == INTRINSIC_FUNCTION) ||
             (value->type == TYPE_MACRO && value->data.as_macro->type == INTRINSIC_MACRO));
        bool derived = value != NULL && (value->type == TYPE_FUNCTION || value->type == TYPE_MACRO) && !intrinsic;
        if (!bound) {
            ck_assert_msg(e->kind == DOC_SPECIAL_FORM || e->kind == DOC_LITERAL,
                          "unbound `%s` must be a special form or a literal", e->name);
        }
        if (intrinsic || (!bound && e->kind == DOC_SPECIAL_FORM)) {
            ck_assert_msg(e->signature != NULL, "`%s` needs a signature", e->name);
        } else {
            ck_assert_msg(e->signature == NULL, "`%s` is %s: its parameter list is read from it", e->name,
                          derived ? "written in Lyra" : "a value");
        }
        if (entry.kind == DOC_VALUE || entry.kind == DOC_LITERAL) {
            ck_assert_ptr_null(entry.signature);
        } else {
            // Every form starts "(name" and ends ")".
            ck_assert_ptr_nonnull(entry.signature);
            const char *p = entry.signature;
            size_t name_len = strlen(e->name);
            for (;;) {
                const char *nl = strchr(p, '\n');
                size_t len = nl ? (size_t)(nl - p) : strlen(p);
                ck_assert_msg(len > name_len && p[0] == '(' && strncmp(p + 1, e->name, name_len) == 0 &&
                              (p[name_len + 1] == ' ' || p[name_len + 1] == ')') && p[len - 1] == ')',
                              "`%s` has a malformed signature line: %.*s", e->name, (int)len, p);
                if (!nl) break;
                p = nl + 1;
            }
        }

        // One summary line (short enough for --all), then a blank line before any detail.
        const char *nl = strchr(e->doc, '\n');
        size_t summary = nl ? (size_t)(nl - e->doc) : strlen(e->doc);
        ck_assert_msg(summary > 0 && summary <= 120, "`%s` summary is %zu chars", e->name, summary);
        ck_assert_msg(e->doc[summary - 1] == '.', "`%s` summary should end with a period", e->name);
        if (nl) {
            ck_assert_msg(nl[1] == '\n' && nl[2] != '\0', "`%s`: blank line, then detail", e->name);
        }
        doc_entry_free(&entry);
    }
    interp_free(&in);
}
END_TEST

START_TEST(test_anchors_are_unique)
{
    char a[128], b[128];
    for (size_t i = 0; i < builtin_doc_count; i++) {
        doc_anchor(builtin_docs[i].name, a, sizeof a);
        ck_assert_msg(a[0] != '\0', "`%s` has an empty anchor", builtin_docs[i].name);
        for (size_t j = i + 1; j < builtin_doc_count; j++) {
            doc_anchor(builtin_docs[j].name, b, sizeof b);
            ck_assert_msg(strcmp(a, b) != 0, "`%s` and `%s` share anchor %s", builtin_docs[i].name,
                          builtin_docs[j].name, a);
        }
    }
    doc_anchor("<=", a, sizeof a);
    ck_assert_str_eq(a, "lt-eq");
    doc_anchor("-", a, sizeof a);
    ck_assert_str_eq(a, "minus");
    doc_anchor("*args*", a, sizeof a);
    ck_assert_str_eq(a, "star-args-star");
    doc_anchor("expand-macro-once", a, sizeof a);
    ck_assert_str_eq(a, "expand-macro-once");
}
END_TEST

// ---- Lookup ------------------------------------------------------------------

START_TEST(test_lookup_kinds_and_signatures)
{
    Interp in; interp_init(&in);
    DocEntry e;

    ck_assert(doc_lookup(in.global, "foldl", &e));  // Lyra definition
    ck_assert_int_eq(e.kind, DOC_FUNCTION);
    ck_assert_str_eq(e.signature, "(foldl f acc lst)");
    doc_entry_free(&e);

    ck_assert(doc_lookup(in.global, "let", &e));  // Lyra macro, *rest as written
    ck_assert_int_eq(e.kind, DOC_MACRO);
    ck_assert_str_eq(e.signature, "(let bindings *body)");
    doc_entry_free(&e);

    ck_assert(doc_lookup(in.global, "get", &e));  // intrinsic, two forms
    ck_assert_int_eq(e.kind, DOC_FUNCTION);
    ck_assert_str_eq(e.signature, "(get d key)\n(get d key default)");
    doc_entry_free(&e);

    ck_assert(doc_lookup(in.global, "if", &e));
    ck_assert_int_eq(e.kind, DOC_SPECIAL_FORM);
    doc_entry_free(&e);

    ck_assert(doc_lookup(in.global, "quote", &e));  // evaluator form, not bound
    ck_assert_int_eq(e.kind, DOC_SPECIAL_FORM);
    ck_assert_str_eq(e.signature, "(quote form)");
    doc_entry_free(&e);

    // The reader's literals (#93) are documented but not bound
    const char *literals[] = {"true", "false", "nil", "inf", "-inf"};
    for (size_t i = 0; i < sizeof literals / sizeof literals[0]; i++) {
        ck_assert_msg(doc_lookup(in.global, literals[i], &e), "`%s` not found", literals[i]);
        ck_assert_int_eq(e.kind, DOC_LITERAL);
        ck_assert_ptr_null(e.signature);
        ck_assert_ptr_nonnull(e.doc);
        doc_entry_free(&e);
    }

    ck_assert(doc_lookup(in.global, "missing", &e));  // still a binding
    ck_assert_int_eq(e.kind, DOC_VALUE);
    doc_entry_free(&e);

    ck_assert(!doc_lookup(in.global, "no-such-name", &e));
    interp_free(&in);
}
END_TEST

START_TEST(test_lookup_user_definitions)
{
    Interp in; interp_init(&in);
    run(&in, "(fn f (a (b c) *r) a)");
    run(&in, "(define-macro m (lambda (*_) nil))");
    run(&in, "(define g (lambda () 1))");
    run(&in, "(define x 5)");
    DocEntry e;

    ck_assert(doc_lookup(in.global, "f", &e));  // destructuring and *rest as written
    ck_assert_int_eq(e.kind, DOC_FUNCTION);
    ck_assert_str_eq(e.signature, "(f a (b c) *r)");
    ck_assert_ptr_null(e.doc);
    ck_assert_ptr_null(e.group);
    doc_entry_free(&e);

    ck_assert(doc_lookup(in.global, "m", &e));
    ck_assert_int_eq(e.kind, DOC_MACRO);
    ck_assert_str_eq(e.signature, "(m *_)");
    doc_entry_free(&e);

    ck_assert(doc_lookup(in.global, "g", &e));
    ck_assert_str_eq(e.signature, "(g)");
    doc_entry_free(&e);

    ck_assert(doc_lookup(in.global, "x", &e));
    ck_assert_int_eq(e.kind, DOC_VALUE);
    ck_assert_ptr_null(e.doc);
    doc_entry_free(&e);

    // Docs belong to the value: a second name for a built-in shares them.
    run(&in, "(define first car)");
    ck_assert(doc_lookup(in.global, "first", &e));
    ck_assert_str_eq(e.signature, "(car lst)");
    assert_contains(e.doc, "first element");
    doc_entry_free(&e);

    // Redefining a built-in name replaces its docs with the new value's (none).
    run(&in, "(define map (lambda (x) x))");
    ck_assert(doc_lookup(in.global, "map", &e));
    ck_assert_str_eq(e.signature, "(map x)");
    ck_assert_ptr_null(e.doc);
    doc_entry_free(&e);
    interp_free(&in);
}
END_TEST

// doc_set is the hook for attaching docstrings at definition time (#98 part 2).
START_TEST(test_doc_set)
{
    Interp in; interp_init(&in);
    run(&in, "(define sq (lambda (x) (* x x)))");
    Value *fn = run(&in, "sq");
    Value *text = run(&in, "\"Square x.\"");
    ck_assert(doc_set(fn, text));
    ck_assert(!doc_set(run(&in, "5"), text));
    gc_collect(&in.gc, in.global);  // the doc string is reachable through the function
    DocEntry e;
    ck_assert(doc_lookup(in.global, "sq", &e));
    ck_assert_str_eq(e.doc, "Square x.");
    doc_entry_free(&e);
    interp_free(&in);
}
END_TEST

// The docs attached at startup survive collections.
START_TEST(test_docs_survive_gc)
{
    Interp in; interp_init(&in);
    for (int i = 0; i < 3; i++) gc_collect(&in.gc, in.global);
    run(&in, "(foldl (lambda (acc x) (cons (string x) acc)) nil '(1 2 3 4 5 6 7 8 9))");
    gc_collect(&in.gc, in.global);
    DocEntry e;
    ck_assert(doc_lookup(in.global, "car", &e));
    ck_assert_str_eq(e.signature, "(car lst)");
    assert_contains(e.doc, "first element");
    doc_entry_free(&e);
    interp_free(&in);
}
END_TEST

// ---- Output ------------------------------------------------------------------

START_TEST(test_doc_form)
{
    Interp in; interp_init(&in);
    char *out = doc_output(&in, "(doc foldl)");
    ck_assert_msg(strncmp(out, "foldl: function\n  (foldl f acc lst)\n\nReduce", 43) == 0, "got:\n%s", out);
    free(out);

    out = doc_output(&in, "(doc 'foldl)");  // a quoted name works too
    assert_contains(out, "(foldl f acc lst)");
    free(out);

    out = doc_output(&in, "(doc get)");
    assert_contains(out, "get: function\n  (get d key)\n  (get d key default)\n\n");
    free(out);

    out = doc_output(&in, "(doc contains?)");
    assert_contains(out, "doc: nothing named `contains?`");
    assert_contains(out, "Did you mean: contains");
    free(out);

    // A literal reaches doc as its value, and finds its entry (#93)
    out = doc_output(&in, "(doc true)");
    assert_contains(out, "true: literal\n");
    free(out);
    out = doc_output(&in, "(doc nil)");
    assert_contains(out, "nil: literal\n");
    free(out);
    out = doc_output(&in, "(doc -inf)");
    assert_contains(out, "-inf: literal\n");
    free(out);
    out = doc_output(&in, "(doc 'false)");
    assert_contains(out, "false: literal\n");
    free(out);

    // Local bindings are visible
    out = doc_output(&in, "((lambda (local) (doc local)) 1)");
    assert_contains(out, "local: value");
    free(out);

    ck_assert_panics(&in, "(doc)", "doc expects one name, as in (doc foldl), but got 0 arguments");
    ck_assert_panics(&in, "(doc 5)", "doc expects a name, as in (doc foldl), but got 5");
    interp_free(&in);
}
END_TEST

START_TEST(test_wrapping)
{
    Interp in; interp_init(&in);
    char *out = doc_output(&in, "(doc lambda)");
    for (char *line = out; *line;) {
        char *nl = strchr(line, '\n');
        size_t len = nl ? (size_t)(nl - line) : strlen(line);
        ck_assert_msg(len <= 80, "line longer than 80: %.*s", (int)len, line);
        if (!nl) break;
        line = nl + 1;
    }
    // A list item's continuation is indented under its text
    assert_contains(out, "\n- `*name` as the last parameter");
    assert_contains(out, "\n  ");
    free(out);
    interp_free(&in);
}
END_TEST

START_TEST(test_print_all)
{
    Interp in; interp_init(&in);
    // `--all` lists the prelude's root, so an undocumented value there is
    // listed under Other. Only C can put one there (#346).
    UT_string *key = gc_alloc_string(&in.gc);
    GC_ROOT(&in.gc, key);
    utstring_printf(key, "zz-user");
    set_var(&in.gc, prelude_root(in.global), key, make_int(&in.gc, 1));
    FILE *f = tmpfile();
    doc_print_all(f, in.global);
    char *out = slurp(f);
    fclose(f);
    char line[256];
    assert_contains(out, "Lists\n");
    snprintf(line, sizeof line, "  %-18s %-14s%s", "foldl", "function", "(foldl f acc lst)  Reduce `lst` from the left");
    assert_contains(out, line);
    assert_contains(out, "(get d key) | (get d key default)");
    snprintf(line, sizeof line, "  %-18s %-14s%s", "quote", "special form", "(quote form)  Return");
    assert_contains(out, line);
    snprintf(line, sizeof line, "  %-18s %-14s%s", "nil", "literal", "The empty list");
    assert_contains(out, line);
    snprintf(line, sizeof line, "Other\n  %-18s %-14s%s\n", "zz-user", "value", "(no documentation)");
    assert_contains(out, line);
    // Every table entry appears
    for (size_t i = 0; i < builtin_doc_count; i++) {
        char needle[64];
        snprintf(needle, sizeof needle, "\n  %-18s ", builtin_docs[i].name);
        assert_contains(out, needle);
    }
    free(out);
    interp_free(&in);
}
END_TEST

START_TEST(test_markdown_links)
{
    Interp in; interp_init(&in);
    // Written into a fresh directory under the test's working directory.
    const char *dir = "test_doc_markdown";
    make_dir(dir);
    ck_assert(doc_write_markdown(in.global, dir));

    char *page = read_page(dir, "lists.md");
    assert_contains(page, "<a id=\"foldl\"></a>\n\n## `foldl`\n\n*function*\n\n```lisp\n(foldl f acc lst)\n```\n");
    // Same-page links use a fragment, other pages the file
    assert_contains(page, "[`foldl`](#foldl)");  // from foldr's text
    assert_contains(page, "[`nil`](#nil)");
    assert_contains(page, "[`false`](logic.md#false)");
    assert_contains(page, "[Reference index](index.md)");
    // Parameter names that aren't bindings stay plain
    assert_contains(page, "Reduce `lst` from the left");
    free(page);

    page = read_page(dir, "logic.md");
    // An entry doesn't link to itself
    assert_contains(page, "Literal syntax, like a number: `true` is not");
    free(page);

    page = read_page(dir, "index.md");
    assert_contains(page, "| [`<=`](comparison.md#lt-eq) | function |");
    assert_contains(page, "- [Lists](lists.md): ");
    free(page);

    for (size_t g = 0; g < doc_group_count; g++) {
        char file[128];
        snprintf(file, sizeof file, "%s/%s.md", dir, doc_groups[g].id);
        remove(file);
    }
    char index[128];
    snprintf(index, sizeof index, "%s/index.md", dir);
    remove(index);
    remove_dir(dir);
    interp_free(&in);
}
END_TEST

// Whether `msg` is an arity panic for a call with `k` arguments: every
// intrinsic's arity error ends "... but got <k>" or "... but got <k> argument(s)".
// The probe arguments are `nil`, whose repr is "()", so a type error's
// "but got ()" can't be mistaken for one.
static bool is_arity_message(const char *msg, int k) {
    char needle[32];
    snprintf(needle, sizeof needle, "but got %d", k);
    const char *at = strstr(msg, needle);
    if (at == NULL) return false;
    const char *rest = at + strlen(needle);
    return *rest == '\0' || strncmp(rest, " argument", 9) == 0;
}

// A call of `name` with `k` nil arguments panicked with an arity error?
// Sets *panicked to whether it panicked at all.
static bool call_has_arity_panic(Interp *in, const char *name, int k, bool *panicked) {
    char src[256];
    int n = snprintf(src, sizeof src, "(%s", name);
    for (int i = 0; i < k; i++) n += snprintf(src + n, sizeof src - (size_t)n, " nil");
    snprintf(src + n, sizeof src - (size_t)n, ")");
    *panicked = eval_panics(in, src);
    return *panicked && is_arity_message(panic_message(), k);
}

// The arity a signature promises: the smallest and largest argument count over
// its forms, `max` being -1 when any form ends in a `*rest` parameter. Each
// line is `(name p1 p2 ... *rest)` with flat parameters.
static void signature_arity(const char *sig, int *min, int *max) {
    *min = -1;
    *max = 0;
    bool variadic = false;
    const char *p = sig;
    while (*p) {
        const char *nl = strchr(p, '\n');
        size_t len = nl ? (size_t)(nl - p) : strlen(p);
        int params = 0;
        bool rest = false;
        bool in_token = false;
        int token = 0;  // 0 is the name
        for (size_t i = 1; i + 1 < len; i++) {  // between the outer parentheses
            ck_assert_msg(p[i] != '(' && p[i] != ')', "nested parameter in signature: %s", sig);
            if (p[i] == ' ') {
                in_token = false;
            } else if (!in_token) {
                in_token = true;
                if (token > 0) {
                    if (p[i] == '*') rest = true; else params++;
                }
                token++;
            }
        }
        if (*min < 0 || params < *min) *min = params;
        if (params > *max) *max = params;
        if (rest) variadic = true;
        p += len + (nl ? 1 : 0);
    }
    if (variadic) *max = -1;
}

// An intrinsic function's doc signature must state its real arity (min, max,
// variadic) so a static checker can trust it (#284). Calls just outside the
// documented range must panic with an arity error; calls inside it must not.
START_TEST(test_signatures_match_arity)
{
    Interp in; interp_init(&in);
    FILE *sink = tmpfile();  // print and write have to write somewhere
    ck_assert_ptr_nonnull(sink);
    intrinsic_set_print_stream(sink);
    int checked = 0;
    for (size_t i = 0; i < builtin_doc_count; i++) {
        const BuiltinDoc *e = &builtin_docs[i];
        UT_string *key;
        if (!is_global_binding(in.global, e->name, &key)) continue;
        Value *value = get_var(in.global, key);
        if (value->type != TYPE_FUNCTION || value->data.as_function->type != INTRINSIC_FUNCTION) continue;
        ck_assert_msg(e->signature != NULL, "`%s` needs a signature", e->name);
        int min, max;
        signature_arity(e->signature, &min, &max);
        bool panicked;
        if (min > 0) {
            ck_assert_msg(call_has_arity_panic(&in, e->name, min - 1, &panicked),
                          "`%s` documents at least %d argument(s), but %d did not give an arity panic",
                          e->name, min, min - 1);
        }
        if (max >= 0) {
            ck_assert_msg(call_has_arity_panic(&in, e->name, max + 1, &panicked),
                          "`%s` documents at most %d argument(s), but %d did not give an arity panic",
                          e->name, max, max + 1);
        }
        int top = max >= 0 ? max : min + 2;  // for a variadic, a couple past the required ones
        for (int k = min; k <= top; k++) {
            if (strcmp(e->name, "exit") == 0 && k == 0) continue;  // would end the test process
            bool arity = call_has_arity_panic(&in, e->name, k, &panicked);
            ck_assert_msg(!arity, "`%s` documents %d argument(s) as valid but panics: %s", e->name, k,
                          panic_message());
        }
        checked++;
    }
    intrinsic_set_print_stream(NULL);
    fclose(sink);
    ck_assert_msg(checked > 50, "only %d intrinsics checked", checked);
    interp_free(&in);
}
END_TEST

Suite *doc_suite(void) {
    Suite *s = suite_create("Doc");
    TCase *tc = tcase_create("Core");
    tcase_set_timeout(tc, 300);
    tcase_add_test(tc, test_every_global_is_documented);
    tcase_add_test(tc, test_internal_names_hidden);
    tcase_add_test(tc, test_table_entries_are_consistent);
    tcase_add_test(tc, test_anchors_are_unique);
    tcase_add_test(tc, test_lookup_kinds_and_signatures);
    tcase_add_test(tc, test_lookup_user_definitions);
    tcase_add_test(tc, test_doc_set);
    tcase_add_test(tc, test_docs_survive_gc);
    tcase_add_test(tc, test_doc_form);
    tcase_add_test(tc, test_wrapping);
    tcase_add_test(tc, test_print_all);
    tcase_add_test(tc, test_markdown_links);
    tcase_add_test(tc, test_signatures_match_arity);
    suite_add_tcase(s, tc);
    return s;
}

int main(int argc, char **argv) {
    SRunner *sr = srunner_create(doc_suite());
    int number_failed = run_test_tier(sr, argc, argv);
    srunner_free(sr);
    return number_failed == 0 ? EXIT_SUCCESS : EXIT_FAILURE;
}
