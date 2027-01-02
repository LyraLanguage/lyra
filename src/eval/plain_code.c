// Showing expanded code to people: name_plain_code (names.h, #405).
//
// A template's names are printed plainly if that reads right. To find out, the
// form is read as code, keeping track of what it binds around each name. For
// every name there are two readings: what it means, which is the binding with
// its key, and what it would mean printed plainly, which is the innermost
// binding with its spelling. Where the two differ, every name with that
// spelling keeps its tag.
//
// Unlike the walker in body.c this expands nothing and reports nothing, since
// it also reads code that is wrong. What a macro call in the form binds isn't
// known, so names in its arguments are only plain if no other name is spelled
// the same.

#include "eval/names.h"
#include "eval/body.h"
#include "eval/closure.h"
#include "eval/rebuild.h"
#include "builtins/intrinsics_type.h"
#include "panic/panic.h"
#include "panic/stack_guard.h"
#include "reader/parser.h"
#include "types/boolean.h"
#include "types/champ.h"
#include "types/list.h"
#include "types/repr.h"
#include "types/symbol.h"

// The names bound around a piece of the form, one per `lambda`, `let`, `match`
// clause or `fn`, its body's definitions included. The user roots `names` and
// `maybe`.
typedef struct Env {
    struct Env *outer;
    Value *names;
    Value *maybe;  // marked names that a macro call among the body's forms may define
    bool is_top;  // the form's own definitions
} Env;

typedef struct Reading {
    Closure *closure;
    // By spelling (a plain symbol)
    ChampNode *names;      // -> the symbol the form has it as, or false if there are two
    ChampNode *misread;    // it can't be plain
    ChampNode *in_macros;  // it is in a macro call's arguments
    // What the form itself defines, as written
    ChampNode *macros;
    ChampNode *constructors;
} Reading;

static bool is_list(Value *v) {
    return v->type == TYPE_CONS && !is_nil(v);
}

static bool same_key(const UT_string *a, const UT_string *b) {
    return a->i == b->i && memcmp(a->d, b->d, a->i) == 0;
}

static bool same_spelling(Value *a, Value *b) {
    UT_string x = name_spelling(a->data.as_symbol), y = name_spelling(b->data.as_symbol);
    return same_key(&x, &y);
}

static bool has(ChampNode *set, Value *key) {
    return champ_lookup(set, key, champ_hash(key)) != NULL;
}

static void put(GC *gc, ChampNode **map, Value *key, Value *value) {
    *map = champ_insert(gc, *map, key, value, champ_hash(key));
}

static void note_misread(GC *gc, Reading *r, Value *sym) {
    size_t roots = gc_root_depth(gc);
    Value *datum = name_datum(gc, sym);
    GC_ROOT(gc, datum);
    put(gc, &r->misread, datum, TRUE);
    gc_root_restore(gc, roots);
}

static Value *note_name(GC *gc, Value *sym, void *ctx) {
    Reading *r = ctx;
    size_t roots = gc_root_depth(gc);
    GC_ROOT(gc, sym);
    Value *datum = name_datum(gc, sym);
    GC_ROOT(gc, datum);
    Value **entry = champ_lookup(r->names, datum, champ_hash(datum));
    if (entry == NULL) {
        put(gc, &r->names, datum, sym);
    } else if (entry[1]->type == TYPE_SYMBOL && !symbol_eq(entry[1], sym)) {
        put(gc, &r->names, datum, FALSE);
    }
    gc_root_restore(gc, roots);
    return sym;
}

// ---- One name ------------------------------------------------------------------

static Env *binding_env(Env *env, Value *sym, bool by_spelling) {
    for (; env != NULL; env = env->outer) {
        for (Value *n = env->names; !is_nil(n); n = list_tail(n)) {
            if (by_spelling ? same_spelling(list_head(n), sym) : symbol_eq(list_head(n), sym)) return env;
        }
    }
    return NULL;
}

