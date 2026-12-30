// The check for a missed variant in a `match` (#409): see match_check.h for
// what must be covered.
//
// It is the usual algorithm (Maranget, "Warnings for pattern matching", 2007):
// a matrix with a row of patterns for each clause and a column for each value
// matched, at first one. To find a case no row matches, take the first column
// and each case (head) its patterns tell apart; keep the rows that can match
// that head, with a column for each part of it in the first one's place; and
// look for a missed case in what is left. If the patterns don't tell apart
// every case, the rest is one more, which only the variables match.
//
// Matrices and rows are Lyra lists. The patterns in them are in a normal form,
// told apart by the first element:
//
//   a symbol         matches anything: a variable, or `_`
//   ()               the empty list
//   (true head tail) a list with at least one element
//   (false)          any list: a rest pattern
//   (() literal)     a literal, or a value pattern, as the form `(unquote expr)`
//   (constructor pattern ...)

#include "eval/match_check.h"
#include "panic/panic.h"
#include "panic/stack_guard.h"
#include "reader/parser.h"
#include "types/boolean.h"
#include "types/list.h"
#include "types/record.h"
#include "types/repr.h"
#include "types/symbol.h"

typedef enum PatternKind { MATCHES_ANY, MATCHES_NIL, MATCHES_CONS, MATCHES_LIST, MATCHES_LITERAL, MATCHES_VARIANT } PatternKind;

static PatternKind kind_of(Value *pattern) {
    if (pattern->type == TYPE_SYMBOL) return MATCHES_ANY;
    if (is_nil(pattern)) return MATCHES_NIL;
    Value *head = list_head(pattern);
    if (head == TRUE) return MATCHES_CONS;
    if (head == FALSE) return MATCHES_LIST;
    return is_nil(head) ? MATCHES_LITERAL : MATCHES_VARIANT;
}

static Value *pair_of(GC *gc, Value *first, Value *second) {
    size_t roots = gc_root_depth(gc);
    GC_ROOT(gc, first);
    second = gc_alloc_cons_value(gc, second, NIL);
    gc_root_restore(gc, roots);
    return gc_alloc_cons_value(gc, first, second);
}

static Value *cons_pattern(GC *gc, Value *head, Value *tail) {
    return gc_alloc_cons_value(gc, TRUE, pair_of(gc, head, tail));
}

static Value *literal_pattern(GC *gc, Value *literal) {
    return pair_of(gc, NIL, literal);
}

// ---- The normal form ------------------------------------------------------------

static Value *normalize(GC *gc, Value *pattern);

// The quoted literal `value`: a list is one of the literals in it.
static Value *normalize_literal(GC *gc, Value *value) {
    stack_guard_check();
    if (is_nil(value)) return NIL;
    if (value->type != TYPE_CONS) return literal_pattern(gc, value);
    Value *result = NIL;
    size_t roots = gc_root_depth(gc);
    GC_ROOT(gc, result);
    Value *reversed = list_reverse(gc, value);
    GC_ROOT(gc, reversed);
    for (; !is_nil(reversed); reversed = list_tail(reversed)) {
        result = cons_pattern(gc, normalize_literal(gc, list_head(reversed)), result);
    }
    gc_root_restore(gc, roots);
    return result;
}

// The normal forms of the patterns in the list `patterns`, last first.
static Value *normalize_reversed(GC *gc, Value *patterns) {
    Value *result = NIL;
    size_t roots = gc_root_depth(gc);
    GC_ROOT(gc, patterns);
    GC_ROOT(gc, result);
    for (; !is_nil(patterns); patterns = list_tail(patterns)) {
        result = gc_alloc_cons_value(gc, normalize(gc, list_head(patterns)), result);
    }
    gc_root_restore(gc, roots);
    return result;
}

