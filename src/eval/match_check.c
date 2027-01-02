// The check for a missed variant in a `match` (#409): see match_check.h for
// what must be covered.
//
// First, what can come in each position is worked out from all the clauses'
// patterns there: its cases (`cases_of`), and the same for each part of a case.
// Then the search for a case that no clause matches is the usual algorithm
// (Maranget, "Warnings for pattern matching", 2007): a matrix with a row of
// patterns for each clause and a column for each position, at first one. Take
// the first column and each of its cases; keep the rows that can match that
// case, with a column for each part of it in the first one's place; and look for
// a missed case in what is left. The cases of a column don't depend on the rows
// that are left, so the order of the columns can't change the answer.
//
// Matrices, rows and cases are Lyra lists. The patterns in them are in a normal
// form, told apart by the first element:
//
//   a symbol             matches anything: a variable, or `_`
//   (true pattern ...)   a list with an element for each pattern
//   (false pattern ...)  one with that many elements or more: a rest pattern
//   (() literal)         a literal, or a value pattern, as the form `(unquote expr)`
//   (constructor pattern ...)
//
// A case is `(head cases ...)`: a pattern whose parts all match anything, and the
// list of cases of each part. The head `_` stands for every value that the other
// heads leave over.

#include "eval/match_check.h"
#include "eval/names.h"
#include "panic/panic.h"
#include "panic/stack_guard.h"
#include "reader/parser.h"
#include "types/boolean.h"
#include "types/list.h"
#include "types/record.h"
#include "types/repr.h"
#include "types/symbol.h"

// How many patterns `cases_of` and rows the search may look at, together, before
// the check gives up: a second or two. Only patterns that combine in very many
// ways come near this.
#define MAX_WORK 2000000

typedef enum PatternKind { MATCHES_ANY, MATCHES_LIST, MATCHES_LONGER, MATCHES_LITERAL, MATCHES_VARIANT } PatternKind;

static PatternKind kind_of(Value *pattern) {
    if (pattern->type == TYPE_SYMBOL) return MATCHES_ANY;
    Value *head = list_head(pattern);
    if (head == TRUE) return MATCHES_LIST;
    if (head == FALSE) return MATCHES_LONGER;
    return is_nil(head) ? MATCHES_LITERAL : MATCHES_VARIANT;
}

static bool is_list_kind(PatternKind kind) {
    return kind == MATCHES_LIST || kind == MATCHES_LONGER;
}

static Value *literal_pattern(GC *gc, Value *literal) {
    return gc_alloc_cons_value(gc, NIL, gc_alloc_cons_value(gc, literal, NIL));
}

// ---- The normal form ------------------------------------------------------------

static Value *normalize(GC *gc, Value *pattern);

// The quoted literal `value`: a list is one of the literals in it.
static Value *normalize_literal(GC *gc, Value *value) {
    stack_guard_check();
    if (value->type != TYPE_CONS) return literal_pattern(gc, value);
    Value *result = NIL;
    size_t roots = gc_root_depth(gc);
    GC_ROOT(gc, value);
    GC_ROOT(gc, result);
    for (; !is_nil(value); value = list_tail(value)) {
        result = gc_alloc_cons_value(gc, normalize_literal(gc, list_head(value)), result);
    }
    result = gc_alloc_cons_value(gc, TRUE, list_reverse(gc, result));
    gc_root_restore(gc, roots);
    return result;
}

static Value *normalize(GC *gc, Value *pattern) {
    stack_guard_check();
    if (pattern->type == TYPE_SYMBOL) return pattern;
    if (pattern->type != TYPE_CONS) return literal_pattern(gc, pattern);
    Value *head = list_head(pattern);
    if (symbol_is(head, "unquote") || symbol_is(head, "unquote-splicing")) {
        return list_length(pattern) == 2 ? literal_pattern(gc, pattern) : head;  // malformed: `match` reports it
    }
    if (symbol_is(head, "quote") && list_length(pattern) == 2) return normalize_literal(gc, list_index(pattern, 1));
    Value *result = NIL, *tag = TRUE;
    size_t roots = gc_root_depth(gc);
    GC_ROOT(gc, pattern);
    GC_ROOT(gc, result);
    GC_ROOT(gc, tag);
    if (constructor_variant(head) != NULL) {
        tag = head;
        pattern = list_tail(pattern);
    }
    for (; !is_nil(pattern); pattern = list_tail(pattern)) {
        // Asked of the pattern as written: normalized, `*x` and `(*x)` look alike
        if (tag == TRUE && is_nil(list_tail(pattern)) && reader_is_spread(list_head(pattern))) {
            tag = FALSE;
            break;
        }
        result = gc_alloc_cons_value(gc, normalize(gc, list_head(pattern)), result);
    }
    result = gc_alloc_cons_value(gc, tag, list_reverse(gc, result));
    gc_root_restore(gc, roots);
    return result;
}

