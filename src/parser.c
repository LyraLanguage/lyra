#include "parser.h"
#include "types/list.h"
#include "types/float.h"
#include "types/int.h"
#include "types/string.h"
#include "types/symbol.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <ctype.h>
#include <errno.h>
#include <limits.h>
#include <stdbool.h>
#include <stdarg.h>

// Parse diagnostics go to stderr unless suppressed (see parse_form_quiet). A
// file-static flag rather than a parameter threaded through every helper; the
// interpreter is single-threaded. A later version that reports positions can
// replace this with a diagnostic record filled in at the failure site.
static bool diagnostics_enabled = true;

static void parse_diag(const char *fmt, ...) {
    if (!diagnostics_enabled) return;
    va_list ap;
    va_start(ap, fmt);
    vfprintf(stderr, fmt, ap);
    va_end(ap);
}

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

// Initialize lexer
static Lexer make_lexer(const char* input) {
    Lexer lex;
    lex.input = input;
    lex.pos = 0;
    lex.line = 1;
    lex.column = 1;
    return lex;
}

// Peek current character
static char peek(Lexer* lex) {
    return lex->input[lex->pos];
}

// Advance one character
static char advance(Lexer* lex) {
    char c = lex->input[lex->pos++];
    if (c == '\n') {
        lex->line++;
        lex->column = 1;
    } else {
        lex->column++;
    }
    return c;
}

// Skip whitespace and comments
static void skip_whitespace(Lexer* lex) {
    while (true) {
        char c = peek(lex);
        if (isspace(c)) {
            advance(lex);
        } else if (c == ';') {
            // Line comment - skip until newline
            while (peek(lex) != '\0' && peek(lex) != '\n') {
                advance(lex);
            }
        } else {
            break;
        }
    }
}

// Lex a string literal
static Token lex_string(Lexer* lex) {
    size_t start_line = lex->line;
    size_t start_col = lex->column;

    advance(lex); // Skip opening "

    UT_string *buffer;
    utstring_new(buffer);

    while (peek(lex) != '"' && peek(lex) != '\0') {
        char c = advance(lex);
        if (c == '\\' && peek(lex) != '\0') {
            // Handle escape sequences
            char next = advance(lex);
            switch (next) {
                case 'n': utstring_printf(buffer, "\n"); break;
                case 't': utstring_printf(buffer, "\t"); break;
                case 'r': utstring_printf(buffer, "\r"); break;
                case '\\': utstring_printf(buffer, "\\"); break;
                case '"': utstring_printf(buffer, "\""); break;
                case '0': utstring_bincpy(buffer, "", 1); break;  // one NUL byte (the "" literal's terminator)
                default:
                    // Unknown escapes are errors, so a meaning can be added
                    // later without breaking existing programs.
                    parse_diag("Unknown escape sequence in string literal: \\%c (line %zu)\n",
                            next, lex->line);
                    utstring_free(buffer);
                    return make_token(TOKEN_ERROR, NULL, start_line, start_col);
            }
        } else {
            utstring_printf(buffer, "%c", c);
        }
    }

    if (peek(lex) != '"') {
        // Ran off the end of the input: an unterminated literal is a syntax error.
        parse_diag("Unterminated string literal (line %zu)\n", start_line);
        utstring_free(buffer);
        return make_token(TOKEN_ERROR, NULL, start_line, start_col);
    }
    advance(lex); // Skip closing "

    return make_token(TOKEN_STRING, buffer, start_line, start_col);
}

// Lex a number
static Token lex_number(Lexer* lex) {
    size_t start_line = lex->line;
    size_t start_col = lex->column;

    UT_string *buffer;
    utstring_new(buffer);

    // Handle negative numbers
    if (peek(lex) == '-') {
        utstring_printf(buffer, "%c", advance(lex));
    }

    while (isdigit(peek(lex)) || peek(lex) == '.') {
        utstring_printf(buffer, "%c", advance(lex));
    }

    return make_token(TOKEN_NUMBER, buffer, start_line, start_col);
}