static bool maybe_defined(Env *env, Value *sym) {
    for (; env != NULL; env = env->outer) {
        for (Value *n = env->maybe; !is_nil(n); n = list_tail(n)) {
            if (symbol_eq(list_head(n), sym)) return true;
        }
    }
    return false;
}

// Whether `sym`, which nothing in the form binds, means the same as its
// spelling does in the closure.
static bool free_reads_right(Reading *r, Value *sym) {
    UT_string *key = sym->data.as_symbol;
    if (name_tag(key) == NAME_PLAIN) return true;
    UT_string plain = name_spelling(key);
    Closure *binding = find_binding_closure(r->closure, key);
    if (binding != find_binding_closure(r->closure, &plain)) return false;
    if (binding == NULL) return true;
    Closure *home = r->closure;
    UT_string view = name_locate(&home, key);
    return same_key(&view, &plain);
}

// Whether `sym` names a constructor in a pattern of a `match` in `env`.
static bool is_constructor(GC *gc, Reading *r, Env *env, Value *sym) {
    Env *binding = binding_env(env, sym, false);
    if (binding != NULL) return binding->is_top && has(r->constructors, sym);
    return !symbol_is(sym, "_") && constructor_named(gc, r->closure, sym) != NULL;
}

static Value *read_name(GC *gc, Reading *r, Env *env, Value *sym, bool in_macro) {
    if (gc_is_static_value(sym)) return sym;
    size_t roots = gc_root_depth(gc);
    GC_ROOT(gc, sym);
    note_name(gc, sym, r);
    bool is_marked = name_tag(sym->data.as_symbol) == NAME_MARKED;
    if (in_macro) {
        Value *datum = name_datum(gc, sym);
        GC_ROOT(gc, datum);
        put(gc, &r->in_macros, datum, TRUE);
    }
    Env *meant = binding_env(env, sym, false), *read = binding_env(env, sym, true);
    bool right = meant == read;
    if (right && meant == NULL) {
        right = free_reads_right(r, sym);
    } else if (!right && meant == NULL && read->is_top) {
        // The form defines the plain name here, which is this one's own module
        Closure *home = r->closure;
        UT_string view = name_locate(&home, sym->data.as_symbol);
        right = home == r->closure && name_tag(&view) == NAME_PLAIN;
    }
    if (!right) note_misread(gc, r, sym);
    if (is_marked && !in_macro && meant == NULL && !maybe_defined(env, sym)) {
        Closure *home = r->closure;
        UT_string view = name_locate(&home, sym->data.as_symbol);
        // Not the same key: that is a definition of the same use of the macro
        Closure *binding = same_key(&view, sym->data.as_symbol) ? NULL : find_binding_closure(home, &view);
        if (binding != NULL) sym = name_pin(gc, &view, home, binding, sym);
    }
    gc_root_restore(gc, roots);
    return sym;
}

// ---- What a form binds ----------------------------------------------------------

static void bind(GC *gc, Reading *r, Env *env, Value *sym) {
    if (sym->type != TYPE_SYMBOL || symbol_is(sym, "_")) return;
    note_name(gc, sym, r);
    // Printed plainly, a definition private to the use would look like one
    // that the code around can use
    if (env->is_top && name_tag(sym->data.as_symbol) != NAME_PLAIN) note_misread(gc, r, sym);
    for (Value *n = env->names; !is_nil(n); n = list_tail(n)) {
        if (symbol_eq(list_head(n), sym)) return;
        if (same_spelling(list_head(n), sym)) note_misread(gc, r, sym);
    }
    env->names = gc_alloc_cons_value(gc, sym, env->names);
}

