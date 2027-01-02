// The special form `type` (#409): reading it and defining its constructors. What
// the built-in functions do with a value of such a type is in
// intrinsics_record.c, and the values themselves are in types/record.c. See
// builtins/README.md, "User-defined types".

#include "builtins/intrinsics_type.h"
#include <string.h>
#include "builtins/intrinsics.h"
#include "builtins/intrinsics_field.h"
#include "builtins/module.h"
#include "eval/body.h"
#include "eval/call.h"
#include "eval/closure.h"
#include "panic/panic.h"
#include "reader/parser.h"
#include "types/list.h"
#include "types/repr.h"
#include "types/srcpos.h"
#include "types/symbol.h"

// ---- Reading the form ---------------------------------------------------------

#define TYPE_HINT "for example, `(type Point (Point x y))`"

// Report what follows at `form`, if it has a position. A literal such as `true` and
// `()` have none, so call it with the form around them first.
static void at_form(Value *form) {
    if (form->pos != 0) srcpos_current = srcpos_of(form);
}

static const char *name_text(Value *symbol) {
    return utstring_body(symbol->data.as_symbol);
}

// `hint` is NULL if there is none.
LYRA_NORETURN static void panic_at(GC *gc, Value *form, const char *what, const char *hint) {
    at_form(form);
    lyra_panic_with_hint(hint, "%s, but got %s", what, repr_of(gc, form));
}

static bool is_list_form(Value *form) {
    return form->type == TYPE_CONS && !is_nil(form) && !reader_is_spread(form);
}

// Check that `name` can name a type or a constructor, which is `what`.
static void check_defined_name(GC *gc, Value *name, const char *what) {
    char expects[120];
    at_form(name);
    reject_literal_binding(name);
    reject_field_binding(name);
    reject_special_form_binding(name);
    if (name->type != TYPE_SYMBOL) {
        snprintf(expects, sizeof expects, "type expects a symbol as %s's name", what);
        panic_at(gc, name, expects, NULL);
    }
    if (is_throwaway_param(name)) lyra_panic("%s can't be called `_`: it is a throwaway and can't be read", what);
}

static bool symbols_contain(Value *symbols, Value *symbol) {
    for (; !is_nil(symbols); symbols = list_tail(symbols)) {
        if (symbol_eq(list_head(symbols), symbol)) return true;
    }
    return false;
}

// The name of the field `field`, which is a name or a `(name Type)` pair. The
// type can be any form.
static Value *check_field(GC *gc, Value *field) {
    static const char expects[] = "a field must be a name or a pair `(name Type)`";
    Value *name = field;
    reject_field_binding(field);
    if (field->type == TYPE_CONS) {
        // `'x`, `,x` and `*x` read as pairs too
        if (!is_list_form(field) || list_length(field) != 2) panic_at(gc, field, expects, NULL);
        name = list_head(field);
        reject_field_binding(name);
        if (symbol_is(name, "quote") || symbol_is(name, "quasiquote") || symbol_is(name, "unquote") ||
            symbol_is(name, "unquote-splicing")) {
            panic_at(gc, field, expects, NULL);
        }
    }
    at_form(name);
    reject_literal_binding(name);
    if (name->type != TYPE_SYMBOL) panic_at(gc, field, expects, NULL);
    if (is_throwaway_param(name)) lyra_panic("a field can't be called `_`: it is a throwaway and can't be read");
    if (symbol_is(name, READER_FIELD_HEAD)) lyra_panic("a field can't be called `.`: that is the form that reads a field");
    return name;
}

// The names of the fields of the constructor clause `clause`, in order.
static Value *read_fields(GC *gc, Value *clause) {
    Value *names = NIL;
    size_t roots = gc_root_depth(gc);
    GC_ROOT(gc, clause);
    GC_ROOT(gc, names);
    for (Value *f = list_tail(clause); !is_nil(f); f = list_tail(f)) {
        at_form(clause);
        Value *name = check_field(gc, list_head(f));
        if (symbols_contain(names, name)) {
            lyra_panic("the constructor `%s` has two fields called `%s`", name_text(list_head(clause)), name_text(name));
        }
        names = gc_alloc_cons_value(gc, name, names);
    }
    gc_root_restore(gc, roots);
    return list_reverse(gc, names);
}

