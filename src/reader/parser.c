#include "reader/parser.h"
#include "types/list.h"
#include "types/float.h"
#include "types/int.h"
#include "types/string.h"
#include "types/symbol.h"
#include "types/boolean.h"
#include "types/ascii.h"
#include "types/decimal.h"
#include "panic/stack_guard.h"
#include "types/srcpos.h"
#include "panic/diagnostic.h"
#include "gc/gc.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <errno.h>
#include <math.h>
#include <stdbool.h>
#include <stdarg.h>

// The input is a byte buffer of known length, not a C string: the end of
// input is `pos == length`, and a NUL byte is just a byte. Inside a string
// literal it's an ordinary character; anywhere else it's a syntax error
// (reported by next_token), never a silent end of input.

// Set when the current parse failed only because the input ended early (an
// open list, a quote with nothing after it); reset by
// each parse_next. It becomes PARSE_INCOMPLETE.
static bool hit_end_of_input = false;

// Set when the current parse failed because the stack guard tripped; reset
// by each parse_next. It becomes PARSE_TOO_DEEP.
static bool hit_stack_limit = false;

// How many parse_expr levels are active now (reset by each parse_next);
// the depth at which the stack guard trips is reported through ParseSource.
static size_t nesting_depth = 0;

// Record what is wrong with the text at `line`/`column` in the caller's
// diagnostic, if it wants one (parse_next's `diagnostic`). A parse stops at
// its first error, so this runs at most once per form. `size` is how many bytes
// from there on are wrong, all on that line.
LYRA_PRINTF_FORMAT(7, 8)
static void report(Lexer *lex, DiagnosticCategory category, const char *kind, size_t line, size_t column,
                   size_t size, const char *fmt, ...) {
    Diagnostic *d = lex->diagnostic;
    if (d == NULL) return;
    diagnostic_reset(d, category);
    d->kind = kind;
    d->source = lex->source_id;
    d->line = line;
    d->column = column;
    d->end_line = line;
    d->end_column = column + size;
    va_list args;
    va_start(args, fmt);
    diagnostic_vset_message(d, fmt, args);
    va_end(args);
    diagnostic_set_excerpt(d, lex->input, lex->length, lex->first_line, size);
}

#define syntax_error(lex, kind, line, column, size, ...) \
    report((lex), DIAGNOSTIC_SYNTAX_ERROR, (kind), (line), (column), (size), __VA_ARGS__)

// Say what to do about the error just reported.
#define error_hint(lex, ...) \
    do { if ((lex)->diagnostic != NULL) diagnostic_set_hint((lex)->diagnostic, __VA_ARGS__); } while (0)

// Helper to create tokens (takes ownership of value)
static Token make_token(TokenType type, UT_string *value, size_t line, size_t column) {
    Token tok;
    tok.type = type;
    tok.value = value;  // transfer ownership, no copy
    tok.line = line;
    tok.column = column;
    return tok;
}

static void free_token(Token* tok) {
    if (tok->value != NULL) {
        utstring_free(tok->value);
        tok->value = NULL;
    }
}

// Append `len` bytes to a token buffer. utstring_bincpy/utstring_printf grow
// the buffer by exactly the bytes needed, so building a token one byte at a
// time reallocs once per byte. That is quadratic wherever realloc copies (the
// MSVC Debug heap does; glibc mostly grows in place), and a multi-megabyte
// string literal took tens of seconds on Windows. Doubling keeps it linear.
static void buffer_append(UT_string *buf, const char *bytes, size_t len) {
    if (buf->n - buf->i < len + 1) {
        utstring_reserve(buf, buf->n + len + 1);
    }
    utstring_bincpy(buf, bytes, len);
}

// What peek returns past the end of the input. Distinct from every byte, so
// a NUL (0) is never mistaken for the end.
#define LEX_EOF (-1)

// The byte `offset` past the current one as an unsigned char value, or
// LEX_EOF past the end (which is in no character class, types/ascii.h).
static int peek_at(Lexer *lex, size_t offset) {
    if (offset >= lex->length - lex->pos) return LEX_EOF;
    return (unsigned char)lex->input[lex->pos + offset];
}

static int peek(Lexer *lex) {
    return peek_at(lex, 0);
}

// Advance one byte. Only called when peek(lex) != LEX_EOF.
static char advance(Lexer* lex) {
    char c = lex->input[lex->pos++];
    // A line break is LF, a lone CR, or CRLF counted once (the same rule as
    // lex_string, #149/#179): a CR followed by LF is not a break by itself,
    // the LF is.
    if (c == '\n' || (c == '\r' && peek(lex) != '\n')) {
        lex->line++;
        lex->column = 1;
    } else {
        lex->column++;
    }
    return c;
}

// Advance one byte and append it to `buf`. Only called when peek(lex) != LEX_EOF.
static void advance_into(Lexer *lex, UT_string *buf) {
    char c = advance(lex);
    buffer_append(buf, &c, 1);
}

// The most of a token a diagnostic quotes, in bytes.
#define EXCERPT_MAX 40

// Whether `c` (a peek result) ends a number or symbol token: the end of
// input, a NUL (which next_token then reports), whitespace, a paren, `"`,
// `#` (which starts a comment, #103) and `;` (an error, #103 Q12). So a
// symbol never contains `#` or `;`: `a#b` is the symbol `a` and a comment.
static bool is_delimiter(int c) {
    return c == LEX_EOF || c == '\0' || ascii_is_space(c) || c == '(' || c == ')' ||
           c == '"' || c == '#' || c == ';';
}

// Whether `c` (a peek result) ends a name: a delimiter, or the dot before a
// field (#479). A number's dot is its own (lex_number).
static bool ends_name(int c) {
    return c == '.' || is_delimiter(c);
}

// The words that read as something other than a symbol (#93): the literals
// true, false, nil, inf and -inf (parse_atom), and nan, which is a read error
// (next_token) because Lyra has no NaN (#255).
static const char *const RESERVED_WORDS[] = {"true", "false", "nil", "inf", "-inf", "nan"};

bool reader_is_reserved_word(const char *name, size_t len) {
    for (size_t i = 0; i < sizeof RESERVED_WORDS / sizeof RESERVED_WORDS[0]; i++) {
        if (strlen(RESERVED_WORDS[i]) == len && memcmp(RESERVED_WORDS[i], name, len) == 0) return true;
    }
    return false;
}

static bool token_is(const Token *tok, const char *word) {
    return tok->value != NULL && strcmp(utstring_body(tok->value), word) == 0;
}