// ---- Matching a pattern with a case -----------------------------------------------

static bool same_literal(Value *a, Value *b) {
    a = list_index(a, 1);
    b = list_index(b, 1);
    // A macro can put a value in a pattern whose type has no `=`
    if (a->type == TYPE_RECORD || b->type == TYPE_RECORD) return a == b;
    return values_equal(a, b);
}

static bool same_variant(Value *a, Value *b) {
    const Variant *va = constructor_variant(list_head(a)), *vb = constructor_variant(list_head(b));
    return va->index == vb->index && record_types_same(va->type, vb->type);
}

// Whether `pattern` matches some value of the case `head`. It then matches
// them all, as far as `head` tells them apart.
static bool fits(Value *pattern, Value *head) {
    PatternKind kind = kind_of(pattern), head_kind = kind_of(head);
    if (kind == MATCHES_ANY) return true;
    if (kind == MATCHES_LONGER) return is_list_kind(head_kind) && list_length(pattern) <= list_length(head);
    if (kind != head_kind) return false;
    if (kind == MATCHES_LITERAL) return same_literal(pattern, head);
    if (kind == MATCHES_VARIANT) return same_variant(pattern, head);
    return list_length(pattern) == list_length(head);
}

static size_t part_count(Value *head) {
    PatternKind kind = kind_of(head);
    return kind == MATCHES_ANY || kind == MATCHES_LITERAL ? 0 : (size_t)list_length(head) - 1;
}

// `count` times `item`, then the elements of `rest`.
static Value *repeat_before(GC *gc, Value *item, size_t count, Value *rest) {
    size_t roots = gc_root_depth(gc);
    GC_ROOT(gc, item);
    while (count-- > 0) rest = gc_alloc_cons_value(gc, item, rest);
    gc_root_restore(gc, roots);
    return rest;
}

// The parts of `pattern`, which fits the case `head`, one for each part of the
// case, then the elements of `rest`. `any` is a pattern that matches anything.
static Value *parts_for(GC *gc, Value *pattern, Value *head, Value *any, Value *rest) {
    size_t count = part_count(head), given = part_count(pattern);
    size_t roots = gc_root_depth(gc);
    GC_ROOT(gc, pattern);
    rest = repeat_before(gc, any, count - given, rest);
    if (given > 0) rest = list_concat(gc, list_tail(pattern), rest);
    gc_root_restore(gc, roots);
    return rest;
}

// ---- What can come in a position --------------------------------------------------

typedef struct Search {
    GC *gc;
    Value *any;  // a pattern that matches anything
    size_t work;  // see MAX_WORK
} Search;

static void add_work(Search *search, size_t amount) {
    search->work += amount;
    if (search->work > MAX_WORK) {
        lyra_panic_with_hint("add a clause for `_`",
                             "match: the patterns combine in too many ways to check whether a case is missed");
    }
}

static bool contains_case(Value *heads, Value *pattern) {
    for (; !is_nil(heads); heads = list_tail(heads)) {
        if (fits(pattern, list_head(heads))) return true;
    }
    return false;
}

// The least length over `after` that a list needs for `patterns` to treat it
// unlike one of length `after`, or -1. (Lengths in between fit the same ones.)
static int next_length(Value *patterns, int after) {
    int next = -1;
    for (; !is_nil(patterns); patterns = list_tail(patterns)) {
        PatternKind kind = kind_of(list_head(patterns));
        if (!is_list_kind(kind)) continue;
        int length = (int)part_count(list_head(patterns));
        if (length <= after && kind == MATCHES_LIST) length++;
        if (length > after && (next < 0 || length < next)) next = length;
    }
    return next;
}

