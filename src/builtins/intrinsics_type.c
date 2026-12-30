// `type` (#409): reading its form and defining its constructors, and what the
// built-ins `get`, `assoc` and `<` do with a value of such a type. The values
// themselves are in types/record.c. See builtins/README.md, "User-defined types".

#include "builtins/intrinsics_type.h"
#include <string.h>
#include "builtins/intrinsics.h"
#include "builtins/module.h"
#include "eval/body.h"
#include "eval/call.h"
#include "eval/closure.h"
#include "panic/panic.h"
#include "panic/stack_guard.h"
#include "reader/parser.h"
#include "types/list.h"
#include "types/repr.h"
#include "types/srcpos.h"
#include "types/symbol.h"

// ---- Reading the form ---------------------------------------------------------

#define TYPE_USAGE "(type Point (Point x y))"

// Report what follows at `form`, if it has a position.
static void at_form(Value *form) {
    if (form->pos != 0) srcpos_current = srcpos_of(form);
}

static const char *name_text(Value *symbol) {
    return utstring_body(symbol->data.as_symbol);
}

LYRA_NORETURN static void panic_at(GC *gc, Value *form, const char *what) {
    at_form(form);
    lyra_panic("%s, but got %s", what, utstring_body(repr(gc, form)));
}

static bool is_list_form(Value *form) {
    return form->type == TYPE_CONS && !is_nil(form) && !reader_is_spread(form);
}

// Check that `name` can name a type or a constructor, which is `what`.
static void check_defined_name(GC *gc, Value *name, const char *what) {
    char expects[120];
    at_form(name);
    reject_literal_binding(name);
    reject_special_form_binding(name);
    if (name->type != TYPE_SYMBOL) {
        snprintf(expects, sizeof expects, "type expects a symbol as %s's name", what);
        panic_at(gc, name, expects);
    }
    if (is_throwaway_param(name)) lyra_panic("%s can't be called `_`: it is a throwaway and cannot be read", what);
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
    static const char expects[] = "a field is a name or a pair (name Type)";
    Value *name = field;
    if (field->type == TYPE_CONS) {
        // `'x`, `,x` and `*x` read as pairs too
        if (!is_list_form(field) || list_length(field) != 2) panic_at(gc, field, expects);
        name = list_head(field);
        if (symbol_is(name, "quote") || symbol_is(name, "quasiquote") || symbol_is(name, "unquote") ||
            symbol_is(name, "unquote-splicing")) {
            panic_at(gc, field, expects);
        }
    }
    at_form(name);
    reject_literal_binding(name);
    if (name->type != TYPE_SYMBOL) panic_at(gc, field, expects);
    if (is_throwaway_param(name)) lyra_panic("a field can't be called `_`: it is a throwaway and cannot be read");
    return name;
}

// The names of the fields of the constructor clause `clause`, in order.
static Value *read_fields(GC *gc, Value *clause) {
    Value *names = NIL;
    size_t roots = gc_root_depth(gc);
    GC_ROOT(gc, clause);
    GC_ROOT(gc, names);
    for (Value *f = list_tail(clause); !is_nil(f); f = list_tail(f)) {
        Value *name = check_field(gc, list_head(f));
        if (symbols_contain(names, name)) {
            lyra_panic("the constructor `%s` has two fields called `%s`", name_text(list_head(clause)), name_text(name));
        }
        names = gc_alloc_cons_value(gc, name, names);
    }
    gc_root_restore(gc, roots);
    return list_reverse(gc, names);
}

