#include "types/repr.h"
#include <ctype.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "types/value.h"
#include "types/list.h"
#include "types/symbol.h"
#include "types/champ.h"
#include "panic/stack_guard.h"
#include "reader/parser.h"


static UT_string *repr_internal(Value *val, UT_string *out);

// Print a float as the shortest decimal text that reads back to the identical
// float (#74). Lyra floats are IEEE 754 binary64 (C double, #325), so 17
// significant digits always suffice.
// The reader accepts exponents and 0x/0o/0b ints (#175), but repr always
// prints plain decimal: the digits are laid out positionally (never an
// exponent), and a whole number keeps a ".0" so it reads back as a float, not
// an int. The digits come from "%.*e" and are
// collected by hand, so the C locale's decimal point never matters. Infinity
// prints as "inf" and "-inf" on every platform, the reader's literals. Lyra
// floats are never NaN (#218; make_float asserts it), but should one slip
// through it prints as "nan" rather than the platform's "-nan(ind)" or "-nan".
static void repr_float(double f, UT_string *out) {
    if (isnan(f)) {
        utstring_printf(out, "nan");
        return;
    }
    if (isinf(f)) {
        utstring_printf(out, f < 0 ? "-inf" : "inf");
        return;
    }
    char buf[64];
    for (int precision = 1; precision <= 17; precision++) {
        snprintf(buf, sizeof buf, "%.*e", precision - 1, f);
        if (precision == 17 || strtod(buf, NULL) == f) break;
    }
    char digits[24];
    size_t ndigits = 0;
    const char *p = buf;
    if (*p == '-') p++;
    for (; *p && *p != 'e' && *p != 'E'; p++) {
        if (*p >= '0' && *p <= '9' && ndigits < sizeof digits - 1) digits[ndigits++] = *p;
    }
    digits[ndigits] = '\0';
    int exp10 = (*p == 'e' || *p == 'E') ? atoi(p + 1) : 0;
    int point = exp10 + 1;  // digits before the decimal point

    if (signbit(f)) utstring_printf(out, "-");
    if (f == 0) {
        utstring_printf(out, "0.0");
    } else if (point <= 0) {
        utstring_printf(out, "0.");
        for (int i = 0; i < -point; i++) utstring_printf(out, "0");
        utstring_printf(out, "%s", digits);
    } else if ((size_t)point >= ndigits) {
        utstring_printf(out, "%s", digits);
        for (int i = 0; i < point - (int)ndigits; i++) utstring_printf(out, "0");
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

// Dicts and sets print in constructor form, `(dict ('a 1) ('b 2))` and
// `(set 'a 'b)`, whose parts are evaluated. So symbols and non-empty lists
// inside them get a quote, and the printed form reads back as an equal value
// (as long as no dict or set sits inside one of those quoted lists).
static void repr_as_expression(Value *val, UT_string *out) {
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
    if (suffix_len > 0 && isdigit((unsigned char)suffix[0])) {
        utstring_printf(out, " ");
        utstring_bincpy(out, suffix, suffix_len);
    }
    utstring_printf(out, ">");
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
            utstring_printf(out, "%d", val->data.as_int);
            break;
        case TYPE_FLOAT:
            repr_float(val->data.as_float, out);
            break;
        case TYPE_STRING:
            repr_string(val->data.as_string, out);
            break;
        case TYPE_SYMBOL:
            if (symbol_is_interned(val)) {
                // A name the reader would read as something else (`true`,
                // `nan`, `a b`, `1x`, ...) prints escaped, `@"a b"` (#93),
                // so every interned symbol reads back.
                UT_string *name = val->data.as_symbol;
                if (reader_symbol_name_is_bare(utstring_body(name), utstring_len(name))) {
                    utstring_bincpy(out, utstring_body(name), utstring_len(name));
                } else {
                    utstring_printf(out, "@");
                    repr_string(name, out);
                }
            } else {
                repr_uninterned(val->data.as_symbol, out);
            }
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
void repr_append(Value *val, UT_string *out) {
    repr_internal(val, out);
}