// Mirrors next_token: the bare text `name` lexes as one symbol token with
// exactly these bytes, and parse_atom keeps it a symbol.
bool reader_symbol_name_is_bare(const char *name, size_t len) {
    if (len == 0 || reader_is_reserved_word(name, len)) return false;
    if (len == 1 && name[0] == '.') return true;
    for (size_t i = 0; i < len; i++) {
        if (ends_name((unsigned char)name[i])) return false;
    }
    unsigned char c = (unsigned char)name[0];
    int next = len > 1 ? (unsigned char)name[1] : LEX_EOF;
    if (ascii_is_digit(c) || (c == '-' && ascii_is_digit(next))) return false;       // a number
    if (c == '\'' || c == '`' || c == ',') return false;                            // a quote prefix
    if (c == '<' && ascii_is_letter(next)) return false;                             // a printed value
    if (c == '*' && next != LEX_EOF) return false;                                   // a spread (#295)
    return true;  // `@"` can't start it: `"` is a delimiter
}

// Whether `v` is a list whose head is the interned symbol of these `len` bytes.
static bool is_headed_by(Value *v, const char *name, size_t len) {
    if (v->type != TYPE_CONS || is_nil(v)) return false;
    Value *head = list_head(v);
    if (head->type != TYPE_SYMBOL) return false;
    // An uninterned key is longer than its name (symbol.h), so a key of
    // exactly these bytes is the interned symbol.
    UT_string *key = head->data.as_symbol;
    return utstring_len(key) == len && memcmp(utstring_body(key), name, len) == 0;
}

bool reader_is_spread(Value *v) {
    return is_headed_by(v, READER_SPREAD_HEAD, sizeof READER_SPREAD_HEAD - 1);
}

bool reader_is_field_read(Value *v) {
    if (!is_headed_by(v, READER_FIELD_HEAD, sizeof READER_FIELD_HEAD - 1)) return false;
    Value *last = v;
    while (!is_nil(list_tail(last))) last = list_tail(last);
    return last != v && list_head(last)->type == TYPE_SYMBOL;
}

// Whether the token starting at the lexer's position begins with a prefix
// `prefix` (`len` bytes) followed by more of the same token: the shape of a
// prefix that only counts at the start of a token, such as the spread's `*`
// (#295). Not `'` and friends, which start a token whatever follows them.
static bool at_token_prefix(Lexer *lex, const char *prefix, size_t len) {
    for (size_t i = 0; i < len; i++) {
        if (peek_at(lex, i) != (unsigned char)prefix[i]) return false;
    }
    return !is_delimiter(peek_at(lex, len));
}

// Skip whitespace and comments. A NUL ends a comment early, so that
// next_token reports it (it's outside a string literal).
static void skip_whitespace(Lexer* lex) {
    while (true) {
        int c = peek(lex);
        if (ascii_is_space(c)) {
            advance(lex);
        } else if (c == '#') {
            // Line comment (#103): skip until a line break (LF or CR, #179).
            // A `##` doc comment is lexed the same way for now (#252).
            while (peek(lex) != LEX_EOF && peek(lex) != '\n' && peek(lex) != '\r' && peek(lex) != '\0') {
                advance(lex);
            }
        } else {
            break;
        }
    }
}

// Report a raw line break inside the string literal that starts at
// `start_line`/`start_col`.
static Token string_line_break_error(Lexer* lex, UT_string *buffer, size_t start_line, size_t start_col) {
    syntax_error(lex, "line-break-in-string", start_line, start_col, lex->column - start_col,
                 "line break inside a string literal");
    error_hint(lex, "write `\\n` for a newline in a string");
    utstring_free(buffer);
    return make_token(TOKEN_ERROR, NULL, start_line, start_col);
}

// Lex a string literal
static Token lex_string(Lexer* lex) {
    size_t start_line = lex->line;
    size_t start_col = lex->column;

    advance(lex); // Skip opening "

    UT_string *buffer;
    utstring_new(buffer);

    // A raw NUL inside the literal is an ordinary byte of the string.
    while (peek(lex) != '"' && peek(lex) != LEX_EOF) {
        // A raw line break (LF, or CR alone or in CRLF) is a syntax error, so
        // a string's value never depends on a file's line endings.
        if (peek(lex) == '\n' || peek(lex) == '\r') {
            return string_line_break_error(lex, buffer, start_line, start_col);
        }
        char c = advance(lex);
        if (c == '\\' && (peek(lex) == '\n' || peek(lex) == '\r')) {
            // A backslash before a raw line break is the same error
            return string_line_break_error(lex, buffer, start_line, start_col);
        }
        if (c == '\\' && peek(lex) != LEX_EOF) {
            // Handle escape sequences
            size_t escape_col = lex->column - 1;  // the backslash
            char next = advance(lex);
            switch (next) {
                case 'n': buffer_append(buffer, "\n", 1); break;
                case 't': buffer_append(buffer, "\t", 1); break;
                case 'r': buffer_append(buffer, "\r", 1); break;
                case '\\': buffer_append(buffer, "\\", 1); break;
                case '"': buffer_append(buffer, "\"", 1); break;
                case '0': buffer_append(buffer, "", 1); break;  // one NUL byte (the "" literal's terminator)
                default:
                    // Unknown escapes are errors, so a meaning can be added
                    // later without breaking existing programs.
                    if (ascii_is_printable((unsigned char)next)) {
                        syntax_error(lex, "unknown-escape", start_line, escape_col, 2,
                                     "unknown escape sequence `\\%c` in a string literal", next);
                    } else {
                        syntax_error(lex, "unknown-escape", start_line, escape_col, 2,
                                     "unknown escape sequence in a string literal: `\\` followed by byte 0x%02X",
                                     (unsigned char)next);
                    }
                    error_hint(lex, "the escapes are `\\n`, `\\t`, `\\r`, `\\\\`, `\\\"` and `\\0`");
                    utstring_free(buffer);
                    return make_token(TOKEN_ERROR, NULL, start_line, start_col);
            }
        } else {
            buffer_append(buffer, &c, 1);  // not "%c", which would drop a NUL
        }
    }

    if (peek(lex) != '"') {
        // Ran off the end of the input: an unterminated literal is a syntax
        // error. Not PARSE_INCOMPLETE: a literal can't span lines, so more
        // REPL lines could never close it.
        syntax_error(lex, "unterminated-string", start_line, start_col, lex->column - start_col,
                     "unterminated string literal");
        utstring_free(buffer);
        return make_token(TOKEN_ERROR, NULL, start_line, start_col);
    }
    advance(lex); // Skip closing "

    return make_token(TOKEN_STRING, buffer, start_line, start_col);
}