// The Derive flags of the clause `(deriving name ...)`.
static unsigned read_deriving(GC *gc, Value *clause) {
    static const Derive all[] = {DERIVE_EQ, DERIVE_HASH, DERIVE_REPR, DERIVE_ORDER};
    static const char expects[] = "deriving expects one or more of Eq, Hash, Repr and Order";
    unsigned derives = 0;
    if (is_nil(list_tail(clause))) panic_at(gc, clause, expects);
    for (Value *n = list_tail(clause); !is_nil(n); n = list_tail(n)) {
        Value *name = list_head(n);
        unsigned flag = 0;
        for (size_t i = 0; i < sizeof all / sizeof all[0]; i++) {
            if (symbol_is(name, derive_name(all[i]))) flag = all[i];
        }
        if (flag == 0) panic_at(gc, name, expects);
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
    if (!is_list_form(clause)) {
        at_form(clause);
        if (clause->type == TYPE_SYMBOL) {
            lyra_panic("a constructor is written as a list, even one with no fields: (%s)", name_text(clause));
        }
        panic_at(gc, clause, "type expects each constructor as a list of its name and its fields, as in " TYPE_USAGE);
    }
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
    if (is_nil(args)) lyra_panic("type expects a name and one or more constructors, as in " TYPE_USAGE);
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
            add_constructor(gc, type, clause, count++);
        }
    }
    if (count == 0) {
        at_form(form);
        lyra_panic("the type `%s` has no constructors: give it one or more, as in " TYPE_USAGE, utstring_body(type->name));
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
    if (type == NULL) type = read_type_form(gc, form, module_file_id(gc, closure));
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

// ---- Fields ---------------------------------------------------------------------

// The index of the field of `record` that `name` names, for the built-in
// `caller`. Panics if there is none.
static size_t expect_field(GC *gc, const char *caller, Value *record, Value *name) {
    const Variant *variant = record->data.as_record->variant;
    if (name->type != TYPE_SYMBOL) {
        lyra_panic("%s expects the name of a field of `%s`, a symbol, but got %s", caller, name_text(variant->name),
                   utstring_body(repr(gc, name)));
    }
    size_t index;
    if (variant_find_field(variant, name, &index)) return index;
    UT_string *fields = gc_alloc_string(gc);
    for (Value *f = variant->field_names; !is_nil(f); f = list_tail(f)) {
        utstring_printf(fields, "%s`%s`", utstring_len(fields) ? ", " : "it has ", name_text(list_head(f)));
    }
    lyra_panic("%s: `%s` has no field `%s` (%s)", caller, name_text(variant->name), name_text(name),
               utstring_len(fields) ? utstring_body(fields) : "it has no fields");
}

Value *record_get(GC *gc, Value *record, Value *args) {
    Value *name = list_index(args, 1);
    if (list_length(args) == 3) {
        lyra_panic("get takes a default only for a dict: a `%s` has the fields its type declares, and no others",
                   record_type_name(record));
    }
    return record->data.as_record->fields[expect_field(gc, "get", record, name)];
}

Value *record_assoc(GC *gc, Value *record, Value *name, Value *value) {
    return record_with_field(gc, record, expect_field(gc, "assoc", record, name), value);
}

// ---- Order ----------------------------------------------------------------------

LYRA_NORETURN static void panic_no_order(GC *gc, const char *name, Value *a, Value *b, const char *why) {
    GC_ROOT(gc, b);  // the panic drops the roots
    UT_string *a_repr = repr(gc, a);
    GC_ROOT(gc, a_repr);
    UT_string *b_repr = repr(gc, b);
    lyra_panic("%s cannot compare %s and %s: %s", name, utstring_body(a_repr), utstring_body(b_repr), why);
}

int record_order(GC *gc, const char *name, Value *a, Value *b) {
    stack_guard_check();
    for (;;) {
        if (a->type != b->type) {
            bool numbers = (a->type == TYPE_INT || a->type == TYPE_FLOAT) && (b->type == TYPE_INT || b->type == TYPE_FLOAT);
            panic_no_order(gc, name, a, b, numbers ? "mixed int and float" : "they are of different types");
        }
        switch (a->type) {
            case TYPE_INT:
                return (a->data.as_int > b->data.as_int) - (a->data.as_int < b->data.as_int);
            case TYPE_FLOAT:  // never NaN
                return (a->data.as_float > b->data.as_float) - (a->data.as_float < b->data.as_float);
            case TYPE_STRING:
                return string_compare(a, b);
            case TYPE_RECORD:
                break;
            default:
                panic_no_order(gc, name, a, b, "only numbers, strings and values of a type that derives `Order` have an order");
        }
        const Record *ra = a->data.as_record, *rb = b->data.as_record;
        const RecordType *type = ra->variant->type;
        if (!record_types_same(type, rb->variant->type)) panic_no_order(gc, name, a, b, "they are of different types");
        if (!(type->derives & DERIVE_ORDER)) {
            char hint[DERIVE_HINT_SIZE];
            lyra_panic("%s cannot compare two `%s` values, since their type doesn't derive `Order`: %s", name,
                       record_type_name(a), record_derive_hint(type, DERIVE_EQ | DERIVE_ORDER, hint));
        }
        if (ra->variant->index != rb->variant->index) return ra->variant->index < rb->variant->index ? -1 : 1;
        size_t count = ra->variant->field_count;
        if (count == 0) return 0;
        for (size_t i = 0; i + 1 < count; i++) {
            int order = record_order(gc, name, ra->fields[i], rb->fields[i]);
            if (order != 0) return order;
        }
        a = ra->fields[count - 1];  // a chain nested in the last field takes no stack
        b = rb->fields[count - 1];
    }
}
