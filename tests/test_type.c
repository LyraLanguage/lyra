// Types a program defines with `type` (#409): src/builtins/intrinsics_type.c,
// src/builtins/intrinsics_record.c and src/types/record.c.
//
// Covers constructors and their arity; reading a field with `get`, copying
// with `assoc`; what `=`, dict keys, set members, `<` and printing do with and
// without each `deriving` name, at the top and nested in lists, dicts and other
// types; every malformed `type` form, with its position; where a `type` may be
// written; that a file's constructors are known in all of it, also in a
// top-level `begin` and from a macro; type identity across modules, evaluation
// contexts and redefinitions; and exporting. Values nested deeper than the stack are
// compared, hashed, ordered, printed and collected, and one test makes many
// values while the GC runs.
//
// `match` on constructors isn't here.
//
// Module files are written into the working directory and removed afterwards.
#include <check.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "builtins/intrinsics_record.h"
#include "builtins/module.h"
#include "doc/doc.h"
#include "eval/body.h"
#include "eval/closure.h"
#include "eval/eval.h"
#include "gc/gc.h"
#include "panic/panic.h"
#include "reader/parser.h"
#include "stack_sweep.h"
#include "test_support.h"
#include "types/int.h"
#include "types/list.h"
#include "types/record.h"
#include "types/repr.h"
#include "types/symbol.h"
#include "types/value.h"
#include "types/value_hash.h"

typedef struct Interp {
    GC gc;
    Closure *global;
} Interp;

static void interp_init(Interp *in) {
    gc_init(&in->gc);
    in->global = module_new_program(&in->gc);
    GC_ROOT(&in->gc, in->global);
}

static void interp_free(Interp *in) {
    gc_free_all(&in->gc);
}

static Value *read_forms(Interp *in, const char *src) {
    ParseSource ps;
    parse_source_init(&ps, src, strlen(src));
    Value *forms = NIL;
    size_t roots = gc_root_depth(&in->gc);
    GC_ROOT(&in->gc, forms);
    for (;;) {
        ParseStatus status;
        Value *form = parse_next(&in->gc, &ps, &status, false);
        if (status != PARSE_OK) break;
        forms = gc_alloc_cons_value(&in->gc, form, forms);
    }
    gc_root_restore(&in->gc, roots);
    return list_reverse(&in->gc, forms);
}

// Run `src` and return the last value's repr, or the panic's message with
// `*panicked` set. With `as_file`, its forms are a file's: declared before the
// first one runs, as main.c does.
static const char *eval_all(Interp *in, const char *src, bool as_file, bool *panicked) {
    static char out[2048];
    Value *forms = NIL, *result = NIL;
    size_t roots = gc_root_depth(&in->gc);
    GC_ROOT(&in->gc, forms);
    GC_ROOT(&in->gc, result);
    PanicHandler handler;
    panic_push(&handler, &in->gc);
    if (setjmp(handler.env) == 0) {
        forms = read_forms(in, src);
        if (as_file) {
            forms = module_hoist_imports(&in->gc, in->global, forms);
            module_track_definitions(&in->gc, in->global);
            module_declare_file(&in->gc, in->global, forms);
        }
        for (; !is_nil(forms); forms = list_tail(forms)) {
            result = eval_top_level(&in->gc, in->global, list_head(forms));
        }
        snprintf(out, sizeof out, "%s", utstring_body(repr(&in->gc, result)));
        panic_pop(&handler);
        *panicked = false;
    } else {
        snprintf(out, sizeof out, "%s", panic_message());
        *panicked = true;
    }
    gc_root_restore(&in->gc, roots);
    return out;
}

static void assert_repr(Interp *in, const char *src, const char *expected) {
    bool panicked;
    const char *got = eval_all(in, src, false, &panicked);
    ck_assert_msg(!panicked, "%s panicked: %s", src, got);
    ck_assert_msg(strcmp(got, expected) == 0, "%s gave %s, expected %s", src, got, expected);
}

static void assert_panics(Interp *in, const char *src, const char *message) {
    bool panicked;
    const char *got = eval_all(in, src, false, &panicked);
    ck_assert_msg(panicked, "expected a panic from %s, got %s", src, got);
    ck_assert_msg(strcmp(got, message) == 0, "%s panicked with \"%s\", expected \"%s\"", src, got, message);
}

static void assert_file_repr(const char *src, const char *expected) {
    Interp in;
    interp_init(&in);
    bool panicked;
    const char *got = eval_all(&in, src, true, &panicked);
    ck_assert_msg(!panicked, "%s panicked: %s", src, got);
    ck_assert_msg(strcmp(got, expected) == 0, "%s gave %s, expected %s", src, got, expected);
    interp_free(&in);
}