static bool is_digit_at(Lexer *lex, size_t offset) {
    return ascii_is_digit(peek_at(lex, offset));
}

// The radix for a 0x / 0o / 0b prefix character, or 0 if c is none of them.
// Prefixes are lower-case only: one spelling (see reader/README.md).
static int radix_of_prefix(int c) {
    return c == 'x' ? 16 : c == 'o' ? 8 : c == 'b' ? 2 : 0;
}

static bool is_radix_digit(int c, int radix) {
    if (radix == 16) return ascii_is_hex_digit(c);
    return c >= '0' && c < '0' + radix;
}

// A run of digits in `radix`, with '_' allowed only between two digits (the
// strict rule of Rust, Python and Java): no leading, trailing or doubled '_'.
// Advances *tp past the run; false if there is no digit at *tp.
static bool scan_digits(const char **tp, int radix) {
    const char *t = *tp;
    if (!is_radix_digit((unsigned char)*t, radix)) return false;
    for (;;) {
        if (is_radix_digit((unsigned char)*t, radix)) t++;
        else if (*t == '_' && is_radix_digit((unsigned char)t[1], radix)) t++;
        else break;
    }
    *tp = t;
    return true;
}

static const char *const NUMBER_SHAPE_HINT =
    "a number is digits with optional `.` and exponent, or a `0x`/`0o`/`0b` prefix "
    "(lower-case) and digits; `_` may only separate two digits";

// Check that `t` (NUL-terminated, all the token's bytes) is a number literal.
// Returns NULL if so, else the reason it is not. Grammar:
//   ['-'] ( '0x' hex+ | '0o' oct+ | '0b' bin+ |
//           dec+ ['.' dec*] [('e'|'E') ['+'|'-'] dec+] )
// where each digit run `d+` may contain single '_' between digits.
static const char *number_shape_error(const char *t, char *buf, size_t buf_size) {
    if (*t == '-') t++;
    int radix = (t[0] == '0') ? radix_of_prefix((unsigned char)t[1]) : 0;
    if (radix) {
        t += 2;
        if (!scan_digits(&t, radix) || *t) return NUMBER_SHAPE_HINT;
        return NULL;
    }
    const char *int_start = t;
    if (!scan_digits(&t, 10)) return NUMBER_SHAPE_HINT;
    const char *int_end = t;
    bool is_float = false;
    if (*t == '.') {
        is_float = true;
        t++;
        if (is_radix_digit((unsigned char)*t, 10)) scan_digits(&t, 10);
    }
    if (*t == 'e' || *t == 'E') {
        is_float = true;
        t++;
        if (*t == '+' || *t == '-') t++;
        if (!scan_digits(&t, 10)) return NUMBER_SHAPE_HINT;
    }
    if (*t) return NUMBER_SHAPE_HINT;
    if (!is_float && int_end - int_start > 1 && *int_start == '0') {
        // The digits without leading zeros or separators, to suggest a fix
        // that fits this literal ('08' is not octal at all).
        char rest[64];
        size_t n = 0;
        bool octal = true;
        for (const char *r = int_start; r < int_end; r++) {
            if (*r == '_' || (n == 0 && *r == '0')) continue;
            if (*r > '7') octal = false;
            if (n + 1 < sizeof rest) rest[n++] = *r;
        }
        rest[n] = '\0';
        if (n == 0) {
            snprintf(buf, buf_size, "leading zeros are not allowed in decimal integers (write `0`)");
        } else if (octal) {
            snprintf(buf, buf_size, "leading zeros are not allowed in decimal integers "
                     "(a leading 0 could be mistaken for octal; write `0o%s` for octal, or `%s` for decimal)", rest, rest);
        } else {
            snprintf(buf, buf_size, "leading zeros are not allowed in decimal integers (write `%s`)", rest);
        }
        return buf;
    }
    return NULL;
}

// How many digits of a number a diagnostic shows. The sign, a 0x/0o/0b prefix
// and `_` separators don't count, so a literal of up to 40 digits is echoed
// whole however it is written (#289).
#define NUMBER_ECHO_DIGITS 40
// Enough for sign, prefix, 40 digits each followed by a `_`, and "...".
#define NUMBER_ECHO_SIZE 128

// `text` cut after its first NUMBER_ECHO_DIGITS digits, with "..." if anything
// was cut. Never echo a whole token: it can be megabytes.
static void number_excerpt(const char *text, char out[NUMBER_ECHO_SIZE]) {
    size_t head = 0;
    if (text[head] == '-') head++;
    if (text[head] == '0' && radix_of_prefix((unsigned char)text[head + 1])) head += 2;
    size_t end = head, digits = 0;
    while (text[end] && digits < NUMBER_ECHO_DIGITS) {
        if (text[end] != '_') digits++;
        end++;
    }
    bool cut = text[end] != '\0';
    snprintf(out, NUMBER_ECHO_SIZE, "%.*s%s", (int)end, text, cut ? "..." : "");
}

// For a malformed token, which may hold anything: its first NUMBER_ECHO_DIGITS
// bytes (not digits), then "..." if cut, never splitting a UTF-8 sequence.
static void token_excerpt(const char *text, char out[NUMBER_ECHO_SIZE]) {
    size_t len = strlen(text), end = len;
    if (len > NUMBER_ECHO_DIGITS) {
        end = NUMBER_ECHO_DIGITS;
        while (end > 1 && ((unsigned char)text[end] & 0xC0) == 0x80) end--;
    }
    snprintf(out, NUMBER_ECHO_SIZE, "%.*s%s", (int)end, text, end < len ? "..." : "");
}

// Lex a number. The token runs to the next delimiter (the same ones that end
// a symbol, is_delimiter; #200) and must then be a well-formed number: `0x`,
// `0b2`, `1e`, `1e5x` and `12abc` are errors, never a number followed by a
// symbol, nor a symbol (#175, #85).
static Token lex_number(Lexer* lex) {
    size_t start_line = lex->line;
    size_t start_col = lex->column;

    UT_string *buffer;
    utstring_new(buffer);

    while (!is_delimiter(peek(lex))) {
        advance_into(lex, buffer);
    }

    char hint[256];
    const char *why = number_shape_error(utstring_body(buffer), hint, sizeof hint);
    if (why) {
        char excerpt[NUMBER_ECHO_SIZE];
        token_excerpt(utstring_body(buffer), excerpt);
        syntax_error(lex, "malformed-number", start_line, start_col, utstring_len(buffer),
                     "malformed number literal `%s`", excerpt);
        error_hint(lex, "%s", why);
        utstring_free(buffer);
        return make_token(TOKEN_ERROR, NULL, start_line, start_col);
    }

    return make_token(TOKEN_NUMBER, buffer, start_line, start_col);
}