static Value *normalize(GC *gc, Value *pattern) {
    stack_guard_check();
    if (pattern->type == TYPE_SYMBOL || is_nil(pattern)) return pattern;
    if (pattern->type != TYPE_CONS) return literal_pattern(gc, pattern);
    if (reader_is_spread(pattern)) return gc_alloc_cons_value(gc, FALSE, NIL);
    Value *head = list_head(pattern);
    if (symbol_is(head, "unquote") || symbol_is(head, "unquote-splicing")) {
        return list_length(pattern) == 2 ? literal_pattern(gc, pattern) : head;  // malformed: `match` reports it
    }
    if (symbol_is(head, "quote") && list_length(pattern) == 2) return normalize_literal(gc, list_index(pattern, 1));
    size_t roots = gc_root_depth(gc);
    GC_ROOT(gc, pattern);
    Value *result = NIL;
    GC_ROOT(gc, result);
    if (constructor_variant(head) != NULL) {
        result = normalize_reversed(gc, list_tail(pattern));
        result = gc_alloc_cons_value(gc, head, list_reverse(gc, result));
    } else {
        Value *reversed = normalize_reversed(gc, pattern);
        GC_ROOT(gc, reversed);
        if (kind_of(list_head(reversed)) == MATCHES_LIST) {
            // `*rest` is the tail itself. (Only the last element can be one.)
            result = list_head(reversed);
            reversed = list_tail(reversed);
        }
        for (; !is_nil(reversed); reversed = list_tail(reversed)) {
            result = cons_pattern(gc, list_head(reversed), result);
        }
    }
    gc_root_restore(gc, roots);
    return result;
}

// ---- The matrix -----------------------------------------------------------------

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

// Whether `a` and `b`, neither of which matches anything or any list, have
// the same head.
static bool same_head(Value *a, Value *b) {
    PatternKind kind = kind_of(a);
    if (kind != kind_of(b)) return false;
    return kind == MATCHES_LITERAL ? same_literal(a, b) : kind == MATCHES_VARIANT ? same_variant(a, b) : true;
}

// The patterns of the parts of `pattern`, and how many a head like it has.
static Value *parts_of(Value *pattern) {
    PatternKind kind = kind_of(pattern);
    return kind == MATCHES_CONS || kind == MATCHES_VARIANT ? list_tail(pattern) : NIL;
}

static size_t part_count(Value *pattern) {
    if (kind_of(pattern) == MATCHES_VARIANT) return constructor_variant(list_head(pattern))->field_count;
    return kind_of(pattern) == MATCHES_CONS ? 2 : 0;
}

// `count` times `item`, then the elements of `rest`.
static Value *repeat_before(GC *gc, Value *item, size_t count, Value *rest) {
    size_t roots = gc_root_depth(gc);
    GC_ROOT(gc, item);
    while (count-- > 0) rest = gc_alloc_cons_value(gc, item, rest);
    gc_root_restore(gc, roots);
    return rest;
}

// The rows of `rows` that match a first value with the head of `head`, with
// columns for its parts in place of the first. If `head` is NULL, those that
// match any value, without the first column. `any` is a pattern that matches
// anything.
static Value *rows_for(GC *gc, Value *rows, Value *head, Value *any) {
    Value *result = NIL;
    size_t roots = gc_root_depth(gc);
    GC_ROOT(gc, result);
    for (; !is_nil(rows); rows = list_tail(rows)) {
        Value *row = list_head(rows);
        Value *first = list_head(row);
        PatternKind kind = kind_of(first);
        row = list_tail(row);
        if (kind == MATCHES_ANY) {
            if (head != NULL) row = repeat_before(gc, any, part_count(head), row);
        } else if (head == NULL) {
            continue;
        } else if (kind == MATCHES_LIST) {
            if (kind_of(head) == MATCHES_CONS) {
                // (its elements are anything, and its tail any list)
                row = gc_alloc_cons_value(gc, any, gc_alloc_cons_value(gc, first, row));
            } else if (kind_of(head) != MATCHES_NIL && kind_of(head) != MATCHES_LIST) {
                continue;
            }
        } else if (same_head(first, head)) {
            row = list_concat(gc, parts_of(first), row);
        } else {
            continue;
        }
        result = gc_alloc_cons_value(gc, row, result);
    }
    gc_root_restore(gc, roots);
    return list_reverse(gc, result);
}

