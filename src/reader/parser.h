#pragma once

#include <utstring.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "types/value.h"
#include "panic/diagnostic.h"

// Token types
typedef enum TokenType {
    TOKEN_LPAREN,                    // (
    TOKEN_RPAREN,                    // )
    TOKEN_NUMBER,                    // 123, 3.14
    TOKEN_STRING,                    // "hello"
    TOKEN_SYMBOL,                    // foo, +, lambda (and the literals true, nil, inf, ...)
    TOKEN_ESCAPED_SYMBOL,            // @"any name" (#93)
    TOKEN_QUOTE,                     // '
    TOKEN_QUASIQUOTE_BACKTICK,       // `
    TOKEN_UNQUOTE_COMMA,             // ,
    TOKEN_UNQUOTE_SPLICING_COMMA_AT, // ,@
    TOKEN_SPREAD,                    // * at the start of a token, before more of it (#295)
    TOKEN_FIELD,                     // .name, a dot directly before the name of a field (#479)
    TOKEN_EOF,
    TOKEN_ERROR
} TokenType;

// Token structure
typedef struct {
    TokenType type;
    UT_string *value;       // Owned string (must be freed); NULL for punctuation
    size_t line;
    size_t column;
} Token;

// Source text being read form by form: `length` bytes at `input` (not a C
// string; it needn't be NUL-terminated, and a NUL byte in it is a syntax
// error outside string literals rather than the end of input). `pos` is the
// byte offset of the next unread byte; `line`/`column` (1-based, columns in
// bytes) are its position, carried across forms so diagnostics name the
// right line in multi-form input. The lexer's state is the same struct.
//
// Every value read is stamped with its line and column (types/srcpos.h,
// #66), in the source named by `source_id` (0, a string, unless the caller
// sets it with srcpos_add_source or srcpos_source_id). `positions` false reads without positions
// (the prelude does, so errors in its code are reported at the user's call).
typedef struct ParseSource {
    const char *input;
    size_t length;
    size_t pos;
    size_t line;
    size_t column;
    size_t first_line;   // the number of the line `input` starts with (1, but see cli/main.c)
    uint16_t source_id;  // GCObject.source for every value read
    bool positions;      // stamp positions (true after parse_source_init)
    // Set by a parse_next that returns PARSE_TOO_DEEP (else 0): how many
    // nested forms were open. See parse_text_too_deep.
    size_t too_deep_depth;
    Diagnostic *diagnostic;  // parse_next's
} ParseSource;
typedef ParseSource Lexer;

// How a parse_next call ended.
typedef enum ParseStatus {
    PARSE_OK,     // a form was returned
    PARSE_EOF,    // nothing but whitespace/comments left (returns NULL)
    PARSE_ERROR,  // malformed input (returns NULL)
    PARSE_INCOMPLETE,  // the input ended inside a form: an unclosed '(' or a quote
                       // prefix with nothing after it. More text could complete
                       // it (returns NULL). Everything else malformed is
                       // PARSE_ERROR.
    PARSE_TOO_DEEP     // the C stack ran out (stack_guard_exhausted) before the
                       // form was read: it nests too deeply, or the caller was
                       // already deep in the stack. Not a verdict on the text
                       // (returns NULL). Callers that can panic and have no
                       // syntax error to report turn it into the stack-overflow
                       // panic (#316); the others report it like PARSE_ERROR.
} ParseStatus;

// Nesting at which a PARSE_TOO_DEEP is blamed on the text rather than on a
// caller that was already deep in the stack (#316). The prelude nests a few
// dozen levels and no real program comes near 256, while a fresh stack
// reaches thousands of levels even in the smallest binary (1 MiB MSVC Debug
// tests), so a guard that trips this deep has the text itself to thank.
#define PARSE_TEXT_TOO_DEEP_DEPTH 256