static void assert_file_panics(const char *src, const char *message, const char *location) {
    Interp in;
    interp_init(&in);
    bool panicked;
    const char *got = eval_all(&in, src, true, &panicked);
    ck_assert_msg(panicked, "expected a panic from %s, got %s", src, got);
    ck_assert_msg(strcmp(got, message) == 0, "%s panicked with \"%s\", expected \"%s\"", src, got, message);
    if (location != NULL) ck_assert_str_eq(panic_location(), location);
    interp_free(&in);
}

// Defined in every test that calls it: one type with everything, one with
// nothing, and one for each clause that matters by itself.
static void define_types(Interp *in) {
    assert_repr(in,
                "(type Shape (Circle (radius Float)) (Rect (width Float) height) (Unit) (deriving Eq Hash Repr Order))"
                "(type Plain (Plain x y))"
                "(type OnlyRepr (OnlyRepr x) (deriving Repr))"
                "(type OnlyEq (OnlyEq x) (deriving Eq))"
                "(type Money (Money cents) (deriving Eq Hash Repr))",
                "()");
}

// ---- Values -------------------------------------------------------------------

START_TEST(test_constructors) {
    Interp in;
    interp_init(&in);
    define_types(&in);
    assert_repr(&in, "(Rect 1 2)", "(Rect 1 2)");
    assert_repr(&in, "(Unit)", "(Unit)");
    assert_repr(&in, "Rect", "<function>");
    assert_repr(&in, "(is-function Rect)", "true");
    assert_repr(&in, "(map Circle '(1 2))", "((Circle 1) (Circle 2))");
    assert_repr(&in, "(apply Rect '(1 2))", "(Rect 1 2)");
    assert_repr(&in, "(let ((xs '(1 2))) (Rect *xs))", "(Rect 1 2)");
    assert_repr(&in, "(define R Rect) (R 1 2)", "(Rect 1 2)");
    assert_panics(&in, "(Rect 1)", "Rect expects 2 arguments (width height), but got 1");
    assert_panics(&in, "(Rect 1 2 3)", "Rect expects 2 arguments (width height), but got 3");
    assert_panics(&in, "(Circle)", "Circle expects 1 argument (radius), but got 0");
    assert_panics(&in, "(Unit 1)", "Unit expects no arguments, but got 1");
    interp_free(&in);
}
END_TEST

START_TEST(test_fields) {
    Interp in;
    interp_init(&in);
    define_types(&in);
    assert_repr(&in, "(get (Rect 1 2) 'width)", "1");
    assert_repr(&in, "(get (Rect 1 2) 'height)", "2");
    assert_repr(&in, "(get (Plain 1 2) 'y)", "2");
    // An updated copy; the original is unchanged
    assert_repr(&in, "(define r (Rect 1 2)) (list (assoc r 'width 10) (assoc r 'height 20) r)",
                "((Rect 10 2) (Rect 1 20) (Rect 1 2))");
    assert_repr(&in, "(get (assoc (Plain 1 2) 'x 7) 'x)", "7");
    const char *no_field = "`Rect` has no field `radius` (it has `width`, `height`)";
    char message[200];
    snprintf(message, sizeof message, "get: %s", no_field);
    assert_panics(&in, "(get (Rect 1 2) 'radius)", message);
    snprintf(message, sizeof message, "assoc: %s", no_field);
    assert_panics(&in, "(assoc (Rect 1 2) 'radius 3)", message);
    assert_panics(&in, "(get (Unit) 'x)", "get: `Unit` has no field `x` (it has no fields)");
    assert_panics(&in, "(get (Rect 1 2) 0)", "get expects the name of a field of `Rect`, a symbol, but got 0");
    assert_panics(&in, "(get (Rect 1 2) 'width 5)",
                  "get takes a default only for a dict: a `Shape` has the fields its type declares, and no others");
    // A record is no dict
    assert_panics(&in, "(dissoc (Rect 1 2) 'width)", "dissoc expects a dict, but got (Rect 1 2)");
    assert_panics(&in, "(keys (Plain 1 2))", "keys expects a dict, but got <Plain>");
    assert_repr(&in, "(is-dict (Rect 1 2))", "false");
    // Fields may have names nothing can bind as a variable
    assert_repr(&in, "(type Token (Token type if)) (get (Token 'word 3) 'type)", "word");
    interp_free(&in);
}
END_TEST

