#include "types/repr.h"
#include <math.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "types/value.h"
#include "types/ascii.h"
#include "types/decimal.h"
#include "types/list.h"
#include "types/symbol.h"
#include "types/champ.h"
#include "eval/names.h"
#include "types/record.h"
#include "panic/stack_guard.h"
#include "reader/parser.h"


static UT_string *repr_internal(Value *val, UT_string *out);

// Does the decimal m * 10^e read back as exactly `f` (its magnitude)? This is
// the conversion the reader uses, so what prints is what reads back.
static bool decimal_reads_as(unsigned long long m, int e, double f) {
    return decimal_to_double(m, e) == f;
}

// Find the fewest significant digits that read back as `f` (positive, finite,
// nonzero): `digits` gets them, without trailing zeros, and the return value
// is the decimal point's position, so f = 0.<digits> * 10^point. For each
// precision p, "%.*e" gives the nearest p-digit decimal. That can miss when f
// is a power of two, whose rounding interval is narrower below than above:
// the nearest decimal falls outside on the narrow side while the next one up
// is inside. Any p-digit decimal that reads back is the nearest one or its
// neighbour on the other side of f, so trying both neighbours makes the
// result truly shortest. 17 significant digits always suffice for a double.
static int shortest_digits(double f, char digits[24]) {
    unsigned long long m = 0;
    int e = 0, precision;
    for (precision = 1; precision <= 17; precision++) {
        char buf[64];
        snprintf(buf, sizeof buf, "%.*e", precision - 1, f);
        m = 0;
        const char *p = buf;
        for (; *p && *p != 'e' && *p != 'E'; p++) {
            if (*p >= '0' && *p <= '9') m = m * 10 + (unsigned long long)(*p - '0');
        }
        e = atoi(p + 1) - (precision - 1);  // f ~ m * 10^e
        if (precision == 17 || decimal_reads_as(m, e, f)) break;
        if (decimal_reads_as(m - 1, e, f)) { m -= 1; break; }
        if (decimal_reads_as(m + 1, e, f)) { m += 1; break; }
    }
    while (m % 10 == 0) { m /= 10; e++; }  // m > 0, since f != 0
    int n = snprintf(digits, 24, "%llu", m);
    return n + e;
}

// Print a float as the shortest decimal text that reads back to the identical
// float (#74). Lyra floats are IEEE 754 binary64 (C double, #325).
// The layout follows JavaScript's Number::toString (#325, Q1): positional
// digits for magnitudes from 1e-6 up to below 1e21, where a whole number keeps
// a ".0" so it reads back as a float, not an int; outside that range,
// exponent form, "1e21", "1.5e-7", "5e-324", with no "+" and no ".0", since
// the exponent alone makes the reader produce a float. Infinity prints as
// "inf" and "-inf" on every platform, the reader's literals. Lyra floats are
// never NaN (#218; make_float asserts it), but should one slip through it
// prints as "nan" rather than the platform's "-nan(ind)" or "-nan".
static void repr_float(double f, UT_string *out) {
    if (isnan(f)) {
        utstring_printf(out, "nan");
        return;
    }
    if (isinf(f)) {
        utstring_printf(out, f < 0 ? "-inf" : "inf");
        return;
    }
    if (signbit(f)) utstring_printf(out, "-");
    if (f == 0) {
        utstring_printf(out, "0.0");
        return;
    }
    char digits[24];
    int point = shortest_digits(fabs(f), digits);  // f = 0.<digits> * 10^point
    int ndigits = (int)strlen(digits);

    if (point > 21 || point <= -6) {
        // Exponent form: d[.ddd]e<exp>, for |f| >= 1e21 or |f| < 1e-6
        utstring_printf(out, "%c", digits[0]);
        if (ndigits > 1) utstring_printf(out, ".%s", digits + 1);
        utstring_printf(out, "e%d", point - 1);
    } else if (point <= 0) {
        utstring_printf(out, "0.");
        for (int i = 0; i < -point; i++) utstring_printf(out, "0");
        utstring_printf(out, "%s", digits);
    } else if (point >= ndigits) {
        utstring_printf(out, "%s", digits);
        for (int i = 0; i < point - ndigits; i++) utstring_printf(out, "0");
        utstring_printf(out, ".0");
    } else {
        utstring_printf(out, "%.*s.%s", point, digits, digits + point);
    }
}