static bool heads_contain(Value *heads, Value *head) {
    for (; !is_nil(heads); heads = list_tail(heads)) {
        if (same_head(list_head(heads), head)) return true;
    }
    return false;
}

static void add_head(GC *gc, Value **heads, Value *head) {
    if (!heads_contain(*heads, head)) *heads = gc_alloc_cons_value(gc, head, *heads);
}

// Add to `*heads` the constructors of each type that has one in `named`, a list
// of constructor patterns with different heads: those named there, and the first
// of the others. No pattern tells the others apart, so the same rows match them
// all, and trying each would take time exponential in their number.
static void add_variant_heads(GC *gc, Value **heads, Value *named) {
    Value *head = NIL;
    size_t roots = gc_root_depth(gc);
    GC_ROOT(gc, named);
    GC_ROOT(gc, head);
    for (Value *n = named; !is_nil(n); n = list_tail(n)) {
        if (heads_contain(*heads, list_head(n))) continue;  // its type is done
        bool has_unnamed = false;
        for (Value *c = constructor_variant(list_head(list_head(n)))->type->constructors; !is_nil(c); c = list_tail(c)) {
            head = gc_alloc_cons_value(gc, list_head(c), NIL);
            if (!heads_contain(named, head)) {
                if (has_unnamed) continue;
                has_unnamed = true;
            }
            *heads = gc_alloc_cons_value(gc, head, *heads);
        }
    }
    gc_root_restore(gc, roots);
}

// The heads that the first column's patterns tell apart, for which `rows` is
// searched one at a time (last first). `*rest` is set if values with any other
// head must be covered too, and `*other` is then a pattern to show for them.
static Value *heads_of(GC *gc, Value *rows, bool strict, Value *any, bool *rest, Value **other) {
    Value *heads = NIL, *named = NIL, *head = NIL;
    bool has_any = false, has_cell = false, has_rest_pattern = false;
    size_t roots = gc_root_depth(gc);
    GC_ROOT(gc, heads);
    GC_ROOT(gc, named);
    GC_ROOT(gc, head);
    int literals = 0;
    for (; !is_nil(rows); rows = list_tail(rows)) {
        Value *first = list_head(list_head(rows));
        switch (kind_of(first)) {
            case MATCHES_ANY: has_any = true; break;
            case MATCHES_LIST: has_rest_pattern = true; break;
            case MATCHES_NIL:
            case MATCHES_CONS: has_cell = true; add_head(gc, &heads, first); break;
            case MATCHES_LITERAL:
                if (!heads_contain(heads, first)) literals++;
                add_head(gc, &heads, first);
                break;
            case MATCHES_VARIANT: add_head(gc, &named, first); break;
        }
    }
    bool has_yes = false, has_no = false;
    for (Value *h = heads; !is_nil(h); h = list_tail(h)) {
        if (kind_of(list_head(h)) != MATCHES_LITERAL) continue;
        Value *literal = list_index(list_head(h), 1);
        if (literal->type == TYPE_BOOLEAN) *(literal->data.as_boolean ? &has_yes : &has_no) = true;
    }
    named = list_reverse(gc, named);
    add_variant_heads(gc, &heads, named);
    if (has_cell && (strict || has_any || has_rest_pattern)) {
        add_head(gc, &heads, NIL);
        head = cons_pattern(gc, any, any);
        add_head(gc, &heads, head);
    } else if (has_rest_pattern) {
        // Only rest patterns: nothing tells lists apart. (Splitting them would
        // never end, since the tail of one is a rest pattern again.)
        head = gc_alloc_cons_value(gc, FALSE, NIL);
        add_head(gc, &heads, head);
    }
    // Constructors, lists or both booleans leave nothing over, taken by
    // themselves. A literal beside them means that other values come too.
    bool both = has_yes && has_no;
    bool closed = !is_nil(named) || has_cell || has_rest_pattern || both;
    bool open = literals > (both ? 2 : 0);
    *rest = (strict || has_any) && (open || !closed);
    // Shown for a missed value: the other boolean, if only one is there
    *other = any;
    if (!closed && literals == 1 && (has_yes || has_no)) *other = literal_pattern(gc, has_yes ? FALSE : TRUE);
    gc_root_restore(gc, roots);
    return heads;
}

