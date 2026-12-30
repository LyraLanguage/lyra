// What the macro expander returns, seen from C (expand_expression,
// src/eval/body.h): it never changes the form it is given, it shares every
// part it didn't have to change (#355), and it keeps positions. What programs
// see of expansion is in test_eager_expansion.c.
#include <check.h>
#include <stdlib.h>
#include <string.h>
#include "eval/body.h"
#include "eval/closure.h"
#include "reader/parser.h"
#include "builtins/module.h"
#include "gc/gc.h"
#include "types/list.h"
#include "types/repr.h"
#include "types/srcpos.h"
#include "types/value.h"
#include "test_support.h"

// Parse the one form in `src` and expand it as an expression; both results
// are rooted by the caller.
static void expand_one(GC *gc, Closure *global, const char *src, Value **form, Value **expanded) {
    ParseSource ps;
    parse_source_init(&ps, src, strlen(src));
    *form = parse_next(gc, &ps, NULL, false);
    *expanded = expand_expression(gc, global, *form);
}

// What expand_expression returns: the form itself if it has no macro call,
// otherwise a copy that shares every part without one and keeps the
// positions. The form given is unchanged.
START_TEST(test_expansion_shares_what_it_does_not_change)
{
    GC gc;
    gc_init(&gc);
    Closure *global = module_new_program(&gc);
    size_t roots = gc_root_depth(&gc);
    GC_ROOT(&gc, global);
    eval_top_level(&gc, global, parse(&gc, "(define-macro two (lambda () 2))"));
    Value *form = NIL, *expanded = NIL;
    GC_ROOT(&gc, form);
    GC_ROOT(&gc, expanded);
    const char *without_calls[] = {
        "(list 1 (car x) '(two))",
        "((lambda (a *b) (define c 1) (begin (define d 2) (list a b)) c) 1)",
        "(match (f 1) ((a ,(g 2) '(two)) (define c 1) c) (_ 2))",
        "(if (and a (or b c)) (begin 1 2) (dict (1 2) ((f 3) 4)))",
        "`(two ,(f 1) ,@(g 2) `(b ,(two ,(f 3))))",
        "((lambda (two) (two)) list)",
        "x", "()", "5",
    };
    for (size_t i = 0; i < sizeof without_calls / sizeof without_calls[0]; i++) {
        expand_one(&gc, global, without_calls[i], &form, &expanded);
        ck_assert_msg(form == expanded, "%s was copied", without_calls[i]);
    }
    static const struct { const char *src, *expanded; } with_calls[] = {
        {"(list 1 (two) x)", "(list 1 2 x)"},
        {"((two) (two))", "(2 2)"},
        {"(lambda (a) (define b (two)) (begin (two) b) (begin 1))",
         "(lambda (a) (define b 2) (begin 2 b) (begin 1))"},
        {"(match (two) ((a ,(two)) a (two)) (b (two) b) (c c))",
         "(match 2 ((a (unquote 2)) a 2) (b 2 b) (c c))"},
        {"(dict (1 2) ((two) 3) (4 (two)))", "(dict (1 2) (2 3) (4 2))"},
        {"`(a ,(two) ,@(two) `(b ,(c ,(two))))",
         "(quasiquote (a (unquote 2) (unquote-splicing 2) (quasiquote (b (unquote (c (unquote 2)))))))"},
        {"(if (two) (and (two) x) (or x (two)))", "(if 2 (and 2 x) (or x 2))"},
    };
    for (size_t i = 0; i < sizeof with_calls / sizeof with_calls[0]; i++) {
        expand_one(&gc, global, with_calls[i].src, &form, &expanded);
        ck_assert_str_eq(utstring_body(repr(&gc, expanded)), with_calls[i].expanded);
        // The original still reads as it was written
        Value *again = parse(&gc, with_calls[i].src);
        ck_assert_msg(values_equal(form, again), "%s was changed", with_calls[i].src);
    }
    // Copied up to the last change, with the positions, and shared after it
    expand_one(&gc, global, "\n (list (car x)\n (two) y z)", &form, &expanded);
    Value *from = form, *to = expanded;
    for (int i = 0; i < 3; i++, from = list_tail(from), to = list_tail(to)) {
        ck_assert_ptr_ne(from, to);
        ck_assert_uint_ne(srcpos_of(form).pos, 0);
        ck_assert_uint_eq(srcpos_of(from).pos, srcpos_of(to).pos);
        ck_assert(i == 2 || list_head(from) == list_head(to));
    }
    ck_assert_ptr_eq(from, to);
    gc_root_restore(&gc, roots);
    gc_free_all(&gc);
}
END_TEST

static Suite *expander_suite(void) {
    Suite *s = suite_create("Expander");
    TCase *tc = tcase_create("Core");
    tcase_add_test(tc, test_expansion_shares_what_it_does_not_change);
    suite_add_tcase(s, tc);
    return s;
}

int main(int argc, char **argv) {
    SRunner *sr = srunner_create(expander_suite());
    int failed = run_test_tier(sr, argc, argv);
    srunner_free(sr);
    return failed == 0 ? EXIT_SUCCESS : EXIT_FAILURE;
}