// The Derive flag that `name` stands for in a `deriving` clause, or 0.
static unsigned derive_flag(Value *name) {
    static const Derive all[] = {DERIVE_EQ, DERIVE_HASH, DERIVE_REPR, DERIVE_ORDER};
    for (size_t i = 0; i < sizeof all / sizeof all[0]; i++) {
        if (symbol_is(name, derive_name(all[i]))) return all[i];
    }
    return 0;
}

// Panic if `clause` or what follows it, in the list `clauses` that starts with
// it, was meant as a `deriving` clause: `deriving Eq` without its parentheses, or
// `(derive Eq)`, which would otherwise define a constructor.
static void reject_near_deriving(GC *gc, Value *clauses) {
    Value *clause = list_head(clauses);
    bool bare = symbol_is(clause, "deriving");
    if (!bare) {
        if (!is_list_form(clause) || list_head(clause)->type != TYPE_SYMBOL || is_nil(list_tail(clause))) return;
        const char *head = name_text(list_head(clause));
        if (strncmp(head, "deriv", 5) != 0 && strncmp(head, "Deriv", 5) != 0) return;
        for (Value *n = list_tail(clause); !is_nil(n); n = list_tail(n)) {
            if (derive_flag(list_head(n)) == 0) return;  // a field: a constructor after all
        }
    }
    at_form(clause);
    UT_string *hint = gc_alloc_string(gc);
    utstring_printf(hint, "write `(deriving");
    bool is_empty = true;
    for (Value *n = list_tail(bare ? clauses : clause); !is_nil(n) && derive_flag(list_head(n)) != 0; n = list_tail(n)) {
        utstring_printf(hint, " %s", name_text(list_head(n)));
        is_empty = false;
    }
    utstring_printf(hint, is_empty ? " Eq)`" : ")`");
    lyra_panic_with_hint(utstring_body(hint), "what a type derives must be in parentheses, at the end of the `type` form");
}

// The Derive flags of the clause `(deriving name ...)`.
static unsigned read_deriving(GC *gc, Value *clause) {
    static const char expects[] = "deriving expects one or more of `Eq`, `Hash`, `Repr` and `Order`";
    unsigned derives = 0;
    if (is_nil(list_tail(clause))) panic_at(gc, clause, expects, NULL);
    for (Value *n = list_tail(clause); !is_nil(n); n = list_tail(n)) {
        Value *name = list_head(n);
        unsigned flag = derive_flag(name);
        if (flag == 0) {
            at_form(clause);
            panic_at(gc, name, expects, NULL);
        }
        if (derives & flag) {
            at_form(name);
            lyra_panic("deriving lists `%s` twice", name_text(name));
        }
        derives |= flag;
    }
    if (!(derives & DERIVE_EQ)) {
        at_form(clause);
        if (derives & DERIVE_HASH) lyra_panic("a type that derives `Hash` must derive `Eq` too, since a dict compares keys with `=`");
        if (derives & DERIVE_ORDER) lyra_panic("a type that derives `Order` must derive `Eq` too, since `<=` includes `=`");
    }
    return derives;
}