// The heads of the cases that `patterns`, all of the clauses' patterns in one
// position, are about. If `strict`, any value can come there. Otherwise only
// what some pattern accepts.
static Value *heads_of(GC *gc, Value *patterns, bool strict, Value *any) {
    Value *heads = NIL, *head = NIL;
    size_t roots = gc_root_depth(gc);
    GC_ROOT(gc, patterns);
    GC_ROOT(gc, heads);
    GC_ROOT(gc, head);
    bool open = strict, has_list = false, has_variant = false, has_yes = false, has_no = false, has_other = false;
    for (Value *p = patterns; !is_nil(p); p = list_tail(p)) {
        Value *pattern = list_head(p);
        PatternKind kind = kind_of(pattern);
        if (kind == MATCHES_ANY) open = true;
        has_list |= is_list_kind(kind);
        has_variant |= kind == MATCHES_VARIANT;
        if (kind != MATCHES_LITERAL || contains_case(heads, pattern)) continue;
        heads = gc_alloc_cons_value(gc, pattern, heads);
        Value *literal = list_index(pattern, 1);
        if (literal->type != TYPE_BOOLEAN) has_other = true;
        else *(literal->data.as_boolean ? &has_yes : &has_no) = true;
    }
    for (int length = has_list ? 0 : -1; length >= 0;) {
        // The longest is no pattern's exact length, so it stands for longer ones
        int next = next_length(patterns, length);
        head = repeat_before(gc, any, (size_t)length, NIL);
        head = gc_alloc_cons_value(gc, next < 0 ? FALSE : TRUE, head);
        bool comes = open;
        for (Value *p = patterns; !comes && !is_nil(p); p = list_tail(p)) comes = fits(list_head(p), head);
        if (comes) heads = gc_alloc_cons_value(gc, head, heads);
        length = next;
    }
    for (Value *p = patterns; has_variant && !is_nil(p); p = list_tail(p)) {
        Value *pattern = list_head(p);
        if (kind_of(pattern) != MATCHES_VARIANT || contains_case(heads, pattern)) continue;
        for (Value *c = constructor_variant(list_head(pattern))->type->constructors; !is_nil(c); c = list_tail(c)) {
            head = repeat_before(gc, any, constructor_variant(list_head(c))->field_count, NIL);
            head = gc_alloc_cons_value(gc, list_head(c), head);
            heads = gc_alloc_cons_value(gc, head, heads);
        }
    }
    // Constructors, lists or both booleans leave nothing over, taken by
    // themselves. Another literal beside them means that other values come too.
    bool both = has_yes && has_no;
    bool closed = has_variant || has_list || both;
    if (open && (has_other || (has_yes != has_no) || !closed)) {
        head = any;  // shown as the other boolean, if there is only one
        if (!closed && !has_other && (has_yes || has_no)) head = literal_pattern(gc, has_yes ? FALSE : TRUE);
        heads = gc_alloc_cons_value(gc, head, heads);
    }
    gc_root_restore(gc, roots);
    return list_reverse(gc, heads);
}

// The cases of a position, from all of the clauses' patterns there.
static Value *cases_of(Search *search, Value *patterns, bool strict) {
    stack_guard_check();
    GC *gc = search->gc;
    Value *any = search->any;
    Value *cases = NIL, *heads = NIL, *rows = NIL, *parts = NIL, *column = NIL;
    size_t roots = gc_root_depth(gc);
    GC_ROOT(gc, patterns);
    GC_ROOT(gc, cases);
    GC_ROOT(gc, heads);
    GC_ROOT(gc, rows);
    GC_ROOT(gc, parts);
    GC_ROOT(gc, column);
    for (heads = heads_of(gc, patterns, strict, any); !is_nil(heads); heads = list_tail(heads)) {
        Value *head = list_head(heads);
        size_t count = part_count(head);
        bool named = false;
        add_work(search, (size_t)list_length(patterns));
        rows = NIL;
        for (Value *p = patterns; count > 0 && !is_nil(p); p = list_tail(p)) {
            if (!fits(list_head(p), head)) continue;
            named |= kind_of(list_head(p)) != MATCHES_ANY;
            add_work(search, count);
            rows = gc_alloc_cons_value(gc, parts_for(gc, list_head(p), head, any, NIL), rows);
        }
        parts = NIL;
        // With no pattern for the case itself, the search never looks at its parts
        for (size_t i = 0; named && i < count; i++) {
            bool has_any = false;
            column = NIL;
            for (Value *r = rows; !is_nil(r); r = list_tail(r)) {
                Value *part = list_head(list_head(r));
                r->data.as_cons->car = list_tail(list_head(r));
                if (kind_of(part) == MATCHES_ANY) {
                    if (has_any) continue;  // one is enough
                    has_any = true;
                }
                column = gc_alloc_cons_value(gc, part, column);
            }
            // A constructor's fields are strict, and a list's elements as it is
            column = cases_of(search, column, strict || kind_of(head) == MATCHES_VARIANT);
            parts = gc_alloc_cons_value(gc, column, parts);
        }
        parts = gc_alloc_cons_value(gc, head, list_reverse(gc, parts));
        cases = gc_alloc_cons_value(gc, parts, cases);
    }
    gc_root_restore(gc, roots);
    return list_reverse(gc, cases);
}