// Lex the bytes up to the next one that `ends`, as a symbol token.
static Token lex_until(Lexer *lex, bool (*ends)(int c)) {
    size_t start_line = lex->line;
    size_t start_col = lex->column;

    UT_string *buffer;
    utstring_new(buffer);
    while (!ends(peek(lex))) {
        advance_into(lex, buffer);
    }

    return make_token(TOKEN_SYMBOL, buffer, start_line, start_col);
}

// Lex a symbol/identifier. Symbols can contain letters, digits, and special
// chars like +, -, *, /, etc. A NUL ends the symbol, so that next_token reports
// it: symbol names never contain NUL (see symbol.h), `#` or `;` (is_delimiter).
static Token lex_symbol(Lexer* lex) {
    return lex_until(lex, ends_name);
}

// The whole of a token that is an error anyway, dots included.
static Token lex_to_delimiter(Lexer *lex) {
    return lex_until(lex, is_delimiter);
}

// How many of the `len` bytes at `text` a diagnostic quotes: all, or so many that
// "..." still fits in EXCERPT_MAX, without cutting a UTF-8 sequence in half.
static int excerpt_length(const char *text, size_t len) {
    if (len <= EXCERPT_MAX) return (int)len;
    int shown = EXCERPT_MAX - 3;
    while (shown > 1 && ((unsigned char)text[shown] & 0xC0) == 0x80) shown--;
    return shown;
}

// Report a number without a digit before its dot, `.5` or `-.5` (#479).
static Token bare_fraction_error(Lexer *lex) {
    Token tok = lex_to_delimiter(lex);
    const char *text = utstring_body(tok.value);
    char excerpt[NUMBER_ECHO_SIZE];
    token_excerpt(text, excerpt);
    syntax_error(lex, "malformed-number", tok.line, tok.column, utstring_len(tok.value),
                 "malformed number literal `%s`", excerpt);
    // What was meant, unless the rest is wrong too
    const char *fraction = strchr(text, '.');
    UT_string meant;
    utstring_init(&meant);
    utstring_printf(&meant, "%s0%s", text[0] == '-' ? "-" : "", fraction);
    char reason[256];
    if (number_shape_error(utstring_body(&meant), reason, sizeof reason) == NULL) {
        token_excerpt(utstring_body(&meant), excerpt);
        error_hint(lex, "a number has a digit before its dot: write `%s`", excerpt);
    } else {
        error_hint(lex, "%s", NUMBER_SHAPE_HINT);
    }
    utstring_done(&meant);
    free_token(&tok);
    return make_token(TOKEN_ERROR, NULL, tok.line, tok.column);
}

#define FIELD_HINT "a dot joins a value and the name of its field, as in `point.x`"

// Lex `.name`, a dot directly followed by the name of a field (#479). The name
// is the token's text, one column after the token's position. The lexer is at
// the dot.
static Token lex_field(Lexer *lex) {
    size_t line = lex->line;
    size_t col = lex->column;
    advance(lex);
    int c = peek(lex);
    if (is_delimiter(c)) {
        syntax_error(lex, "misplaced-dot", line, col, 1, "`.` expects the name of a field right after it");
        error_hint(lex, FIELD_HINT);
        return make_token(TOKEN_ERROR, NULL, line, col);
    }
    if (c == '.') {
        while (peek(lex) == '.') advance(lex);
        syntax_error(lex, "misplaced-dot", line, col, lex->column - col, "two dots in a row aren't allowed");
        error_hint(lex, FIELD_HINT);
        return make_token(TOKEN_ERROR, NULL, line, col);
    }
    Token tok = lex_symbol(lex);
    const char *name = utstring_body(tok.value);
    size_t len = utstring_len(tok.value);
    if (name[0] == '@' && len == 1 && peek(lex) == '"') {
        syntax_error(lex, "field-name", line, col + 1, 2, "a field name after a dot can't be written as `@\"...\"`");
        error_hint(lex, "`a.b` is short for `(. a b)`, so write `(. a @\"...\")`");
    } else if (ascii_is_digit(c)) {
        syntax_error(lex, "field-name", line, col + 1, len, "a field name can't start with a digit");
    } else if (reader_is_reserved_word(name, len)) {
        syntax_error(lex, "field-name", line, col + 1, len, "`%s` is reserved, so it can't be a field name", name);
    } else if (!reader_symbol_name_is_bare(name, len)) {
        int shown = excerpt_length(name, len);
        syntax_error(lex, "field-name", line, col + 1, len, "`%.*s%s` can't be a field name after a dot", shown, name,
                     shown < (int)len ? "..." : "");
        error_hint(lex, "`a.b` is short for `(. a b)`, where the name can be written in any way");
    } else {
        tok.type = TOKEN_FIELD;
        tok.column = col;
        return tok;
    }
    free_token(&tok);
    return make_token(TOKEN_ERROR, NULL, line, col);
}