UT_string *repr_string(UT_string *s, UT_string *out) {
    utstring_printf(out, "\"");
    char *body = utstring_body(s);
    for (long unsigned int i = 0; i < utstring_len(s); i++) {
        char c = body[i];
        switch (c) {
            case '\n':
                utstring_printf(out, "\\n");
                break;
            case '\t':
                utstring_printf(out, "\\t");
                break;
            case '\r':
                utstring_printf(out, "\\r");
                break;
            case '\\':
                utstring_printf(out, "\\\\");
                break;
            case '"':
                utstring_printf(out, "\\\"");
                break;
            case '\0':
                utstring_printf(out, "\\0");
                break;
            default:
                utstring_bincpy(out, &c, 1);
                break;
        }
    }

    utstring_printf(out, "\"");
    return out;
}

UT_string *repr_list(Value *list, UT_string *out) {
    utstring_printf(out, "(");
    
    for (Value *item = list_head(list); !is_nil(list); list = list_tail(list), item = list_head(list)) {
        repr_internal(item, out);
        if (!is_nil(list_tail(list))) {
            utstring_printf(out, " ");
        }
    }

    utstring_printf(out, ")");
    return out;
}

// Does this list hold a value that prints as a call: a dict, a set or a value
// of a user-defined type, directly or in a list inside it?
static bool list_holds_call(Value *list) {
    stack_guard_check();
    for (; !is_nil(list); list = list_tail(list)) {
        Value *item = list_head(list);
        if (item->type == TYPE_DICT || item->type == TYPE_SET || item->type == TYPE_RECORD) return true;
        if (item->type == TYPE_CONS && list_holds_call(item)) return true;
    }
    return false;
}

// Dicts, sets and values of user-defined types print as the calls that make
// them, `(dict ('a 1) ('b 2))`, `(set 'a 'b)` and `(Point 1 2)`, whose parts are
// evaluated. So the parts print as expressions: a symbol or a non-empty list
// gets a quote. A quoted list would hold the code of a call instead of its
// value, so a list with such a value inside prints as `(list ...)` (#409 Q8).
static void repr_as_expression(Value *val, UT_string *out) {
    if (val->type == TYPE_CONS && list_holds_call(val)) {
        stack_guard_check();
        utstring_printf(out, "(list");
        for (; !is_nil(val); val = list_tail(val)) {
            utstring_printf(out, " ");
            repr_as_expression(list_head(val), out);
        }
        utstring_printf(out, ")");
        return;
    }
    if (val->type == TYPE_SYMBOL || (val->type == TYPE_CONS && !is_nil(val))) {
        utstring_printf(out, "'");
    }
    repr_internal(val, out);
}

static void repr_champ_entry(void *ctx, Value *key, Value *value) {
    UT_string *out = ctx;
    utstring_printf(out, " ");
    if (value) {
        utstring_printf(out, "(");
        repr_as_expression(key, out);
        utstring_printf(out, " ");
        repr_as_expression(value, out);
        utstring_printf(out, ")");
    } else {
        repr_as_expression(key, out);
    }
}

// An uninterned symbol prints in the unreadable `<...>` family (#103 Q11):
// `<unique G__0 3>`, its print name and then the serial from its identity
// key (`name '\0' serial`, symbol.h). No text can recreate its identity, so
// it is a read error rather than a symbol; the serial keeps two symbols with
// the same name, `(list (unique 'x) (unique 'x))`, apart on screen. `missing`
// has the non-numeric suffix `builtin` and is the only symbol without a
// serial, so it prints as just `<unique missing>`.
static void repr_uninterned(UT_string *key, UT_string *out) {
    const char *name = utstring_body(key);
    size_t name_len = strlen(name);
    const char *suffix = name + name_len + 1;
    size_t suffix_len = utstring_len(key) - name_len - 1;
    // `(unique "")` has an empty name: no space for it, so `<unique 5>`
    utstring_printf(out, "<unique");
    if (name_len > 0) utstring_printf(out, " %s", name);
    if (suffix_len > 0 && ascii_is_digit((unsigned char)suffix[0])) {
        utstring_printf(out, " ");
        utstring_bincpy(out, suffix, suffix_len);
    }
    utstring_printf(out, ">");
}

// A name that the reader would read as something else (`true`, `nan`, `a b`,
// `1x`, ...) prints escaped, `@"a b"` (#93), so every interned symbol reads back.
static void repr_spelling(UT_string *name, UT_string *out) {
    if (reader_symbol_name_is_bare(utstring_body(name), utstring_len(name))) {
        utstring_bincpy(out, utstring_body(name), utstring_len(name));
    } else {
        utstring_printf(out, "@");
        repr_string(name, out);
    }
}