// Add the constructor the clause `clause` defines to `type` (rooted by the
// caller). `type->constructors` is kept latest first meanwhile.
static void add_constructor(GC *gc, RecordType *type, Value *clause, size_t index) {
    at_form(type->form);
    reject_field_binding(clause);
    if (!is_list_form(clause)) {
        static const char expects[] = "type expects each constructor as a list of its name and its fields";
        if (clause->type != TYPE_SYMBOL) panic_at(gc, clause, expects, TYPE_HINT);
        char hint[REPR_SHORT_MAX + 32];
        snprintf(hint, sizeof hint, "write `(%s)`, in parentheses even without fields", repr_of(gc, clause));
        panic_at(gc, clause, expects, hint);
    }
    at_form(clause);
    Value *name = list_head(clause);
    check_defined_name(gc, name, "a constructor");
    for (Value *c = type->constructors; !is_nil(c); c = list_tail(c)) {
        if (symbol_eq(constructor_variant(list_head(c))->name, name)) {
            lyra_panic("the type `%s` has two constructors called `%s`", utstring_body(type->name), name_text(name));
        }
    }
    size_t roots = gc_root_depth(gc);
    GC_ROOT(gc, clause);
    Value *fields = read_fields(gc, clause);
    GC_ROOT(gc, fields);
    Variant *variant = gc_alloc_variant(gc);
    variant->type = type;
    variant->name = name;
    variant->field_names = fields;
    variant->field_count = (size_t)list_length(fields);
    variant->index = index;
    GC_ROOT(gc, variant);
    Callable *callable = gc_alloc_callable(gc);
    callable->type = CONSTRUCTOR;
    callable->data.as_constructor = variant;
    Value *constructor = gc_alloc_value(gc, TYPE_FUNCTION, (ValueData){.as_function = callable});
    type->constructors = gc_alloc_cons_value(gc, constructor, type->constructors);
    gc_root_restore(gc, roots);
}

RecordType *read_type_form(GC *gc, Value *form, Value *module) {
    SrcLoc saved = srcpos_current;
    at_form(form);
    Value *args = list_tail(form);
    if (is_nil(args)) lyra_panic_with_hint(TYPE_HINT, "type expects a name and one or more constructors, but got 0 arguments");
    check_defined_name(gc, list_head(args), "a type");

    size_t roots = gc_root_depth(gc);
    GC_ROOT(gc, form);
    GC_ROOT(gc, module);
    RecordType *type = gc_alloc_record_type(gc);
    GC_ROOT(gc, type);
    type->name = list_head(args)->data.as_symbol;
    type->module = module;
    type->form = form;
    type->constructors = NIL;
    size_t count = 0;
    for (Value *c = list_tail(args); !is_nil(c); c = list_tail(c)) {
        Value *clause = list_head(c);
        if (is_list_form(clause) && symbol_is(list_head(clause), "deriving")) {
            if (!is_nil(list_tail(c))) {
                at_form(clause);
                lyra_panic("the `deriving` clause of a type must come last");
            }
            type->derives = read_deriving(gc, clause);
        } else {
            reject_near_deriving(gc, c);
            add_constructor(gc, type, clause, count++);
        }
    }
    if (count == 0) {
        at_form(form);
        lyra_panic_with_hint(TYPE_HINT, "the type `%s` needs one or more constructors", utstring_body(type->name));
    }
    type->constructors = list_reverse(gc, type->constructors);
    gc_root_restore(gc, roots);
    srcpos_current = saved;
    return type;
}

// ---- Defining it ----------------------------------------------------------------

void panic_type_not_top_level(Value *form) {
    at_form(form);
    lyra_panic("type is only allowed at the top level of a file or the REPL, or in a `begin` there, not inside a "
               "function or an expression");
}

Value *perform_type(GC *gc, Closure *closure, Value *form) {
    size_t roots = gc_root_depth(gc);
    GC_ROOT(gc, closure);
    GC_ROOT(gc, form);
    // A file's types were read before it ran (module_declare_file)
    RecordType *type = module_declared_type(gc, closure, form);
    GC_ROOT(gc, type);
    if (type == NULL) {
        type = read_type_form(gc, form, module_file_id(gc, closure));
        module_keep_type(gc, closure, type);
    }
    module_note_type(gc, closure, list_index(form, 1));
    // All or nothing, like an import
    for (Value *c = type->constructors; !is_nil(c); c = list_tail(c)) {
        module_note_definition(gc, closure, constructor_variant(list_head(c))->name);
    }
    for (Value *c = type->constructors; !is_nil(c); c = list_tail(c)) {
        set_var(gc, closure, constructor_variant(list_head(c))->name->data.as_symbol, list_head(c));
    }
    gc_root_restore(gc, roots);
    return NIL;
}

Value *intrinsic_type(GC *gc, Closure *closure, Value *args) {
    (void)gc;
    (void)closure;
    (void)args;
    panic_type_not_top_level(NIL);  // the expander reports it first
}