// After parse_next returned PARSE_TOO_DEEP: true if `src`'s text is nested
// at least PARSE_TEXT_TOO_DEEP_DEPTH deep (a verdict on the text: report the
// diagnostic), false if the stack was probably nearly used up before
// the parse began (the stack-overflow panic).
static inline bool parse_text_too_deep(const ParseSource *src) {
    return src->too_deep_depth >= PARSE_TEXT_TOO_DEEP_DEPTH;
}

// Start reading `length` bytes at `data`. The buffer must outlive the
// ParseSource (if it's a Lyra string's buffer, keep the string rooted).
void parse_source_init(ParseSource *src, const char *data, size_t length);

// Parse the next form from `src` and advance past it. *status (may be NULL)
// tells end of input apart from a parse error; both return NULL. A caller
// that passes NULL must know the text is well formed and the stack deep
// enough, since a NULL form then can't be told from end of input. After any
// other failure, `diagnostic` says what is wrong and where (it is
// left alone on success); pass NULL to skip working that out. Never prints and
// never panics; tokens are freed on every path. After PARSE_ERROR the position
// is unspecified.
Value *parse_next(GC *gc, ParseSource *src, ParseStatus *status, Diagnostic *diagnostic);

// The first form of `length` bytes at `data` (NULL at end of input or on a
// parse error).
Value *parse_bytes(GC *gc, const char *data, size_t length);

// parse_bytes over a C string, for NUL-free text such as C literals (the
// prelude, tests): strlen gives the length.
Value *parse(GC *gc, const char *input);

// Where a form ends: `end_line`/`end_column` is just past it, and
// `first_line_size` is how many bytes of it are on the line it starts on,
// without a comment after them.
typedef struct FormSpan {
    size_t end_line, end_column;
    size_t first_line_size;
} FormSpan;

// Find the end of the form that starts at byte `start` of `text`, which is at
// `line`/`column`. false if no complete form starts there. For the underline of
// a panic, so it neither allocates nor recurses.
bool reader_form_span(const char *text, size_t length, size_t start, size_t line, size_t column, FormSpan *span);

// How many '(' are still open after the first `length` bytes at `data`, by a
// plain token scan (comments and strings respected; stops quietly at a lexer
// error). The REPL uses it to indent its continuation prompt.
size_t parse_open_depth(const char *data, size_t length);

// Whether `name` (`len` bytes) is one of the words the reader gives a meaning
// other than a symbol (#93): the literals `true`, `false`, `nil`, `inf`,
// `-inf`, and the reserved `nan`, which is a read error.
bool reader_is_reserved_word(const char *name, size_t len);

// Whether the interned symbol named `name` (`len` bytes, no NUL) reads back
// from its bare name as that same symbol. If not (a reserved word, a name
// with a delimiter, one that would lex as a number or a quote prefix, the
// empty name, ...), repr prints it in the escaped form `@"..."` (#93).
bool reader_symbol_name_is_bare(const char *name, size_t len);

// The spread form (#295): the reader reads `*x` as `(%spread x)`, the way it
// reads `'x` as `(quote x)`. A `*` is a spread prefix only at the start of a
// token and only when more of the token follows (`*` alone, `a*b` and
// `(* 2 3)` are symbols), and `**` there is a read error (#73 may give it a
// meaning). The form collects in a binding position (parameters, patterns)
// and spreads a list into a function call's arguments.
#define READER_SPREAD_HEAD "%spread"

// Whether `v` is a spread form: a list headed by the interned symbol
// `%spread`. Cheap (no strlen), since every call argument is checked.
bool reader_is_spread(Value *v);

// A field read (#479): the reader reads `a.b.c` as `(. a b c)`, and `.b` as
// `(. b)`, a function that reads field `b`. Alone, `.` is a symbol, the name of
// that special form.
#define READER_FIELD_HEAD "."

// Whether `v` is a field read: a list headed by the interned symbol `.` that ends
// in a name. `(. 1)` isn't one, but a list whose first element is the symbol.
bool reader_is_field_read(Value *v);