// Bind the names in a parameter list or a pattern: value patterns (`,expr`) and
// quoted literals bind nothing. In a `match`'s, `match` is the scope around it, in
// which a constructor's name is none the pattern binds; else it is NULL.
static void bind_all(GC *gc, Reading *r, Env *env, Value *pattern, Env *match) {
    stack_guard_check();
    if (pattern->type == TYPE_SYMBOL) {
        bind(gc, r, env, pattern);
        if (match != NULL && name_tag(pattern->data.as_symbol) != NAME_PLAIN) {
            Value *datum = name_datum(gc, pattern);
            size_t roots = gc_root_depth(gc);
            GC_ROOT(gc, datum);
            if (is_constructor(gc, r, match, datum)) note_misread(gc, r, pattern);
            gc_root_restore(gc, roots);
        }
        return;
    }
    if (!is_list(pattern)) return;
    Value *head = list_head(pattern);
    if (symbol_is(head, "quote") || symbol_is(head, "unquote") || symbol_is(head, "unquote-splicing")) return;
    bool skip = reader_is_spread(pattern) ||
                (match != NULL && head->type == TYPE_SYMBOL && is_constructor(gc, r, match, head));
    for (Value *c = skip ? list_tail(pattern) : pattern; is_list(c); c = list_tail(c)) {
        bind_all(gc, r, env, list_head(c), match);
    }
}

// Whether `head` calls a macro written in Lyra, so what is in the call isn't
// known. `*is_fn` instead if it is the prelude's `fn`, whose syntax is.
static bool calls_macro(Reading *r, Env *env, Value *head, bool *is_fn) {
    *is_fn = false;
    if (head->type != TYPE_SYMBOL || is_special_form_name(head)) return false;
    Env *binding = binding_env(env, head, false);
    if (binding != NULL) return binding->is_top && has(r->macros, head);
    if (maybe_defined(env, head)) return true;
    Value *value = get_var(r->closure, head->data.as_symbol);
    if (value == NULL || value->type != TYPE_MACRO) return false;
    *is_fn = name_spelled(head, "fn") && find_binding_closure(r->closure, head->data.as_symbol)->parent == NULL;
    return !*is_fn;
}

static Value *note_maybe_defined(GC *gc, Value *sym, void *ctx) {
    Env *env = ctx;
    if (name_tag(sym->data.as_symbol) == NAME_MARKED) env->maybe = gc_alloc_cons_value(gc, sym, env->maybe);
    return sym;
}

// Bind the constructors of the `type` form with the arguments `args`.
static void bind_type(GC *gc, Reading *r, Env *env, Value *args) {
    // Two uses of one macro define two types, which plain would be one
    Value *name = list_head(args);
    if (name->type == TYPE_SYMBOL && name_tag(name->data.as_symbol) != NAME_PLAIN) note_misread(gc, r, name);
    for (Value *c = list_tail(args); is_list(c); c = list_tail(c)) {
        Value *clause = list_head(c);
        if (!is_list(clause) || list_head(clause)->type != TYPE_SYMBOL || is_deriving_clause(clause)) continue;
        bind(gc, r, env, list_head(clause));
        put(gc, &r->constructors, list_head(clause), TRUE);
    }
}

// Bind what the forms from the cell `forms` on, a body's or the top level's,
// define.
static void bind_definitions(GC *gc, Reading *r, Env *env, Value *forms) {
    stack_guard_check();
    for (; is_list(forms); forms = list_tail(forms)) {
        Value *form = list_head(forms);
        if (!is_list(form) || !is_list(list_tail(form))) continue;
        Value *head = list_head(form);
        bool is_fn;
        if (calls_macro(r, env, head, &is_fn)) {
            name_rewrite(gc, list_tail(form), note_maybe_defined, env);  // changes nothing
        } else if (symbol_is(head, "begin")) {
            bind_definitions(gc, r, env, list_tail(form));
        } else if (is_fn || symbol_is(head, "define") || symbol_is(head, "define-macro")) {
            Value *name = list_index(form, 1);
            bind(gc, r, env, name);
            if (symbol_is(head, "define-macro") && name->type == TYPE_SYMBOL) put(gc, &r->macros, name, TRUE);
        } else if (symbol_is(head, "type")) {
            bind_type(gc, r, env, list_tail(form));
        } else if (symbol_is(head, "import") && is_list(list_tail(list_tail(form)))) {
            for (Value *n = list_index(form, 2); is_list(n); n = list_tail(n)) bind(gc, r, env, list_head(n));
        }
    }
}