// Get next token
static Token next_token(Lexer* lex) {
    skip_whitespace(lex);

    size_t line = lex->line;
    size_t col = lex->column;
    int c = peek(lex);

    if (c == LEX_EOF) {
        return make_token(TOKEN_EOF, NULL, line, col);
    }

    if (c == '\0') {
        // Outside a string literal a raw NUL is never valid source. Say so
        // rather than treating it as the end of the input.
        syntax_error(lex, "nul-byte", line, col, 1, "NUL byte outside a string literal");
        return make_token(TOKEN_ERROR, NULL, line, col);
    }

    // Punctuation tokens carry no text (value NULL): their type says it all,
    // and skipping the allocation matters, since every parse (the prelude's,
    // on every interpreter start) makes one token per paren.
    if (c == '(') {
        advance(lex);
        return make_token(TOKEN_LPAREN, NULL, line, col);
    }

    if (c == ')') {
        advance(lex);
        return make_token(TOKEN_RPAREN, NULL, line, col);
    }

    if (c == '"') {
        return lex_string(lex);
    }

    if (c == ';') {
        // Not a comment (#103 Q12): Lyra comments start with `#`. An error
        // rather than a symbol character, so a `;` comment from another Lisp
        // is caught instead of being read as code.
        syntax_error(lex, "semicolon-comment", line, col, 1, "`;` is not a comment");
        error_hint(lex, "Lyra comments start with `#`");
        return make_token(TOKEN_ERROR, NULL, line, col);
    }

    if (c == '<' && ascii_is_letter(peek_at(lex, 1))) {
        // `<` and a letter starts no token (#103 Q10). It is how repr prints
        // a value that has no source form, `<function>` or `<unique G__0 3>`,
        // so pasting one back in is an error, never a symbol. `<`, `<=`,
        // `<<` and `<-` are unaffected.
        Token tok = lex_to_delimiter(lex);
        const char *text = utstring_body(tok.value);
        int shown = excerpt_length(text, utstring_len(tok.value));
        syntax_error(lex, "printed-value", line, col, utstring_len(tok.value),
                     "`%.*s%s` is a printed value that can't be read back", shown, text, shown < (int)utstring_len(tok.value) ? "..." : "");
        error_hint(lex, "functions, macros, unique symbols and other values with no source form print as "
                   "`<...>`, so no symbol may start with `<` and a letter");
        free_token(&tok);
        return make_token(TOKEN_ERROR, NULL, line, col);
    }

    // Number: starts with digit or negative sign followed by digit
    if (ascii_is_digit(c) || (c == '-' && is_digit_at(lex, 1))) {
        return lex_number(lex);
    }

    if (is_digit_at(lex, c == '-' || c == '+' ? 2 : 1) && peek_at(lex, c == '-' || c == '+' ? 1 : 0) == '.') {
        return bare_fraction_error(lex);
    }

    if (c == '.') {
        // A dot and more of the token is a field, `.x`. Alone, it is the symbol
        // `.`, the name of the form that reads one: `(. point x)`
        if (!is_delimiter(peek_at(lex, 1))) return lex_field(lex);
        UT_string *dot;
        utstring_new(dot);
        advance_into(lex, dot);
        return make_token(TOKEN_SYMBOL, dot, line, col);
    }

    if (c == '\'') {
        advance(lex);
        return make_token(TOKEN_QUOTE, NULL, line, col);
    }

    if (c == '`') {
        advance(lex);
        return make_token(TOKEN_QUASIQUOTE_BACKTICK, NULL, line, col);
    }

    if (c == ',') {
        advance(lex);
        if (peek(lex) == '@') {
            advance(lex);
            return make_token(TOKEN_UNQUOTE_SPLICING_COMMA_AT, NULL, line, col);
        }
        return make_token(TOKEN_UNQUOTE_COMMA, NULL, line, col);
    }

    if (c == '@' && peek_at(lex, 1) == '"') {
        // An escaped symbol (#93, Zig's form): `@"..."` is the symbol whose
        // name is the string, with the string literal's escapes, so any name
        // can be written, `@"true"` and `@"a b"` included. Only `@"` starts
        // one: `@x` is still an ordinary symbol and `,@` still splices.
        advance(lex);
        Token tok = lex_string(lex);
        if (tok.type != TOKEN_STRING) return tok;  // lex_string reported it
        if (memchr(utstring_body(tok.value), '\0', utstring_len(tok.value))) {
            // Interned names never hold a NUL (types/symbol.h)
            syntax_error(lex, "nul-in-symbol", line, col, lex->column - col,
                         "a symbol name can't contain a NUL byte");
            free_token(&tok);
            return make_token(TOKEN_ERROR, NULL, line, col);
        }
        tok.type = TOKEN_ESCAPED_SYMBOL;
        tok.line = line;
        tok.column = col;
        return tok;
    }

    if (peek(lex) == '*' && (peek_at(lex, 1) == '(' || peek_at(lex, 1) == '"')) {
        // `*(` is reserved (#295 Q6): `(g *(rest xs))` would otherwise read as
        // `(g * (rest xs))` and silently pass the multiplication symbol. It
        // is an error, so that spreading an expression's value can be added
        // later. `(* (+ 1 2) 4)`, with a space, is unaffected.
        // `*"` likewise (Q8): `*"s"` would read as the symbol `*` then a string
        syntax_error(lex, "reserved-star", line, col, 2, "`*%c` is reserved", (char)peek_at(lex, 1));
        error_hint(lex, "for multiplication write `(* ...)` with a space after the `*`; "
                   "to spread a value, bind it to a name first and write `*name`");
        return make_token(TOKEN_ERROR, NULL, line, col);
    }

    if (at_token_prefix(lex, "*", 1)) {
        // A spread (#295): `*x` reads as (%spread x). Only at the start of a
        // token and before more of it, so `*` alone stays the multiplication
        // symbol and `a*b` one symbol (lex_symbol). `**` is reserved, for
        // named-argument forwarding perhaps (#73), so it is an error rather
        // than a spread of a spread.
        if (peek_at(lex, 1) == '*') {
            Token tok = lex_to_delimiter(lex);
            const char *text = utstring_body(tok.value);
            size_t len = utstring_len(tok.value);
            const char *name = len > 2 ? text + 2 : "rest";
            int shown = excerpt_length(name, strlen(name));
            syntax_error(lex, "reserved-star", line, col, len, "`**` is reserved");
            error_hint(lex, "write a rest parameter or a spread with one star, as `*%.*s%s`",
                       shown, name, shown < (int)strlen(name) ? "..." : "");
            free_token(&tok);
            return make_token(TOKEN_ERROR, NULL, line, col);
        }
        advance(lex);
        return make_token(TOKEN_SPREAD, NULL, line, col);
    }

    // Otherwise it's a symbol, or a reserved word (parse_atom)
    Token tok = lex_symbol(lex);
    if (token_is(&tok, "nan")) {
        // Reserved so that nothing binds it meanwhile (#93): floats are
        // never NaN (#255), so there is no value for it to read as.
        syntax_error(lex, "nan", line, col, 3, "`nan` is not a value");
        error_hint(lex, "Lyra has no NaN; a float operation whose result would be NaN panics instead");
        free_token(&tok);
        return make_token(TOKEN_ERROR, NULL, line, col);
    }
    return tok;
}

// ---- Unbalanced-paren diagnostics (#101) ----
// When a list runs into the end of the input, the useful thing to report is
// where an unclosed '(' opened, not where the input ended. Finding it takes a
// second pass over the failing top-level form: report_unclosed re-lexes it
// from form_start (set by parse_next), tracking open parens. Nothing
// here runs unless parsing has already failed, so it can't affect valid code.

// Where the top-level form currently being parsed starts (its first token).
static ParseSource form_start;

typedef struct {
    size_t line, column;
} OpenParen;