// Lex a symbol/identifier
static Token lex_symbol(Lexer* lex) {
    size_t start_line = lex->line;
    size_t start_col = lex->column;

    UT_string *buffer;
    utstring_new(buffer);

    // Symbols can contain letters, digits, and special chars like +, -, *, /, etc.
    while (peek(lex) != '\0' && !isspace(peek(lex)) &&
           peek(lex) != '(' && peek(lex) != ')' && peek(lex) != '"') {
        utstring_printf(buffer, "%c", advance(lex));
    }

    return make_token(TOKEN_SYMBOL, buffer, start_line, start_col);
}

// Get next token
static Token next_token(Lexer* lex) {
    skip_whitespace(lex);

    size_t line = lex->line;
    size_t col = lex->column;
    char c = peek(lex);

    if (c == '\0') {
        return make_token(TOKEN_EOF, NULL, line, col);
    }

    if (c == '(') {
        advance(lex);
        UT_string *data;
        utstring_new(data);
        utstring_printf(data, "(");
        return make_token(TOKEN_LPAREN, data, line, col);
    }

    if (c == ')') {
        advance(lex);
        UT_string *data;
        utstring_new(data);
        utstring_printf(data, ")");
        return make_token(TOKEN_RPAREN, data, line, col);
    }

    if (c == '"') {
        return lex_string(lex);
    }

    // Number: starts with digit or negative sign followed by digit
    if (isdigit(c) || (c == '-' && isdigit(lex->input[lex->pos + 1]))) {
        return lex_number(lex);
    }

    if (c == '\'') {
        advance(lex);
        UT_string *data;
        utstring_new(data);
        utstring_printf(data, "'");
        return make_token(TOKEN_QUOTE, data, line, col);
    }

    if (c == '`') {
        advance(lex);
        UT_string *data;
        utstring_new(data);
        utstring_printf(data, "`");
        return make_token(TOKEN_QUASIQUOTE_BACKTICK, data, line, col);
    }

    if (c == ',') {
        advance(lex);
        int token_type = TOKEN_UNQUOTE_COMMA;
        UT_string *data;
        utstring_new(data);
        utstring_printf(data, ",");

        if (peek(lex) == '@') {
            advance(lex);
            token_type = TOKEN_UNQUOTE_SPLICING_COMMA_AT;
            utstring_printf(data, "@");
        }

        return make_token(token_type, data, line, col);
    }

    // Otherwise it's a symbol
    return lex_symbol(lex);
}

// Forward declarations for parser
static Value* parse_expr(GC *gc, Lexer* lex, Token* current);
static Value* parse_list(GC *gc, Lexer* lex);

// Parse an atom (number, string, or symbol)
static Value* parse_atom(GC *gc, Token* tok) {
    Value* val = NULL;

    switch (tok->type) {
        case TOKEN_NUMBER: {
            // Check if it's a float or int
            if (utstring_find(tok->value, 0, ".", 1) >= 0) {
                val = make_float(gc, atof(utstring_body(tok->value)));
            } else {
                // strtoll, not strtol: long is 32-bit on Windows. Out-of-range
                // literals are a parse error (NULL), never a silent wrap.
                const char *text = utstring_body(tok->value);
                errno = 0;
                long long n = strtoll(text, NULL, 10);
                if (errno == ERANGE || n < INT_MIN || n > INT_MAX) {
                    parse_diag("Integer literal out of range: %s\n", text);
                    return NULL;
                }
                val = make_int(gc, (int)n);
            }
            break;
        }

        case TOKEN_STRING:
            UT_string *str = gc_alloc_string(gc);
            utstring_concat(str, tok->value);
            val = make_string(gc, str);
            break;

        case TOKEN_SYMBOL:
            UT_string *sym = gc_alloc_string(gc);
            utstring_concat(sym, tok->value);
            val = make_symbol(gc, sym);
            break;

        case TOKEN_ERROR:
            break;  // the lexer already reported it

        default:
            parse_diag("Unexpected token type in parse_atom\n");
            break;
    }

    return val;
}