// ---- Reading the form -----------------------------------------------------------

typedef struct MacroArgument {
    Reading *reading;
    Env *env;
} MacroArgument;

static Value *read_macro_argument(GC *gc, Value *sym, void *ctx) {
    MacroArgument *arg = ctx;
    return read_name(gc, arg->reading, arg->env, sym, true);
}

static Value *read_form(GC *gc, Reading *r, Env *env, Value *form);

// `list` with each element from its cell `from` on read as an expression.
static Value *read_from(GC *gc, Reading *r, Env *env, Value *list, Value *from) {
    Rebuild rb = rebuild_start(list);
    size_t roots = gc_root_depth(gc);
    rebuild_root(gc, &rb);
    for (; is_list(from); from = list_tail(from)) {
        rebuild_set(gc, &rb, from, read_form(gc, r, env, list_head(from)));
    }
    gc_root_restore(gc, roots);
    return rebuild_done(&rb);
}

// `list`, whose cells after `cell` are a body, in a scope with the names that
// `cell` holds the parameters or, in a `match`, the pattern of.
static Value *read_scope(GC *gc, Reading *r, Env *outer, Value *list, Value *cell, bool is_match) {
    Env env = {outer, NIL, NIL, false};
    size_t roots = gc_root_depth(gc);
    GC_ROOT(gc, list);
    GC_ROOT(gc, env.names);
    GC_ROOT(gc, env.maybe);
    bind_all(gc, r, &env, list_head(cell), is_match ? outer : NULL);
    bind_definitions(gc, r, &env, list_tail(cell));
    list = read_from(gc, r, &env, list, list_tail(cell));
    gc_root_restore(gc, roots);
    return list;
}

static Value *read_let(GC *gc, Reading *r, Env *outer, Value *form) {
    Value *cell = list_tail(form);
    Env env = {outer, NIL, NIL, false};
    Rebuild rb = rebuild_start(list_head(cell));
    size_t roots = gc_root_depth(gc);
    GC_ROOT(gc, form);
    GC_ROOT(gc, env.names);
    GC_ROOT(gc, env.maybe);
    rebuild_root(gc, &rb);
    for (Value *b = rb.list; is_list(b); b = list_tail(b)) {
        // Each value sees the names before it
        Value *binding = list_head(b);
        if (!is_list(binding)) continue;
        rebuild_set(gc, &rb, b, read_from(gc, r, &env, binding, list_tail(binding)));
        bind_all(gc, r, &env, list_head(binding), NULL);
    }
    bind_definitions(gc, r, &env, list_tail(cell));
    form = with_item(gc, form, cell, rebuild_done(&rb));
    form = read_from(gc, r, &env, form, list_tail(list_tail(form)));
    gc_root_restore(gc, roots);
    return form;
}

// `pattern` with its value patterns and constructors' names read, in the scope
// around the `match`.
static Value *read_pattern(GC *gc, Reading *r, Env *env, Value *pattern) {
    stack_guard_check();
    if (!is_list(pattern)) return pattern;
    if (symbol_is(list_head(pattern), "unquote")) return read_from(gc, r, env, pattern, list_tail(pattern));
    if (symbol_is(list_head(pattern), "quote")) return name_datum_all(gc, pattern);
    Rebuild rb = rebuild_start(pattern);
    size_t roots = gc_root_depth(gc);
    rebuild_root(gc, &rb);
    Value *head = list_head(pattern), *c = pattern;
    if (head->type == TYPE_SYMBOL && !reader_is_spread(pattern) && is_constructor(gc, r, env, head)) {
        rebuild_set(gc, &rb, c, read_name(gc, r, env, head, false));
        c = list_tail(c);
    }
    for (; is_list(c); c = list_tail(c)) {
        rebuild_set(gc, &rb, c, read_pattern(gc, r, env, list_head(c)));
    }
    gc_root_restore(gc, roots);
    return rebuild_done(&rb);
}