// Report a list left open at the end of the input. With an open top-level
// form, a '(' at column 1 almost always starts a new top-level form, so the
// innermost list open at that point is probably the one missing its ')'
// (the indentation heuristic of parinfer and friends). Without one, report
// the innermost list still open at the end.
static void report_unclosed(Lexer *failed) {
    if (failed->diagnostic == NULL) return;
    Lexer lex = form_start;
    lex.diagnostic = NULL;  // the form already lexed cleanly up to the end
    OpenParen *stack = NULL;   // the lists open at the current token
    size_t depth = 0, cap = 0;
    size_t new_form_line = 0;  // nonzero once the heuristic fires

    for (;;) {
        Token tok = next_token(&lex);
        OpenParen here = {tok.line, tok.column};
        TokenType type = tok.type;
        free_token(&tok);
        if (type == TOKEN_EOF || type == TOKEN_ERROR) break;
        if (type == TOKEN_LPAREN) {
            if (depth > 0 && here.column == 1) {
                new_form_line = here.line;
                break;
            }
            if (depth == cap) {
                cap = cap ? cap * 2 : 16;
                stack = realloc(stack, cap * sizeof *stack);
                if (!stack) lyra_out_of_memory("looking for an unclosed `(`");
            }
            stack[depth++] = here;
        } else if (type == TOKEN_RPAREN && depth > 0) {
            depth--;
        }
    }

    OpenParen culprit = stack[depth - 1];  // the parse failed with a list open
    free(stack);
    char count[64] = "";  // how many `)` are missing, by this count
    if (depth > 1) snprintf(count, sizeof count, " (%zu lists are unclosed)", depth);
    if (new_form_line != 0) {
        syntax_error(failed, "unclosed-paren", culprit.line, culprit.column, 1,
                     "unclosed `(`: still open at line %zu, which starts a new form at column 1%s",
                     new_form_line, count);
        error_hint(failed, "it probably needs a `)` before line %zu", new_form_line);
    } else {
        syntax_error(failed, "unclosed-paren", culprit.line, culprit.column, 1,
                     "unclosed `(`: still open at the end of the input%s", count);
    }
}

// Forward declarations for parser
static Value* parse_expr(GC *gc, Lexer* lex, Token* current);
static Value* parse_list(GC *gc, Lexer* lex, size_t line, size_t column);

// Give `v`, just read at `line`/`column` of `lex`'s source, its position
// (types/srcpos.h, #66), unless the source is read without positions.
static void stamp(Lexer *lex, Value *v, size_t line, size_t column) {
    if (!lex->positions) return;
    SrcLoc loc = {srcpos_make(line, column), 0, lex->source_id};
    srcpos_set(v, loc);
}

// Parse an atom (number, string, or symbol)
static Value* parse_atom(GC *gc, Lexer *lex, Token* tok) {
    Value* val = NULL;

    switch (tok->type) {
        case TOKEN_NUMBER: {
            // The lexer checked the shape (see number_shape_error). Copy the
            // text without its '_' separators, so the C conversions see plain digits.
            const char *src = utstring_body(tok->value);
            char *text = malloc(strlen(src) + 1);
            if (!text) lyra_out_of_memory("reading a number literal");
            char *w = text;
            for (const char *r = src; *r; r++) if (*r != '_') *w++ = *r;
            *w = '\0';
            bool neg = (*text == '-');
            const char *digits = text + neg;
            int radix = (digits[0] == '0') ? radix_of_prefix((unsigned char)digits[1]) : 0;
            if (radix == 0 && strpbrk(digits, ".eE") != NULL) {
                // Overflow reads as inf (or -inf), underflow as 0.0: not
                // errors (Ysanne, #186).
                val = make_float(gc, decimal_text_to_double(text, (size_t)(w - text)));
            } else {
                // strtoull, not strtoul: long is 32-bit on Windows. The sign
                // is applied after, so the most negative int is writable.
                // Out of the int type's range (64-bit) is a parse error (NULL), never
                // a silent wrap.
                if (radix) digits += 2;
                errno = 0;
                unsigned long long m = strtoull(digits, NULL, radix ? radix : 10);
                unsigned long long max = (unsigned long long)INT64_MAX + neg;
                if (errno == ERANGE || m > max) {
                    char excerpt[NUMBER_ECHO_SIZE];
                    number_excerpt(src, excerpt);
                    syntax_error(lex, "int-out-of-range", tok->line, tok->column, strlen(src),
                                 "integer literal %s is out of range for int, which holds %" PRId64 " to %" PRId64,
                                 excerpt, INT64_MIN, INT64_MAX);
                    free(text);
                    return NULL;
                }
                // Negated while unsigned: -INT64_MIN doesn't fit in an int64_t
                val = make_int(gc, (int64_t)(neg ? 0 - m : m));
            }
            free(text);
            break;
        }

        case TOKEN_STRING:
            UT_string *str = gc_alloc_string(gc);
            utstring_concat(str, tok->value);
            val = make_string(gc, str);
            break;

        case TOKEN_SYMBOL:
            // The literals (#93): never symbols, so they can't be bound
            if (token_is(tok, "true")) { val = TRUE; break; }
            if (token_is(tok, "false")) { val = FALSE; break; }
            if (token_is(tok, "nil")) { val = NIL; break; }  // the empty list, ()
            if (token_is(tok, "inf")) { val = make_float(gc, INFINITY); break; }
            if (token_is(tok, "-inf")) { val = make_float(gc, -INFINITY); break; }
            // fallthrough
        case TOKEN_ESCAPED_SYMBOL: {
            UT_string *sym = gc_alloc_string(gc);
            utstring_concat(sym, tok->value);
            val = make_symbol(gc, sym);
            break;
        }

        case TOKEN_ERROR:
            break;  // the lexer already reported it

        case TOKEN_RPAREN:
            // Only reachable at top level: inside a list a ')' ends the list,
            // and parse_expr catches one right after a quote prefix.
            syntax_error(lex, "unmatched-paren", tok->line, tok->column, 1,
                         "unmatched `)`: there is no open `(` for it to close");
            break;

        default:
            syntax_error(lex, NULL, tok->line, tok->column, 1, "internal error: unexpected token type %d", tok->type);
            break;
    }

    if (val) stamp(lex, val, tok->line, tok->column);
    return val;
}