// The list pattern `tail`, a tail of one that is there, with anything for its
// elements: what to show for a tail of which nothing is known.
static Value *shape_of(GC *gc, Value *tail, Value *any) {
    int length = 0;
    for (; kind_of(tail) == MATCHES_CONS; tail = list_index(tail, 2)) length++;
    size_t roots = gc_root_depth(gc);
    Value *result = is_nil(tail) ? NIL : gc_alloc_cons_value(gc, FALSE, NIL);
    GC_ROOT(gc, result);
    while (length-- > 0) result = cons_pattern(gc, any, result);
    gc_root_restore(gc, roots);
    return result;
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
// column, or NULL if there is none. `strict` has `true` for each column whose
// every value must be covered, and `false` for the others.
static Value *missed_case(GC *gc, Value *rows, Value *strict, Value *any) {
    stack_guard_check();
    if (is_nil(rows)) return repeat_before(gc, any, (size_t)list_length(strict), NIL);
    if (matches_everything(rows)) return NULL;  // also when no column is left
    Value *missed = NULL, *other = NULL;
    size_t roots = gc_root_depth(gc);
    GC_ROOT(gc, rows);
    GC_ROOT(gc, strict);
    GC_ROOT(gc, any);
    GC_ROOT(gc, missed);
    GC_ROOT(gc, other);
    bool is_strict = list_head(strict) == TRUE, rest;
    Value *heads = heads_of(gc, rows, is_strict, any, &rest, &other);
    GC_ROOT(gc, heads);
    heads = list_reverse(gc, heads);  // report the first one written
    Value *left = NIL, *parts = NIL;
    GC_ROOT(gc, left);
    GC_ROOT(gc, parts);
    for (; missed == NULL && !is_nil(heads); heads = list_tail(heads)) {
        Value *head = list_head(heads);
        PatternKind kind = kind_of(head);
        size_t count = part_count(head);
        // A constructor's fields are strict, and a list's parts as it is
        Value *part_strict = kind == MATCHES_VARIANT || is_strict ? TRUE : FALSE;
        left = rows_for(gc, rows, head, any);
        missed = missed_case(gc, left, repeat_before(gc, part_strict, count, list_tail(strict)), any);
        if (missed == NULL) continue;
        // Put the parts back together
        for (size_t i = 0; i < count; i++) {
            parts = gc_alloc_cons_value(gc, list_head(missed), parts);
            missed = list_tail(missed);
        }
        if (kind == MATCHES_CONS && !is_strict && kind_of(list_head(parts)) == MATCHES_ANY) {
            // A list used as a tuple: show its length
            parts = gc_alloc_cons_value(gc, shape_of(gc, list_index(head, 2), any), list_tail(parts));
        }
        parts = list_reverse(gc, parts);
        if (kind == MATCHES_CONS || kind == MATCHES_VARIANT) head = gc_alloc_cons_value(gc, list_head(head), parts);
        missed = gc_alloc_cons_value(gc, head, missed);
    }
    if (missed == NULL && rest) {
        left = rows_for(gc, rows, NULL, any);
        missed = missed_case(gc, left, list_tail(strict), any);
        if (missed != NULL) missed = gc_alloc_cons_value(gc, other, missed);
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
        case MATCHES_NIL: utstring_printf(out, "()"); break;
        case MATCHES_LIST: utstring_printf(out, "(*_)"); break;
        case MATCHES_LITERAL: {
            Value *literal = list_index(pattern, 1);
            const char *prefix = literal->type == TYPE_SYMBOL ? "'" : "";
            if (literal->type == TYPE_CONS) {  // a value pattern
                prefix = ",";
                literal = list_index(literal, 1);
            }
            utstring_printf(out, "%s%s", prefix, utstring_body(repr(gc, literal)));
            break;
        }
        case MATCHES_CONS:
            utstring_printf(out, "(");
            append_pattern(gc, out, list_index(pattern, 1));
            for (pattern = list_index(pattern, 2); kind_of(pattern) == MATCHES_CONS; pattern = list_index(pattern, 2)) {
                utstring_printf(out, " ");
                append_pattern(gc, out, list_index(pattern, 1));
            }
            utstring_printf(out, "%s", is_nil(pattern) ? ")" : " *_)");
            break;
        case MATCHES_VARIANT:
            utstring_printf(out, "(%s", utstring_body(repr(gc, constructor_variant(list_head(pattern))->name)));
            for (Value *p = list_tail(pattern); !is_nil(p); p = list_tail(p)) {
                utstring_printf(out, " ");
                append_pattern(gc, out, list_head(p));
            }
            utstring_printf(out, ")");
            break;
    }
}

// The first constructor in the normal pattern `pattern` that the name of doesn't
// mean in the `match`, or NULL. `*hint` then says what to do about it.
static Value *unusable_constructor(GC *gc, Value *pattern, ConstructorNameCheck check, void *ctx, const char **hint) {
    stack_guard_check();
    PatternKind kind = kind_of(pattern);
    if (kind == MATCHES_VARIANT && (*hint = check(gc, list_head(pattern), ctx)) != NULL) return list_head(pattern);
    for (Value *p = parts_of(pattern); !is_nil(p); p = list_tail(p)) {
        Value *found = unusable_constructor(gc, list_head(p), check, ctx, hint);
        if (found != NULL) return found;
    }
    return NULL;
}

void check_match_covers(GC *gc, Value *clauses, ConstructorNameCheck check, void *ctx) {
    Value *rows = NIL;
    size_t roots = gc_root_depth(gc);
    GC_ROOT(gc, clauses);
    GC_ROOT(gc, rows);
    for (; !is_nil(clauses); clauses = list_tail(clauses)) {
        Value *clause = list_head(clauses);
        if (clause->type != TYPE_CONS || is_nil(clause)) {
            gc_root_restore(gc, roots);
            return;
        }
        Value *row = gc_alloc_cons_value(gc, normalize(gc, list_head(clause)), NIL);
        rows = gc_alloc_cons_value(gc, row, rows);
    }
    rows = list_reverse(gc, rows);
    Value *strict = gc_alloc_cons_value(gc, FALSE, NIL);
    GC_ROOT(gc, strict);
    Value *any = symbol_from_char(gc, "_");
    GC_ROOT(gc, any);
    Value *missed = missed_case(gc, rows, strict, any);
    if (missed != NULL) {
        GC_ROOT(gc, missed);
        UT_string *text = gc_alloc_string(gc);
        GC_ROOT(gc, text);
        append_pattern(gc, text, list_head(missed));
        const char *hint = NULL;
        Value *unusable = unusable_constructor(gc, list_head(missed), check, ctx, &hint);
        if (unusable != NULL) {
            lyra_panic("this `match` can miss %s, but %s, or add a clause for `_`", utstring_body(text), hint);
        }
        lyra_panic("this `match` can miss %s: add a clause for it, or one for `_`", utstring_body(text));
    }
    gc_root_restore(gc, roots);
}