// Parse a list: ( expr1 expr2 ... )
static Value* parse_list(GC *gc, Lexer* lex) {
    // We've already seen the '(', build a list of values then reverse it
    Value* result = NIL;
    size_t roots = gc_root_depth(gc);
    GC_ROOT(gc, result);

    while (true) {
        Token tok = next_token(lex);

        if (tok.type == TOKEN_RPAREN) {
            free_token(&tok);
            break;
        }

        if (tok.type == TOKEN_EOF) {
            free_token(&tok);
            parse_diag("Unexpected EOF while parsing list\n");
            gc_root_restore(gc, roots);
            return NULL;
        }

        Value* elem = parse_expr(gc, lex, &tok);
        if (!elem) {
            gc_root_restore(gc, roots);
            return NULL;
        }

        list_push(gc, elem, &result);
    }

    gc_root_restore(gc, roots);
    return list_reverse(gc, result);
}

// The two-element list (head expr), for the reader's quote shorthands.
static Value *wrap_form(GC *gc, char *head, Value *expr) {
    size_t roots = gc_root_depth(gc);
    GC_ROOT(gc, expr);
    Value *symbol = symbol_from_char(gc, head);
    GC_ROOT(gc, symbol);
    Value *result = list_append(gc, symbol, list_append(gc, expr, NIL));
    gc_root_restore(gc, roots);
    return result;
}

// Parse a single expression
static Value* parse_expr(GC *gc, Lexer *lex, Token *current) {
    if (current->type == TOKEN_LPAREN) {
        free_token(current);
        return parse_list(gc, lex);
    }

    char *wrapper = NULL;
    switch (current->type) {
        case TOKEN_QUOTE: wrapper = "quote"; break;
        case TOKEN_QUASIQUOTE_BACKTICK: wrapper = "quasiquote"; break;
        case TOKEN_UNQUOTE_COMMA: wrapper = "unquote"; break;
        case TOKEN_UNQUOTE_SPLICING_COMMA_AT: wrapper = "unquote-splicing"; break;
        default: break;
    }

    if (wrapper != NULL) {
        // 'x `x ,x ,@x read as (quote x) (quasiquote x) (unquote x) (unquote-splicing x)
        Token next = next_token(lex);
        Value *expr = parse_expr(gc, lex, &next);
        free_token(current);
        if (!expr) {
            return NULL;
        }
        return wrap_form(gc, wrapper, expr);
    }

    Value* val = parse_atom(gc, current);
    free_token(current);
    return val;
}

// Main parse function with position tracking
static Value *parse_form_impl(GC *gc, const char *input, size_t *consumed, ParseStatus *status) {
    Lexer lex = make_lexer(input);
    Token tok = next_token(&lex);

    if (tok.type == TOKEN_EOF) {
        free_token(&tok);
        if (consumed) *consumed = lex.pos;
        if (status) *status = PARSE_EOF;
        return NULL;
    }

    Value *result = parse_expr(gc, &lex, &tok);
    if (consumed) *consumed = lex.pos;
    if (status) *status = result ? PARSE_OK : PARSE_ERROR;
    return result;
}

Value *parse_form(GC *gc, const char *input, size_t *consumed, ParseStatus *status, bool quiet) {
    bool saved = diagnostics_enabled;
    diagnostics_enabled = !quiet;
    Value *result = parse_form_impl(gc, input, consumed, status);
    diagnostics_enabled = saved;
    return result;
}

Value* parse_with_pos(GC *gc, const char *input, size_t *consumed) {
    return parse_form(gc, input, consumed, NULL, false);
}

// Main parse function (backward compatibility)
Value* parse(GC *gc, const char *input) {
    return parse_with_pos(gc, input, NULL);
}

// Parse from UT_string
Value* parse_utstring(GC *gc, UT_string *str) {
    return parse(gc, utstring_body(str));
}