// Parse a list: ( expr1 expr2 ... ), whose '(' was at `line`/`column`.
// The first cell has the list's position (the '('), each later cell its
// element's, so a tail such as (cdr form) points at its first element.
static Value* parse_list(GC *gc, Lexer* lex, size_t line, size_t column) {
    // We've already seen the '('. Built front to back: `result` keeps `end`,
    // the last cell so far, alive, and each new cell is linked to its cdr.
    Value* result = NIL;
    Value *end = NULL;
    size_t roots = gc_root_depth(gc);
    GC_ROOT(gc, result);

    while (true) {
        Token tok = next_token(lex);
        size_t elem_line = tok.line;
        size_t elem_column = tok.column;

        if (tok.type == TOKEN_RPAREN) {
            free_token(&tok);
            break;
        }

        if (tok.type == TOKEN_EOF) {
            free_token(&tok);
            hit_end_of_input = true;
            report_unclosed(lex);
            gc_root_restore(gc, roots);
            return NULL;
        }

        Value* elem = parse_expr(gc, lex, &tok);
        if (!elem) {
            gc_root_restore(gc, roots);
            return NULL;
        }

        Value *cell = gc_alloc_cons_value(gc, elem, NIL);  // keeps elem alive
        if (end == NULL) {
            result = cell;
            stamp(lex, cell, line, column);
        } else {
            end->data.as_cons->cdr = cell;
            stamp(lex, cell, elem_line, elem_column);
        }
        end = cell;
    }

    gc_root_restore(gc, roots);
    return result;
}

// The two-element list (head expr), for the reader's quote shorthands, all
// positioned at the shorthand (`line`/`column`) except `expr` itself.
static Value *wrap_form(GC *gc, Lexer *lex, char *head, Value *expr, size_t line, size_t column) {
    size_t roots = gc_root_depth(gc);
    GC_ROOT(gc, expr);
    Value *symbol = symbol_from_char(gc, head);
    GC_ROOT(gc, symbol);
    Value *tail = list_append(gc, expr, NIL);
    GC_ROOT(gc, tail);
    Value *result = list_append(gc, symbol, tail);
    gc_root_restore(gc, roots);
    stamp(lex, symbol, line, column);
    stamp(lex, result, line, column);
    SrcLoc expr_loc = srcpos_of(expr);
    if (expr_loc.pos != 0) srcpos_set(tail, expr_loc);
    return result;
}

// Read the fields directly after a form, `.b.c`: the list (. value b c). Without
// a `value` (NULL), one field, `.b`, which is (. b). The list and its `.` are at
// the first dot, and every name at itself, so an error about a field underlines
// just that, and one about `value` only `value`. The lexer is at the dot, past
// `field`, the first field, if that has been read.
static Value *parse_fields(GC *gc, Lexer *lex, Value *value, Token *field) {
    Token tok = field != NULL ? *field : lex_field(lex);
    size_t line = tok.line, column = tok.column;
    Value *result = NULL;
    Value *end = NULL;
    size_t roots = gc_root_depth(gc);
    GC_ROOT(gc, value);
    GC_ROOT(gc, result);  // keeps `end` alive
    Value *dot = symbol_from_char(gc, READER_FIELD_HEAD);
    stamp(lex, dot, line, column);
    result = end = gc_alloc_cons_value(gc, dot, NIL);
    stamp(lex, result, line, column);
    if (value != NULL) {
        Value *cell = gc_alloc_cons_value(gc, value, NIL);
        SrcLoc loc = srcpos_of(value);
        if (loc.pos != 0) srcpos_set(cell, loc);
        end->data.as_cons->cdr = cell;
        end = cell;
    }
    for (;;) {
        if (tok.type == TOKEN_ERROR) break;
        UT_string *name = gc_alloc_string(gc);
        utstring_concat(name, tok.value);
        free_token(&tok);
        Value *symbol = make_symbol(gc, name);
        stamp(lex, symbol, tok.line, tok.column + 1);
        Value *cell = gc_alloc_cons_value(gc, symbol, NIL);
        stamp(lex, cell, tok.line, tok.column + 1);
        end->data.as_cons->cdr = cell;
        end = cell;
        if (peek(lex) != '.') break;
        if (value == NULL) {
            // (. a b) would be `a.b`
            size_t dot_line = lex->line, dot_column = lex->column;
            Token rest = lex_to_delimiter(lex);
            syntax_error(lex, "nested-field-function", dot_line, dot_column, utstring_len(rest.value),
                         "a function that reads a field, such as `.x`, reads only one");
            error_hint(lex, "for a field of a field, write `(lambda (value) value.x.y)`");
            free_token(&rest);
            tok = make_token(TOKEN_ERROR, NULL, dot_line, dot_column);
            break;
        }
        tok = lex_field(lex);
    }
    gc_root_restore(gc, roots);
    return tok.type == TOKEN_ERROR ? NULL : result;
}

// `value`, just read from `current`, with the fields directly after it.
static Value *with_fields(GC *gc, Lexer *lex, Value *value, const Token *current) {
    if (value == NULL || peek(lex) != '.') return value;
    const char *literal = current->type == TOKEN_SYMBOL ? value_literal_name(value) : NULL;
    if (literal != NULL) {
        syntax_error(lex, "literal-field", current->line, current->column, strlen(literal),
                     "`%s` is a literal and has no fields", literal);
        return NULL;
    }
    return parse_fields(gc, lex, value, NULL);
}

static Value* parse_expr_level(GC *gc, Lexer *lex, Token *current);

// Parse a single expression, counting the nesting level for the diagnostic
// that says how deep the text was when the stack guard tripped (#316).
static Value* parse_expr(GC *gc, Lexer *lex, Token *current) {
    nesting_depth++;
    Value *result = parse_expr_level(gc, lex, current);
    nesting_depth--;
    return result;
}