START_TEST(test_equality) {
    Interp in;
    interp_init(&in);
    define_types(&in);
    assert_repr(&in, "(= (Rect 1 2) (Rect 1 2))", "true");
    assert_repr(&in, "(= (Rect 1 2) (Rect 1 3))", "false");
    assert_repr(&in, "(= (Rect 1 2) (Rect 0 2))", "false");
    assert_repr(&in, "(= (Unit) (Unit))", "true");
    assert_repr(&in, "(= (Unit) (Circle 1))", "false");
    assert_repr(&in, "(= (Rect '(1 (a)) \"s\") (Rect '(1 (a)) \"s\"))", "true");
    // One field, and still not what it holds (#24 Q2)
    assert_repr(&in, "(list (= (Money 3) 3) (= 3 (Money 3)) (= (Money 3) (Money 3)))", "(false false true)");
    // Another type is never equal, whatever either derives
    assert_repr(&in, "(list (= (Plain 1 2) 1) (= (Plain 1 2) (Rect 1 2)) (= (Plain 1 2) (OnlyRepr 1)))",
                "(false false false)");
    const char *no_eq = "two `Plain` values can't be compared, since their type doesn't derive `Eq`: "
                        "add `(deriving Eq)` to the end of its `type` form";
    assert_panics(&in, "(= (Plain 1 2) (Plain 1 2))", no_eq);
    assert_panics(&in, "(let ((p (Plain 1 2))) (= p p))", no_eq);
    assert_panics(&in, "(= (list 1 (Plain 1 2)) (list 1 (Plain 1 2)))", no_eq);
    assert_panics(&in, "(= (Rect (Plain 1 2) 0) (Rect (Plain 1 2) 0))", no_eq);
    assert_panics(&in, "(= (OnlyRepr 1) (OnlyRepr 1))",
                  "two `OnlyRepr` values can't be compared, since their type doesn't derive `Eq`: "
                  "add `Eq` to its `deriving` clause");
    // `match` uses the same equality
    assert_repr(&in, "(define u (Unit)) (match (Unit) (,u 'same) (_ 'other))", "same");
    interp_free(&in);
}
END_TEST

START_TEST(test_dict_keys) {
    Interp in;
    interp_init(&in);
    define_types(&in);
    assert_repr(&in, "(get (dict ((Rect 1 2) 'a) ((Unit) 'b)) (Rect 1 2))", "a");
    assert_repr(&in, "(get (dict ((Rect 1 2) 'a) ((Unit) 'b)) (Unit))", "b");
    assert_repr(&in, "(count (set (Rect 1 2) (Rect 1 2) (Rect 2 1) (Unit) (Circle 1)))", "4");
    assert_repr(&in, "(contains (set (list (Money 3))) (list (Money 3)))", "true");
    assert_repr(&in, "(contains (set 3) (Money 3))", "false");
    // Equal values hash alike whatever their fields' spelling of zero
    assert_repr(&in, "(contains (set (Circle 0.0)) (Circle -0.0))", "true");
    assert_panics(&in, "(dict ((Plain 1 2) 'a))",
                  "dict: a `Plain` can't be a dict key, since its type doesn't derive `Hash`: "
                  "add `(deriving Eq Hash)` to the end of its `type` form");
    assert_panics(&in, "(set (OnlyEq 1))",
                  "set: a `OnlyEq` can't be a set member, since its type doesn't derive `Hash`: "
                  "add `Hash` to its `deriving` clause");
    assert_panics(&in, "(get (dict) (OnlyRepr 1))",
                  "get: a `OnlyRepr` can't be a dict key, since its type doesn't derive `Hash`: "
                  "add `Eq Hash` to its `deriving` clause");
    assert_panics(&in, "(set (Rect 1 (Plain 1 2)))",
                  "set: (Rect 1 <Plain>) can't be a set member, since it contains a `Plain`, whose type doesn't "
                  "derive `Hash`: add `(deriving Eq Hash)` to the end of its `type` form");
    assert_panics(&in, "(set (Circle print))",
                  "set: a set member must have total equality, but (Circle <intrinsic>) contains a function, <intrinsic>");
    // As a value it needs neither
    assert_repr(&in, "(get (get (assoc (dict) 'p (Plain 1 2)) 'p) 'x)", "1");
    interp_free(&in);
}
END_TEST