// `form` with every element from its cell `from` on read by its place in a
// `match` (a clause) or a `dict` (a pair).
static Value *read_parts(GC *gc, Reading *r, Env *env, Value *form, Value *from, bool is_match) {
    Rebuild rb = rebuild_start(form);
    size_t roots = gc_root_depth(gc);
    rebuild_root(gc, &rb);
    Value *part = NIL;
    GC_ROOT(gc, part);
    for (; is_list(from); from = list_tail(from)) {
        part = list_head(from);
        if (!is_list(part)) {
            part = read_form(gc, r, env, part);
        } else if (is_match) {
            part = with_item(gc, part, part, read_pattern(gc, r, env, list_head(part)));
            part = read_scope(gc, r, env, part, part, true);
        } else {
            part = read_from(gc, r, env, part, part);
        }
        rebuild_set(gc, &rb, from, part);
    }
    gc_root_restore(gc, roots);
    return rebuild_done(&rb);
}

// `form` with its head read as a name, and every name after it as in a macro
// call: what they mean there isn't known.
static Value *read_unknown(GC *gc, Reading *r, Env *env, Value *form) {
    size_t roots = gc_root_depth(gc);
    GC_ROOT(gc, form);
    form = with_item(gc, form, form, read_form(gc, r, env, list_head(form)));
    MacroArgument arg = {r, env};
    form = with_tail(gc, form, form, name_rewrite(gc, list_tail(form), read_macro_argument, &arg));
    gc_root_restore(gc, roots);
    return form;
}

// `(type name clause ...)`: only the constructors' names are more than data.
static Value *read_type(GC *gc, Value *form) {
    Value *clauses = list_tail(list_tail(form));
    Rebuild rb = rebuild_start(form);
    size_t roots = gc_root_depth(gc);
    rebuild_root(gc, &rb);
    for (; is_list(clauses); clauses = list_tail(clauses)) {
        Value *clause = list_head(clauses);
        if (!is_list(clause)) continue;
        rebuild_set(gc, &rb, clauses,
                    is_deriving_clause(clause) ? name_datum_all(gc, clause)
                                               : with_tail(gc, clause, clause, name_datum_all(gc, list_tail(clause))));
    }
    gc_root_restore(gc, roots);
    return rebuild_done(&rb);
}

// read_form for a special form with arguments.
static Value *read_special(GC *gc, Reading *r, Env *env, Value *form, SyntaxKind kind) {
    Value *args = list_tail(form);
    // No default: a compiler warning for a kind without a case, and a panic below
    switch (kind) {
        case SYNTAX_LAMBDA: return read_scope(gc, r, env, form, args, false);
        case SYNTAX_LET: return read_let(gc, r, env, form);
        case SYNTAX_DICT: return read_parts(gc, r, env, form, args, false);
        case SYNTAX_DEFINE:
        case SYNTAX_DEFINE_MACRO: return read_from(gc, r, env, form, list_tail(args));
        case SYNTAX_TYPE: return read_type(gc, form);
        case SYNTAX_EXPRESSIONS: return read_from(gc, r, env, form, args);
        case SYNTAX_MATCH: {
            size_t roots = gc_root_depth(gc);
            GC_ROOT(gc, form);
            form = with_item(gc, form, args, read_form(gc, r, env, list_head(args)));
            form = read_parts(gc, r, env, form, list_tail(list_tail(form)), true);
            gc_root_restore(gc, roots);
            return form;
        }
        case SYNTAX_INERT:
            if (symbol_is(list_head(form), "quote")) return name_datum_all(gc, form);
            if (symbol_is(list_head(form), "doc")) return read_from(gc, r, env, form, args);
            return read_unknown(gc, r, env, form);
    }
    lyra_panic("internal error: name_plain_code can't read `%s`", utstring_body(list_head(form)->data.as_symbol));
}