// ---- The search ----------------------------------------------------------------------

// The rows of `rows` whose first pattern fits the case `head`, with columns for
// its parts in place of the first. If `head` is NULL, the rows whose first
// pattern matches anything, without the first column.
static Value *rows_for(Search *search, Value *rows, Value *head) {
    GC *gc = search->gc;
    Value *result = NIL;
    size_t roots = gc_root_depth(gc);
    GC_ROOT(gc, result);
    for (; !is_nil(rows); rows = list_tail(rows)) {
        Value *row = list_head(rows), *first = list_head(row);
        row = list_tail(row);
        if (head == NULL ? kind_of(first) != MATCHES_ANY : !fits(first, head)) continue;
        if (head != NULL) row = parts_for(gc, first, head, search->any, row);
        result = gc_alloc_cons_value(gc, row, result);
    }
    gc_root_restore(gc, roots);
    return list_reverse(gc, result);
}

// Whether some row's first pattern is for the case `head`, not for anything.
static bool names_case(Value *rows, Value *head) {
    for (; !is_nil(rows); rows = list_tail(rows)) {
        Value *first = list_head(list_head(rows));
        if (kind_of(first) != MATCHES_ANY && fits(first, head)) return true;
    }
    return false;
}

// Whether some row of `rows` matches anything at all.
static bool matches_everything(Value *rows) {
    for (; !is_nil(rows); rows = list_tail(rows)) {
        Value *p = list_head(rows);
        while (!is_nil(p) && kind_of(list_head(p)) == MATCHES_ANY) p = list_tail(p);
        if (is_nil(p)) return true;
    }
    return false;
}

// A case that no row of `rows` matches, as a list with a pattern for each
// column, or NULL if there is none. `columns` has the cases of each column.
static Value *missed_case(Search *search, Value *rows, Value *columns) {
    stack_guard_check();
    GC *gc = search->gc;
    if (is_nil(rows)) return repeat_before(gc, search->any, (size_t)list_length(columns), NIL);
    if (matches_everything(rows)) return NULL;  // also when no column is left
    add_work(search, (size_t)list_length(rows));
    Value *missed = NULL, *left = NIL, *parts = NIL;
    size_t roots = gc_root_depth(gc);
    GC_ROOT(gc, rows);
    GC_ROOT(gc, columns);
    GC_ROOT(gc, missed);
    GC_ROOT(gc, left);
    GC_ROOT(gc, parts);
    bool did_unnamed = false;
    for (Value *cases = list_head(columns); missed == NULL && !is_nil(cases); cases = list_tail(cases)) {
        Value *head = list_head(list_head(cases));
        if (!names_case(rows, head)) {
            // Only the rows that match anything are left. They are the same for
            // every such case, and trying each would take time exponential in
            // their number.
            if (did_unnamed) continue;
            did_unnamed = true;
            left = rows_for(search, rows, NULL);
            missed = missed_case(search, left, list_tail(columns));
        } else {
            left = rows_for(search, rows, head);
            parts = list_concat(gc, list_tail(list_head(cases)), list_tail(columns));
            missed = missed_case(search, left, parts);
            if (missed == NULL) continue;
            // Put the parts back together
            parts = NIL;
            for (size_t count = part_count(head); count > 0; count--) {
                parts = gc_alloc_cons_value(gc, list_head(missed), parts);
                missed = list_tail(missed);
            }
            if (kind_of(head) != MATCHES_LITERAL) head = gc_alloc_cons_value(gc, list_head(head), list_reverse(gc, parts));
        }
        if (missed != NULL) missed = gc_alloc_cons_value(gc, head, missed);
    }
    gc_root_restore(gc, roots);
    return missed;
}

// ---- Reporting --------------------------------------------------------------------