START_TEST(test_printing) {
    Interp in;
    interp_init(&in);
    define_types(&in);
    // Fields print as expressions, so the text evaluates to an equal value
    const char *values[] = {"(Rect 'a '(1 b))", "(Rect \"s\" ())", "(Rect (dict ('k 1)) (Circle 1.5))",
                            "(Rect (Rect 1 (Unit)) (Money true))",
                            "(Rect (list (Circle 1) 'a) '(a (b)))", "(Circle (list '(x) (list (Circle 'y)) ()))",
                            "(dict ('shapes (list (Unit) (Circle (list (Unit))))))"};
    for (size_t i = 0; i < sizeof values / sizeof values[0]; i++) {
        assert_repr(&in, values[i], values[i]);
        char src[200];
        snprintf(src, sizeof src, "(let ((v %s)) (= v (%%eval-string (repr v))))", values[i]);
        assert_repr(&in, src, "true");
    }
    assert_repr(&in, "(list (Plain 1 2) (OnlyEq 1) (OnlyRepr (Plain 1 2)))", "(<Plain> <OnlyEq> (OnlyRepr <Plain>))");
    assert_repr(&in, "(string (Rect \"a\" 'b) (Plain 1 2))", "\"(Rect \\\"a\\\" 'b)<Plain>\"");
    // A list of values prints as data, unless it is part of a value
    assert_repr(&in, "(list (Circle (list (Unit))) (list 'a (Unit)))", "((Circle (list (Unit))) (a (Unit)))");
    assert_repr(&in, "(Circle (list (Plain 1 2)))", "(Circle (list <Plain>))");
    // Without Repr it is the type's name that prints, whatever the constructor
    assert_repr(&in, "(type Two (A) (B)) (list (A) (B))", "(<Two> <Two>)");
    // Names the reader needs escaped, and one that `<...>` alone wouldn't make unreadable
    assert_repr(&in, "(type Odd (@\"a b\" x) (deriving Repr)) (@\"a b\" 1)", "(@\"a b\" 1)");
    assert_repr(&in, "(type +odd (Plus)) (Plus)", "<type +odd>");
    interp_free(&in);
}
END_TEST

START_TEST(test_order) {
    Interp in;
    interp_init(&in);
    define_types(&in);
    // By constructor, as the type lists them, then by field
    assert_repr(&in, "(list (< (Circle 9) (Rect 0 0)) (< (Rect 0 0) (Unit)) (< (Unit) (Circle 9)))", "(true true false)");
    assert_repr(&in, "(list (< (Rect 1 9) (Rect 2 0)) (< (Rect 1 1) (Rect 1 2)) (< (Rect 1 2) (Rect 1 2)))",
                "(true true false)");
    assert_repr(&in, "(list (<= (Unit) (Unit)) (> (Unit) (Unit)) (>= (Unit) (Unit)) (> (Rect 2 0) (Rect 1 9)))",
                "(true false true true)");
    assert_repr(&in, "(list (< (Rect \"a\" 1.5) (Rect \"b\" 0.5)) (< (Rect \"a\" 0.5) (Rect \"a\" 1.5))"
                     " (< (Circle (Circle 1)) (Circle (Circle 2))))", "(true true true)");
    // -0.0 and 0.0 are equal, so neither is less
    assert_repr(&in, "(list (< (Circle -0.0) (Circle 0.0)) (<= (Circle 0.0) (Circle -0.0)))", "(false true)");
    assert_panics(&in, "(< (Plain 1 2) (Plain 1 3))",
                  "< cannot compare two `Plain` values, since their type doesn't derive `Order`: "
                  "add `(deriving Eq Order)` to the end of its `type` form");
    assert_panics(&in, "(>= (Money 1) (Money 3))",
                  ">= cannot compare two `Money` values, since their type doesn't derive `Order`: "
                  "add `Order` to its `deriving` clause");
    assert_panics(&in, "(< (Circle 1) (Plain 1 3))",
                  "< cannot compare (Circle 1) and <Plain>: they are of different types");
    assert_panics(&in, "(< (Circle 1) (Circle 1.0))", "< cannot compare 1 and 1.0: mixed int and float");
    assert_panics(&in, "(< (Circle 1) (Circle \"a\"))", "< cannot compare 1 and \"a\": they are of different types");
    assert_panics(&in, "(< (Circle '(1)) (Circle '(2)))",
                  "< cannot compare (1) and (2): only numbers, strings and values of a type that derives `Order` "
                  "have an order");
    assert_panics(&in, "(< (Circle 1) 2)",
                  "< expects two numbers, two strings or two values of one type, but got (Circle 1) and 2");
    interp_free(&in);
}
END_TEST

// ---- The form -----------------------------------------------------------------