static Value* parse_expr_level(GC *gc, Lexer *lex, Token *current) {
    // Each nesting level ('(' or a quote shorthand) recurses through here.
    // The parser can't panic (manual tokens), so it fails like any other
    // parse error: this level frees its token, and every enclosing level
    // frees its own on the way out. (An iterative parser would bound nesting
    // by memory instead, #54.)
    if (stack_guard_exhausted()) {
        report(lex, DIAGNOSTIC_PARSE_ERROR, "nesting-too-deep", current->line, current->column, 1,
               "nesting too deep");
        hit_stack_limit = true;
        lex->too_deep_depth = nesting_depth;
        free_token(current);
        return NULL;
    }

    if (current->type == TOKEN_LPAREN) {
        free_token(current);
        return with_fields(gc, lex, parse_list(gc, lex, current->line, current->column), current);
    }
    if (current->type == TOKEN_FIELD) {
        return parse_fields(gc, lex, NULL, current);
    }

    char *wrapper = NULL;
    const char *shorthand = NULL;
    switch (current->type) {
        case TOKEN_QUOTE: wrapper = "quote"; shorthand = "`'`"; break;
        case TOKEN_QUASIQUOTE_BACKTICK: wrapper = "quasiquote"; shorthand = "a backquote"; break;
        case TOKEN_UNQUOTE_COMMA: wrapper = "unquote"; shorthand = "`,`"; break;
        case TOKEN_UNQUOTE_SPLICING_COMMA_AT: wrapper = "unquote-splicing"; shorthand = "`,@`"; break;
        case TOKEN_SPREAD: wrapper = READER_SPREAD_HEAD; shorthand = "`*`"; break;
        default: break;
    }

    if (wrapper != NULL) {
        // 'x `x ,x ,@x *x read as (quote x) (quasiquote x) (unquote x)
        // (unquote-splicing x) (%spread x)
        Token next = next_token(lex);
        if (next.type == TOKEN_RPAREN || next.type == TOKEN_EOF) {
            if (next.type == TOKEN_EOF) hit_end_of_input = true;
            // Without this, a ')' here would be reported as unmatched.
            syntax_error(lex, "nothing-after-prefix", current->line, current->column,
                         current->type == TOKEN_UNQUOTE_SPLICING_COMMA_AT ? 2 : 1,
                         "%s has no expression after it", shorthand);
            free_token(&next);
            free_token(current);
            return NULL;
        }
        Value *expr = parse_expr(gc, lex, &next);
        free_token(current);
        if (!expr) {
            return NULL;
        }
        return wrap_form(gc, lex, wrapper, expr, current->line, current->column);
    }

    Value* val = with_fields(gc, lex, parse_atom(gc, lex, current), current);
    free_token(current);
    return val;
}

void parse_source_init(ParseSource *src, const char *data, size_t length) {
    src->input = data;
    src->length = length;
    src->pos = 0;
    src->line = src->first_line = 1;
    src->column = 1;
    src->source_id = 0;
    src->positions = true;
    src->too_deep_depth = 0;
    src->diagnostic = NULL;
}

Value *parse_next(GC *gc, ParseSource *src, ParseStatus *status, Diagnostic *diagnostic) {
    src->diagnostic = diagnostic;
    hit_end_of_input = false;
    hit_stack_limit = false;
    nesting_depth = 0;
    src->too_deep_depth = 0;
    skip_whitespace(src);
    form_start = *src;  // for report_unclosed
    Token tok = next_token(src);

    if (tok.type == TOKEN_EOF) {
        free_token(&tok);
        if (status) *status = PARSE_EOF;
        return NULL;
    }

    Value *result = parse_expr(gc, src, &tok);
    if (status) {
        *status = result             ? PARSE_OK
                  : hit_stack_limit  ? PARSE_TOO_DEEP
                  : hit_end_of_input ? PARSE_INCOMPLETE
                                     : PARSE_ERROR;
    }
    return result;
}

Value *parse_bytes(GC *gc, const char *data, size_t length) {
    ParseSource src;
    parse_source_init(&src, data, length);
    return parse_next(gc, &src, NULL, NULL);
}

Value *parse(GC *gc, const char *input) {
    return parse_bytes(gc, input, strlen(input));
}

size_t parse_open_depth(const char *data, size_t length) {
    ParseSource src;
    parse_source_init(&src, data, length);
    size_t depth = 0;
    for (;;) {
        Token tok = next_token(&src);
        TokenType type = tok.type;
        free_token(&tok);
        if (type == TOKEN_EOF || type == TOKEN_ERROR) break;
        if (type == TOKEN_LPAREN) {
            depth++;
        } else if (type == TOKEN_RPAREN && depth > 0) {
            depth--;
        }
    }
    return depth;
}

// ---- The extent of a form (for the underline of a panic) ----
// A value's position says only where it starts. These find where the form there
// ends, by the lexer's rules but without its tokens: a panic can't allocate.

// Pass over the token at `lex`, which isn't blank or the end. false if it isn't
// a well-formed one. Sets `opens` to 1 for `(`, -1 for `)`, else 0, and `prefix`
// for one that is part of the form after it.
static bool pass_token(Lexer *lex, int *opens, bool *prefix) {
    int c = peek(lex);
    *opens = c == '(' ? 1 : c == ')' ? -1 : 0;
    *prefix = false;
    if (c == '\0' || c == ';') return false;
    if (c == '(' || c == ')') {
        advance(lex);
        return true;
    }
    if (c == '.') {
        advance(lex);
        while (!ends_name(peek(lex))) advance(lex);
        return true;
    }
    if (c == '\'' || c == '`' || c == ',') {
        *prefix = true;
        advance(lex);
        if (c == ',' && peek(lex) == '@') advance(lex);
        return true;
    }
    if (c == '*' && peek_at(lex, 1) != '*' && at_token_prefix(lex, "*", 1)) {
        *prefix = true;
        advance(lex);
        return true;
    }
    if (c == '@' && peek_at(lex, 1) == '"') {
        advance(lex);
        c = '"';
    }
    if (c != '"') {
        bool number = ascii_is_digit(c) || (c == '-' && is_digit_at(lex, 1));
        while (number ? !is_delimiter(peek(lex)) : !ends_name(peek(lex))) advance(lex);
        return true;
    }
    advance(lex);
    while (peek(lex) != '"') {
        if (peek(lex) == '\\') advance(lex);
        if (peek(lex) == LEX_EOF || peek(lex) == '\n' || peek(lex) == '\r') return false;
        advance(lex);
    }
    advance(lex);
    return true;
}

bool reader_form_span(const char *text, size_t length, size_t start, size_t line, size_t column, FormSpan *span) {
    Lexer lex;
    parse_source_init(&lex, text, length);
    lex.pos = start;
    lex.line = line;
    lex.column = column;
    size_t depth = 0;
    if (start >= length || ascii_is_space(peek(&lex)) || peek(&lex) == '#' || peek(&lex) == ')') return false;
    // The fields after it are part of a field read, which starts at its first
    // dot (parse_fields), and of what is after a prefix: `'a.b` quotes them all
    bool has_fields = peek(&lex) == '.';
    for (;;) {
        skip_whitespace(&lex);
        if (peek(&lex) == LEX_EOF) return false;
        bool on_first_line = lex.line == line;
        int opens;
        bool prefix;
        if (!pass_token(&lex, &opens, &prefix)) return false;
        if (on_first_line) span->first_line_size = lex.pos - start;
        if (opens < 0 && depth == 0) return false;
        depth = opens > 0 ? depth + 1 : opens < 0 ? depth - 1 : depth;
        if (depth == 0 && prefix) has_fields = true;
        if (depth == 0 && !prefix && !(has_fields && peek(&lex) == '.')) break;
    }
    span->end_line = lex.line;
    span->end_column = lex.column;
    return true;
}