// Append `pattern` as a program would write it.
static void append_pattern(GC *gc, UT_string *out, Value *pattern) {
    stack_guard_check();
    switch (kind_of(pattern)) {
        case MATCHES_ANY: utstring_printf(out, "_"); break;
        case MATCHES_LITERAL: {
            Value *literal = list_index(pattern, 1);
            const char *prefix = literal->type == TYPE_SYMBOL ? "'" : "";
            if (literal->type == TYPE_CONS) {  // a value pattern
                prefix = ",";
                literal = list_index(literal, 1);
            }
            utstring_printf(out, "%s%s", prefix, utstring_body(repr_code(gc, NULL, literal)));
            break;
        }
        case MATCHES_LIST:
        case MATCHES_LONGER:
        case MATCHES_VARIANT: {
            bool is_variant = kind_of(pattern) == MATCHES_VARIANT, is_longer = kind_of(pattern) == MATCHES_LONGER;
            utstring_printf(out, "(");
            if (is_variant) utstring_printf(out, "%s", utstring_body(repr(gc, name_datum(gc, constructor_variant(list_head(pattern))->name))));
            for (Value *p = list_tail(pattern); !is_nil(p); p = list_tail(p)) {
                if (is_variant || p != list_tail(pattern)) utstring_printf(out, " ");
                append_pattern(gc, out, list_head(p));
            }
            if (is_longer) utstring_printf(out, is_nil(list_tail(pattern)) ? "*_" : " *_");
            utstring_printf(out, ")");
            break;
        }
    }
}

// The first constructor in the normal pattern `pattern` that the name of doesn't
// mean in the `match`, or NULL. `*problem` then says why, and `*fix` what to do about
// it, or NULL.
static Value *unusable_constructor(GC *gc, Value *pattern, ConstructorNameCheck check, void *ctx,
                                   const char **problem, const char **fix) {
    stack_guard_check();
    PatternKind kind = kind_of(pattern);
    if (kind == MATCHES_VARIANT && (*problem = check(gc, list_head(pattern), ctx, fix)) != NULL) return list_head(pattern);
    if (kind == MATCHES_ANY || kind == MATCHES_LITERAL) return NULL;
    for (Value *p = list_tail(pattern); !is_nil(p); p = list_tail(p)) {
        Value *found = unusable_constructor(gc, list_head(p), check, ctx, problem, fix);
        if (found != NULL) return found;
    }
    return NULL;
}

void check_match_covers(GC *gc, Value *clauses, ConstructorNameCheck check, void *ctx) {
    Value *rows = NIL, *patterns = NIL;
    size_t roots = gc_root_depth(gc);
    GC_ROOT(gc, clauses);
    GC_ROOT(gc, rows);
    GC_ROOT(gc, patterns);
    for (; !is_nil(clauses); clauses = list_tail(clauses)) {
        Value *clause = list_head(clauses);
        if (clause->type != TYPE_CONS || is_nil(clause)) {
            gc_root_restore(gc, roots);
            return;
        }
        patterns = gc_alloc_cons_value(gc, normalize(gc, list_head(clause)), patterns);
        rows = gc_alloc_cons_value(gc, gc_alloc_cons_value(gc, list_head(patterns), NIL), rows);
    }
    rows = list_reverse(gc, rows);
    if (matches_everything(rows)) {  // usually by a clause for `_`
        gc_root_restore(gc, roots);
        return;
    }
    patterns = list_reverse(gc, patterns);
    Search search = {gc, symbol_from_char(gc, "_"), 0};
    GC_ROOT(gc, search.any);
    Value *columns = gc_alloc_cons_value(gc, cases_of(&search, patterns, false), NIL);
    GC_ROOT(gc, columns);
    Value *missed = missed_case(&search, rows, columns);
    if (missed != NULL) {
        GC_ROOT(gc, missed);
        UT_string *text = gc_alloc_string(gc);
        GC_ROOT(gc, text);
        append_pattern(gc, text, list_head(missed));
        const char *problem = NULL, *fix = NULL;
        if (unusable_constructor(gc, list_head(missed), check, ctx, &problem, &fix) != NULL) {
            char hint[REPR_SHORT_MAX + 100];
            snprintf(hint, sizeof hint, "%s%sadd a clause for `_`", fix != NULL ? fix : "", fix != NULL ? ", or " : "");
            lyra_panic_with_hint(hint, "match can miss `%s`, but %s", utstring_body(text), problem);
        }
        lyra_panic_with_hint("add a clause for it, or one for `_`", "match can miss `%s`", utstring_body(text));
    }
    gc_root_restore(gc, roots);
}