START_TEST(test_malformed) {
    // Reported before the file runs, at the part that is wrong
    static const struct {
        const char *form, *message, *location;
    } cases[] = {
        {"(type)", "type expects a name and one or more constructors, as in (type Point (Point x y))", "  at line 2, column 1"},
        {"(type P)", "the type `P` has no constructors: give it one or more, as in (type Point (Point x y))", "  at line 2, column 1"},
        {"(type P (deriving Eq))", "the type `P` has no constructors: give it one or more, as in (type Point (Point x y))",
         "  at line 2, column 1"},
        {"(type (P a) (P))", "type expects a symbol as a type's name, but got (P a)", "  at line 2, column 7"},
        {"(type _ (P))", "a type can't be called `_`: it is a throwaway and cannot be read", "  at line 2, column 7"},
        {"(type if (P))", "`if` is a special form and can't be bound", "  at line 2, column 7"},
        {"(type true (P))", "`true` is a literal and can't be bound", NULL},
        {"(type P None)", "a constructor is written as a list, even one with no fields: (None)", "  at line 2, column 9"},
        {"(type P 5)", "type expects each constructor as a list of its name and its fields, as in (type Point (Point x y)), but got 5", NULL},
        {"(type P ())", "type expects each constructor as a list of its name and its fields, as in (type Point (Point x y)), but got ()", NULL},
        {"(type P *xs)", "type expects each constructor as a list of its name and its fields, as in (type Point (Point x y)), but got (%spread xs)", NULL},
        {"(type P ((A) x))", "type expects a symbol as a constructor's name, but got (A)", "  at line 2, column 10"},
        {"(type P (type))", "`type` is a special form and can't be bound", "  at line 2, column 10"},
        {"(type P 'x)", "`quote` is a special form and can't be bound", NULL},
        {"(type P (_))", "a constructor can't be called `_`: it is a throwaway and cannot be read", NULL},
        {"(type P (nil))", "`nil` is a literal and can't be bound", NULL},
        {"(type P (A) (B) (A x))", "the type `P` has two constructors called `A`", "  at line 2, column 18"},
        {"(type P (A x (x Int)))", "the constructor `A` has two fields called `x`", "  at line 2, column 15"},
        {"(type P (A _))", "a field can't be called `_`: it is a throwaway and cannot be read", NULL},
        {"(type P (A 1))", "a field is a name or a pair (name Type), but got 1", NULL},
        {"(type P (A (x)))", "a field is a name or a pair (name Type), but got (x)", "  at line 2, column 12"},
        {"(type P (A (x Int 3)))", "a field is a name or a pair (name Type), but got (x Int 3)", NULL},
        {"(type P (A ((x) Int)))", "a field is a name or a pair (name Type), but got ((x) Int)", NULL},
        {"(type P (A *xs))", "a field is a name or a pair (name Type), but got (%spread xs)", NULL},
        {"(type P (A 'x))", "a field is a name or a pair (name Type), but got (quote x)", NULL},
        {"(type P (A true))", "`true` is a literal and can't be bound", NULL},
        {"(type P (A) (deriving))", "deriving expects one or more of Eq, Hash, Repr and Order, but got (deriving)",
         "  at line 2, column 13"},
        {"(type P (A) (deriving Eq Show))", "deriving expects one or more of Eq, Hash, Repr and Order, but got Show",
         "  at line 2, column 26"},
        {"(type P (A) (deriving Eq Eq))", "deriving lists `Eq` twice", "  at line 2, column 26"},
        {"(type P (A) (deriving Hash))", "a type that derives `Hash` must derive `Eq` too, since a dict compares keys with `=`",
         "  at line 2, column 13"},
        {"(type P (A) (deriving Repr Order))", "a type that derives `Order` must derive `Eq` too, since `<=` includes `=`", NULL},
        {"(type P (A) deriving Eq Repr)",
         "what a type derives is written as (deriving Eq Repr), in parentheses at the end of the `type` form",
         "  at line 2, column 13"},
        {"(type P (A) deriving)",
         "what a type derives is written as (deriving Eq), in parentheses at the end of the `type` form", NULL},
        {"(type P (A) (derive Eq Hash))",
         "what a type derives is written as (deriving Eq Hash), in parentheses at the end of the `type` form",
         "  at line 2, column 13"},
        {"(type P (A) (Deriving Eq))",
         "what a type derives is written as (deriving Eq), in parentheses at the end of the `type` form", NULL},
        {"(type P (deriving Eq) (A))", "the `deriving` clause of a type must come last", "  at line 2, column 9"},
        {"(type P (A) (deriving Eq) (deriving Hash))", "the `deriving` clause of a type must come last", NULL},
    };
    for (size_t i = 0; i < sizeof cases / sizeof cases[0]; i++) {
        char src[200];
        snprintf(src, sizeof src, "(panic \"ran\")\n%s", cases[i].form);
        assert_file_panics(src, cases[i].message, cases[i].location);
    }
}
END_TEST