// `form` read as an expression: its data without tags, and the modules' names
// pinned.
static Value *read_form(GC *gc, Reading *r, Env *env, Value *form) {
    stack_guard_check();
    if (form->type == TYPE_SYMBOL) return read_name(gc, r, env, form, false);
    if (!is_list(form)) return form;
    Value *head = list_head(form), *args = list_tail(form);
    SyntaxKind kind;
    if (is_list(args) && head->type == TYPE_SYMBOL && special_form_syntax(head, &kind)) {
        return read_special(gc, r, env, form, kind);
    }
    bool is_fn;
    if (!is_list(args)) return read_from(gc, r, env, form, form);
    if (calls_macro(r, env, head, &is_fn)) return read_unknown(gc, r, env, form);
    if (!is_fn) return read_from(gc, r, env, form, form);
    size_t roots = gc_root_depth(gc);
    GC_ROOT(gc, form);
    form = with_item(gc, form, form, read_form(gc, r, env, head));
    args = list_tail(form);
    if (is_list(list_tail(args))) form = read_scope(gc, r, env, form, list_tail(args), false);
    gc_root_restore(gc, roots);
    return form;
}

// ---- The result -----------------------------------------------------------------

static bool has_tagged(Value *form) {
    stack_guard_check();
    if (form->type == TYPE_SYMBOL) return name_tag(form->data.as_symbol) != NAME_PLAIN;
    for (; is_list(form); form = list_tail(form)) {
        if (has_tagged(list_head(form))) return true;
    }
    return false;
}

static Value *plain_name(GC *gc, Value *sym, void *ctx) {
    Reading *r = ctx;
    if (name_tag(sym->data.as_symbol) == NAME_PLAIN) return sym;
    size_t roots = gc_root_depth(gc);
    GC_ROOT(gc, sym);
    Value *datum = name_datum(gc, sym);
    gc_root_restore(gc, roots);
    Value **entry = champ_lookup(r->names, datum, champ_hash(datum));
    bool two = entry != NULL && entry[1]->type != TYPE_SYMBOL;
    bool misread = r->closure == NULL ? two : has(r->misread, datum) || (two && has(r->in_macros, datum));
    return misread ? sym : datum;
}

Value *name_plain_code(GC *gc, Closure *closure, Value *form) {
    if (!has_tagged(form)) return form;
    ChampNode *empty = champ_empty(CHAMP_DICT_STRIDE);
    Reading r = {closure, empty, empty, empty, empty, empty};
    Env top = {NULL, NIL, NIL, true};
    Value *forms = NIL;
    size_t roots = gc_root_depth(gc);
    GC_ROOT(gc, form);
    GC_ROOT(gc, r.closure);
    GC_ROOT(gc, r.names);
    GC_ROOT(gc, r.misread);
    GC_ROOT(gc, r.in_macros);
    GC_ROOT(gc, r.macros);
    GC_ROOT(gc, r.constructors);
    GC_ROOT(gc, top.names);
    GC_ROOT(gc, top.maybe);
    GC_ROOT(gc, forms);
    if (closure == NULL) {
        name_rewrite(gc, form, note_name, &r);  // changes nothing
    } else {
        forms = gc_alloc_cons_value(gc, form, NIL);
        bind_definitions(gc, &r, &top, forms);
        form = read_form(gc, &r, &top, form);
    }
    form = name_rewrite(gc, form, plain_name, &r);
    gc_root_restore(gc, roots);
    return form;
}

UT_string *repr_code(GC *gc, Closure *closure, Value *form) {
    return repr(gc, name_plain_code(gc, closure, form));
}

const char *code_of(GC *gc, Closure *closure, Value *form) {
    size_t roots = gc_root_depth(gc);
    form = name_plain_code(gc, closure, form);
    GC_ROOT(gc, form);
    const char *text = repr_of(gc, form);
    gc_root_restore(gc, roots);
    return text;
}