static void repr_symbol(Value *symbol, UT_string *out) {
    if (name_tag(symbol->data.as_symbol) != NAME_PLAIN) {
        name_repr(symbol->data.as_symbol, out);
        return;
    }
    if (!symbol_is_interned(symbol)) {
        repr_uninterned(symbol->data.as_symbol, out);
        return;
    }
    repr_spelling(symbol->data.as_symbol, out);
}

// A value of a user-defined type prints as the call that makes it,
// `(Point 1 'a)`, if its type derives Repr, and as `<Point>`, its type's name,
// if not. The reader rejects `<` only before a letter, so a name that doesn't
// start with one prints as `<type +x>`. A chain of values nested in the last
// field takes no C stack.
static void repr_record(Value *val, UT_string *out) {
    size_t open = 0;
    for (;;) {
        const Record *record = val->data.as_record;
        const Variant *variant = record->variant;
        if (!(variant->type->derives & DERIVE_REPR)) {
            const char *name = utstring_body(variant->type->name);
            utstring_printf(out, ascii_is_letter((unsigned char)name[0]) ? "<%s>" : "<type %s>", name);
            break;
        }
        utstring_printf(out, "(");
        open++;
        // A template's own constructor prints like any that isn't in scope
        UT_string name = name_spelling(variant->name->data.as_symbol);
        repr_spelling(&name, out);
        for (size_t i = 0; i + 1 < variant->field_count; i++) {
            utstring_printf(out, " ");
            repr_as_expression(record->fields[i], out);
        }
        if (variant->field_count == 0) break;
        utstring_printf(out, " ");
        val = record->fields[variant->field_count - 1];
        if (val->type != TYPE_RECORD) {
            repr_as_expression(val, out);
            break;
        }
    }
    for (; open > 0; open--) utstring_printf(out, ")");
}

static UT_string *repr_internal(Value *val, UT_string *out) {
    stack_guard_check();
    switch (val->type) {
        case TYPE_DICT:
        case TYPE_SET:
            utstring_printf(out, "(%s", val->type == TYPE_DICT ? "dict" : "set");
            champ_foreach(val->data.as_champ, repr_champ_entry, out);
            utstring_printf(out, ")");
            break;
        case TYPE_CONS:
            repr_list(val, out);
            break;
        case TYPE_INT:
            utstring_printf(out, "%" PRId64, val->data.as_int);
            break;
        case TYPE_FLOAT:
            repr_float(val->data.as_float, out);
            break;
        case TYPE_STRING:
            repr_string(val->data.as_string, out);
            break;
        case TYPE_SYMBOL:
            repr_symbol(val, out);
            break;
        case TYPE_RECORD:
            repr_record(val, out);
            break;
        case TYPE_BOOLEAN:
            utstring_printf(out, "%s", val->data.as_boolean ? "true" : "false");
            break;
        // Not data: a function or macro can't be read back. `<` and a letter
        // is a read error (reader/README.md, #103), so `<...>` never reads
        // back as something else. With no address, the text is stable.
        case TYPE_FUNCTION:
            utstring_printf(out, "<%s>", val->data.as_function->type == INTRINSIC_FUNCTION ? "intrinsic" : "function");
            break;
        case TYPE_MACRO:
            utstring_printf(out, "<%s>", val->data.as_macro->type == INTRINSIC_MACRO ? "intrinsic-macro" : "macro");
            break;
        case TYPE_VARIADIC_MARKER:
            utstring_printf(out, "*%s", utstring_body(val->data.as_symbol));
            break;
        case TYPE_EVAL_ENV:  // opaque, like a function
            utstring_printf(out, "<eval-env>");
            break;
        default:
            break;
    }

    return out;
}

UT_string *repr(GC *gc, Value *val) {
    // The only allocation: printing itself only grows the string's buffer
    size_t roots = gc_root_depth(gc);
    GC_ROOT(gc, val);
    UT_string *result = gc_alloc_string(gc);
    gc_root_restore(gc, roots);
    return repr_internal(val, result);
}

UT_string *repr_short(GC *gc, Value *val) {
    UT_string *text = repr(gc, val);
    if (utstring_len(text) > REPR_SHORT_MAX) {
        char *body = utstring_body(text);
        size_t end = REPR_SHORT_MAX - 3;
        while (end > 0 && ((unsigned char)body[end] & 0xC0) == 0x80) end--;  // not inside a UTF-8 sequence
        memcpy(body + end, "...", 4);
        text->i = end + 3;
    }
    return text;
}

void repr_append(Value *val, UT_string *out) {
    repr_internal(val, out);
}