START_TEST(test_a_types_name_is_undefined) {
    // The message says what the name is, in a file, a function and at the REPL
    assert_file_panics("(type Point (x y)) (Point 1 2)",
                       "undefined variable used as function/macro: `Point` (it is a type, whose constructor is `x`)", NULL);
    assert_file_panics("(define f (lambda () (list Shape))) (type Shape (Circle r) (Unit)) (f)",
                       "undefined variable: `Shape` (it is a type, whose constructors are `Circle`, `Unit`)", NULL);
    assert_file_panics("(Point 1 2)", "undefined variable used as function/macro: `Point`", NULL);
    Interp in;
    interp_init(&in);
    assert_panics(&in, "(type T (A)) (type T (B) (C)) T", "undefined variable: `T` (it is a type, whose constructors are `B`, `C`)");
    // Constructors may start with "deriv", unless all their fields are names to derive
    assert_repr(&in, "(type D (derivative of) (derive) (deriv Eq x)) (get (derivative 1) 'of)", "1");
    interp_free(&in);
}
END_TEST

START_TEST(test_field_types_are_kept) {
    // Any form is a type, and it stays where the type can find it
    Interp in;
    interp_init(&in);
    assert_repr(&in, "(type T (A (x (List (Option Int))) (y 'odd) (z 5)) (deriving Repr)) (A 1 2 3)", "(A 1 2 3)");
    UT_string *key = gc_alloc_string(&in.gc);
    utstring_printf(key, "A");
    Variant *variant = constructor_variant(get_var(in.global, key));
    ck_assert_ptr_nonnull(variant);
    ck_assert_str_eq(utstring_body(repr(&in.gc, variant->type->form)),
                     "(type T (A (x (List (Option Int))) (y (quote odd)) (z 5)) (deriving Repr))");
    interp_free(&in);
}
END_TEST

START_TEST(test_only_at_top_level) {
    const char *message = "type is only allowed at the top level of a file or the REPL, or in a `begin` there, not "
                          "inside a function or an expression";
    // Errors when expanded: none of these runs
    assert_file_panics("(lambda () (type P (A)))", message, "  at line 1, column 12");
    assert_file_panics("(lambda () (begin (type P (A))) 1)", message, NULL);
    assert_file_panics("(lambda (x) (if x (type P (A)) 1))", message, NULL);
    assert_file_panics("(define x (type P (A)))", message, NULL);
    assert_file_panics("(define type 1)", "`type` is a special form and can't be bound", NULL);
    assert_file_repr("'(type P (A))", "(type P (A))");
}
END_TEST

// ---- Files and modules ----------------------------------------------------------

START_TEST(test_constructors_cover_the_file) {
    assert_file_repr("(define make (lambda () (A 1))) (type T (A x) (deriving Repr)) (make)", "(A 1)");
    assert_file_repr("(define make (lambda () (list 1))) (begin (type T (list x) (deriving Repr))) (make)", "(list 1)");
    assert_file_panics("(define a (A 1)) (type T (A x))", "`A` is used before its definition", NULL);
    assert_file_panics("(define a (list 1)) (type T (list x))",
                       "`list` is used before its definition: a definition in a file covers the whole file, so the "
                       "built-in one isn't visible here", NULL);
    // From a macro they are known once the call is expanded
    const char *macro = "(define-macro mk (lambda (n) `(type ,n (,n v) (deriving Repr))))";
    char src[300];
    snprintf(src, sizeof src, "%s (define make (lambda () (A 1))) (mk A) (make)", macro);
    assert_file_repr(src, "(A 1)");
    snprintf(src, sizeof src, "%s (define f (lambda () (list 1))) (mk list)", macro);
    assert_file_panics(src, "`list` is defined by a macro here, but code above already uses the built-in one (first at "
                            "line 1, column 88): move this definition above it", NULL);
}
END_TEST

START_TEST(test_defined_once_per_file) {
    assert_file_panics("(type T (A)) (type T (B))",
                       "the type `T` is defined twice at the top level (first at line 1, column 7); only the REPL allows "
                       "redefinition", "  at line 1, column 20");
    assert_file_panics("(type T (A)) (type U (A))",
                       "`A` is defined twice at the top level (first at line 1, column 10); only the REPL allows "
                       "redefinition", "  at line 1, column 23");
    assert_file_panics("(define A 1) (type U (A))",
                       "`A` is defined twice at the top level (first at line 1, column 9); only the REPL allows "
                       "redefinition", NULL);
    // A type's name is no variable: it clashes only with another type's
    assert_file_repr("(type T (U x) (deriving Repr)) (type U (T x) (deriving Repr)) (T (U 1))", "(T (U 1))");
    assert_file_repr("(type T (A)) (define T 5) T", "5");
}
END_TEST

START_TEST(test_redefinition_makes_a_new_type) {
    Interp in;
    interp_init(&in);
    assert_repr(&in, "(type T (A x) (deriving Eq Repr)) (define old (A 1)) (type T (A x) (deriving Eq Repr)) (= old (A 1))",
                "false");
    // A malformed one defines nothing
    assert_panics(&in, "(type T (B) (C) (C))", "the type `T` has two constructors called `C`");
    assert_panics(&in, "B", "undefined variable: `B`");
    interp_free(&in);
}
END_TEST

static void write_file(const char *path, const char *contents) {
    FILE *file = fopen(path, "wb");
    ck_assert_msg(file != NULL, "could not create %s", path);
    fputs(contents, file);
    fclose(file);
}

START_TEST(test_modules) {
    write_file("typet_shape.lyra", "(export Circle area make-secret Shape-like) (type Shape (Circle r) (Secret s) (deriving Eq Hash Repr))"
                                   "(fn area (c) (* 3 (get c 'r))) (fn make-secret (s) (Secret s)) (define Shape-like Circle)");
    write_file("typet_other.lyra", "(export Shape make) (type Shape (Shape) (Circle r) (Secret s) (deriving Eq Hash Repr)) (define make Circle)");
    write_file("typet_name.lyra", "(export T A) (type T (A))");
    Interp in;
    interp_init(&in);
    assert_repr(&in, "(import \"typet_shape.lyra\" (Circle area make-secret)) (area (Circle 2))", "6");
    assert_repr(&in, "(make-secret 1)", "(Secret 1)");
    assert_panics(&in, "(import \"typet_shape.lyra\" (Secret))",
                  "import: \"typet_shape.lyra\" does not export `Secret` (it is defined there but not exported)");
    // Same names, another module: another type
    assert_repr(&in, "(import \"typet_other.lyra\" (make)) (list (make 1) (= (make 1) (Circle 1)))", "((Circle 1) false)");
    // A context loads its own copy of the module, and the types are the same
    assert_repr(&in,
                "(define env (%make-eval-env)) (%eval '(import \"typet_shape.lyra\" (Circle)) env)"
                "(define theirs (%eval '(Circle 1) env))"
                "(list (= theirs (Circle 1)) (= theirs (Circle 2)) (= theirs (make 1)) (contains (set theirs) (Circle 1)))",
                "(true false false true)");
    // ... unless the file has changed in between
    write_file("typet_shape.lyra", "(export Circle) (type Shape (Circle r extra) (deriving Eq Hash Repr))");
    assert_repr(&in,
                "(define env (%make-eval-env)) (%eval '(import \"typet_shape.lyra\" (Circle)) env)"
                "(= (%eval '(Circle 1 2) env) (Circle 1))", "false");
    // Types without a file are never the same
    assert_repr(&in, "(type T (A) (deriving Eq)) (define env (%make-eval-env)) (%eval '(type T (A) (deriving Eq)) env)"
                     "(= (A) (%eval '(A) env))", "false");
    assert_panics(&in, "(import \"typet_name.lyra\" (A))",
                  "export: `T` is a type, and only its constructors can be exported, not its name");
    interp_free(&in);
    remove("typet_shape.lyra");
    remove("typet_other.lyra");
    remove("typet_name.lyra");
}
END_TEST

START_TEST(test_doc_of_constructor) {
    Interp in;
    interp_init(&in);
    define_types(&in);
    DocEntry entry;
    ck_assert(doc_lookup(in.global, "Rect", &entry));
    ck_assert_int_eq(entry.kind, DOC_FUNCTION);
    ck_assert_str_eq(entry.signature, "(Rect width height)");
    ck_assert_str_eq(entry.doc, "A constructor of the type `Shape`.");
    doc_entry_free(&entry);
    interp_free(&in);
}
END_TEST

// ---- Memory and the stack -------------------------------------------------------

START_TEST(test_values_survive_collections) {
#ifdef LYRA_GC_STRESS
#define MANY "40"
#else
#define MANY "3000"
#endif
    // Values held only by other values, by a dict and by copies, while more
    // are made and dropped
    Interp in;
    interp_init(&in);
    assert_repr(&in,
                "(type L (Cons head tail) (Nil) (deriving Eq Hash Repr))"
                "(fn build (n acc) (if (= n 0) acc (build (- n 1) (Cons (list n) (assoc (Cons 0 acc) 'head (string n))))))"
                "(fn size (l n) (if (= l (Nil)) n (size (get l 'tail) (+ n 1))))"
                "(define a (build " MANY " (Nil))) (define b (build " MANY " (Nil)))"
                "(list (= (size a 0) (* 2 " MANY ")) (= a b) (get (dict (a 'found)) b))",
                "(true true found)");
    ck_assert_uint_gt(in.gc.collections, 0);
    interp_free(&in);
}
END_TEST

typedef struct DeepCase {
    GC *gc;
    Value *a, *b;
    bool equal, hashable, same_hash;
    int order;
    size_t printed;
} DeepCase;

static void visit_deep(void *arg) {
    DeepCase *c = arg;
    c->equal = values_equal(c->a, c->b);
    c->hashable = value_unhashable_part(c->a) == NULL;
    c->same_hash = value_hash(c->a) == value_hash(c->b);
    c->order = record_order(c->gc, "<", c->a, c->b);
    c->printed = utstring_len(repr(c->gc, c->a));
    gc_collect(c->gc, NULL);
}

// `(N 0 (N 0 ... (N 0 1)))`, or the same the other way round.
static Value *nest(GC *gc, Variant *variant, int depth, bool in_last_field) {
    Value *chain = make_int(gc, 1);
    Value *args = NIL;
    size_t roots = gc_root_depth(gc);
    GC_ROOT(gc, chain);
    GC_ROOT(gc, args);
    for (int i = 0; i < depth; i++) {
        Value *zero = make_int(gc, 0);
        args = list_append(gc, in_last_field ? chain : zero, NIL);
        args = list_append(gc, in_last_field ? make_int(gc, 0) : chain, args);
        chain = make_record(gc, variant, args);
    }
    gc_root_restore(gc, roots);
    return chain;
}

START_TEST(test_deeper_than_the_stack) {
    // A chain nested in the last field, as a list type's is, takes no C stack:
    // it is compared, hashed, ordered, printed and collected in less than one
    // minimal frame each. Nested in another field it runs out, with a panic.
    Interp in;
    interp_init(&in);
    assert_repr(&in, "(type N (N a b) (deriving Eq Hash Repr Order))", "()");
    UT_string *key = gc_alloc_string(&in.gc);
    utstring_printf(key, "N");
    Variant *variant = constructor_variant(get_var(in.global, key));
    int depth = 2 * TEST_STACK_BUDGET / TEST_MIN_FRAME_BYTES;
#ifdef LYRA_GC_STRESS
    gc_set_auto_collect(&in.gc, false);  // each of the thousands of values would collect
#endif
    DeepCase c = {.gc = &in.gc};
    GC_ROOT(&in.gc, c.a);
    GC_ROOT(&in.gc, c.b);
    c.a = nest(&in.gc, variant, depth, true);
    c.b = nest(&in.gc, variant, depth, true);
    ck_assert(!overflows_stack_budget(&in.gc, TEST_STACK_BUDGET, visit_deep, &c));
    ck_assert(c.equal);
    ck_assert(c.hashable);
    ck_assert(c.same_hash);
    ck_assert_int_eq(c.order, 0);
    ck_assert_uint_eq(c.printed, (size_t)depth * strlen("(N 0 )") + 1);
    c.a = nest(&in.gc, variant, depth, false);
    c.b = nest(&in.gc, variant, depth, false);
    ck_assert(overflows_stack_budget(&in.gc, TEST_STACK_BUDGET, visit_deep, &c));
    gc_collect(&in.gc, NULL);  // the collector doesn't recurse at all
    interp_free(&in);
}
END_TEST

static Suite *type_suite(void) {
    Suite *s = suite_create("User-defined types");
    TCase *tc = tcase_create("Core");
    tcase_add_test(tc, test_constructors);
    tcase_add_test(tc, test_fields);
    tcase_add_test(tc, test_equality);
    tcase_add_test(tc, test_dict_keys);
    tcase_add_test(tc, test_printing);
    tcase_add_test(tc, test_order);
    tcase_add_test(tc, test_malformed);
    tcase_add_test(tc, test_a_types_name_is_undefined);
    tcase_add_test(tc, test_field_types_are_kept);
    tcase_add_test(tc, test_only_at_top_level);
    tcase_add_test(tc, test_constructors_cover_the_file);
    tcase_add_test(tc, test_defined_once_per_file);
    tcase_add_test(tc, test_redefinition_makes_a_new_type);
    tcase_add_test(tc, test_modules);
    tcase_add_test(tc, test_doc_of_constructor);
    tcase_add_test(tc, test_values_survive_collections);
    tcase_add_test(tc, test_deeper_than_the_stack);
    suite_add_tcase(s, tc);
    return s;
}

int main(int argc, char **argv) {
    SRunner *sr = srunner_create(type_suite());
    int failed = run_test_tier(sr, argc, argv);
    srunner_free(sr);
    return failed == 0 ? EXIT_SUCCESS : EXIT_FAILURE;
}
