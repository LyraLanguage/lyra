// What a name in a macro's template means (src/eval/names.h, #231, #405): a
// free one means what it means where the template is written, and one the
// template binds or defines is private to that use of the macro.
//
// Covers the cases of the #231 research (each at the REPL and as a file's
// code), nested templates, `quote`, body-level definitions, definitions
// at a top level, `import` and `export` written in a template, printing
// (`expand-macro` and error messages; also that each printed name reads as
// what runs, over all combinations), `=`, numbering, and modules that are
// collected.
#include <check.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#ifdef _WIN32
#include <direct.h>
#define make_dir(path) _mkdir(path)
#define remove_dir(path) _rmdir(path)
#else
#include <sys/stat.h>
#include <unistd.h>
#define make_dir(path) mkdir(path, 0755)
#define remove_dir(path) rmdir(path)
#endif
#include "builtins/module.h"
#include "doc/doc.h"
#include "eval/body.h"
#include "eval/closure.h"
#include "eval/names.h"
#include "gc/gc.h"
#include "panic/panic.h"
#include "reader/parser.h"
#include "types/list.h"
#include "types/repr.h"
#include "types/symbol.h"
#include "types/value.h"
#include "test_support.h"

// ---- The modules the cases import --------------------------------------------

#define DIR "tplt_names"

static const struct { const char *path, *code; } files[] = {
    {DIR "/base.lyra",
     "(export triple swap-args)\n"
     "(define triple (lambda (x) (* 3 x)))\n"
     "(define pair-up (lambda (a b) (list 'pair a b)))\n"
     "(define-macro swap-args (lambda (a b) `(let ((t ,a)) (pair-up ,b t))))\n"},
    {DIR "/chk.lyra",
     "(export my-assert when-ok sq-list my-or use-imp deep count-up def-with-aux inc quoted-list named-list)\n"
     "(import \"base.lyra\" (triple swap-args))\n"
     "(define helper (lambda (x) (list 'helped x)))\n"
     "(define-macro my-assert (lambda (e) `(helper ,e)))\n"
     "(define-macro when-ok (lambda (c b) `(%inner ,c ,b)))\n"
     "(define-macro %inner (lambda (c b) `(if ,c (helper ,b) nil)))\n"
     "(define-macro sq-list (lambda (*xs) `(list ,@(map (lambda (x) `(helper ,x)) xs))))\n"
     "(define-macro my-or (lambda (a b) `(let ((t ,a)) (if t t ,b))))\n"
     "(define-macro use-imp (lambda (x) `(triple ,x)))\n"
     "(define-macro deep (lambda (a b) `(swap-args ,a (helper ,b))))\n"
     "(define-macro count-up (lambda (n) `(let ((t ,n)) (list t (my-or false t)))))\n"
     "(define aux (lambda () 'the-modules))\n"
     "(define-macro def-with-aux (lambda (n)\n"
     "  `(begin (define ,n (lambda () (aux))) (define aux (lambda () 'mine)))))\n"
     "(define-macro inc (lambda (x) `(+ ,x 1)))\n"
     "(define-macro quoted-list (lambda (x) (list 'helper x)))\n"
     "(define-macro named-list (lambda (x) (cons `helper (cons x nil))))\n"},
    {DIR "/gen.lyra",
     "(export gen-call)\n"
     "(define secret (lambda (x) (list 'secret x tag)))\n"
     "(define tag 'gen)\n"
     "(define gen-call (lambda (x) `(secret (list ,x tag))))\n"},
    {DIR "/mk.lyra",
     "(export mk-b)\n(define hid list)\n(define-macro mk-b (lambda (n) `(define-macro ,n (lambda (x) `(hid ,x)))))\n"},
    {DIR "/e.lyra",
     "(export two bind-h)\n(define h 3)\n(define-macro bind-h (lambda (v) `(match ,v (h h))))\n(define-macro two (lambda () `(begin (print h) (let ((h 1)) (print h)))))\n"},
    {DIR "/re.lyra", "(import \"chk.lyra\" (my-assert))\n(export my-assert)\n"},
    {DIR "/hidden.lyra",
     "(define-macro defzz (lambda () `(define zz 1)))\n(defzz)\n(export zz)\n"},
    {DIR "/exports.lyra", "(define-macro ex (lambda () `(begin (define zz 1) (export zz))))\n(ex)\n"},
    {DIR "/shapes.lyra",
     "(export area make-square is-round show-it aux-type)\n"
     "(type Shape (Circle radius) (Square side) (deriving Eq Repr))\n"
     "(define-macro area (lambda (s) `(match ,s ((Circle r) (* 3 (* r r))) ((Square a) (* a a)))))\n"
     "(define-macro make-square (lambda (a) `(Square ,a)))\n"
     "(define-macro is-round (lambda (s) `(match ,s ((Circle _) true))))\n"
     "(define-macro show-it (lambda (s) `(match ,s (Square 1))))\n"
     "(define-macro aux-type (lambda () `Shape))\n"},
    {DIR "/round.lyra",
     "(export Round radius-of)\n(type Ball (Round r) (deriving Eq Repr))\n(define radius-of (lambda (b) (get b 'r)))\n"},
    {DIR "/y.lyra", "(export z)\n(define z 'y-z)\n"},
    {DIR "/a.lyra",
     "(export imp def-ml def-type)\n(define z 'mod-z)\n"
     "(define-macro imp (lambda () `(begin (import \"y.lyra\" (z)) (print z))))\n"
     "(define-macro def-ml (lambda ()\n"
     "  `(begin (define-macro ml (lambda (n v b) (list 'let (list (list n v)) b))) (ml z 1 (print z)))))\n"
     "(define-macro def-type (lambda () `(begin (type z (z z) (deriving Eq)) (match (z 1) ((z y) y)))))\n"},
    {DIR "/not-def.lyra", "(define-macro show (lambda (x) `(helper ,x)))\n(define helper list)\n(show 1)\n"},
};

static void write_files(void) {
    make_dir(DIR);
    for (size_t i = 0; i < sizeof files / sizeof files[0]; i++) {
        FILE *file = fopen(files[i].path, "wb");
        ck_assert_msg(file != NULL, "could not create %s", files[i].path);
        fputs(files[i].code, file);
        fclose(file);
    }
}

static void remove_files(void) {
    for (size_t i = 0; i < sizeof files / sizeof files[0]; i++) remove(files[i].path);
    remove_dir(DIR);
}

// ---- Running a case ------------------------------------------------------------

typedef struct Interp {
    GC gc;
    Closure *global;
} Interp;

static void interp_init(Interp *in) {
    gc_init(&in->gc);
    in->global = module_new_program(&in->gc);
    GC_ROOT(&in->gc, in->global);
}

// Evaluate the forms of `src`, as a file's code or as entered at the REPL,
// and return the last value.
static Value *run_forms(Interp *in, const char *src, bool as_file) {
    ParseSource ps;
    parse_source_init(&ps, src, strlen(src));
    Value *forms = NIL, *result = NIL;
    size_t roots = gc_root_depth(&in->gc);
    GC_ROOT(&in->gc, forms);
    for (;;) {
        ParseStatus status;
        Value *form = parse_next(&in->gc, &ps, &status, false);
        if (status == PARSE_EOF) break;
        ck_assert_msg(status == PARSE_OK, "parse failed: %s", src);
        forms = gc_alloc_cons_value(&in->gc, form, forms);
    }
    forms = list_reverse(&in->gc, forms);
    if (as_file) {
        forms = module_hoist_imports(&in->gc, in->global, forms);
        module_track_definitions(&in->gc, in->global);
        module_declare_file(&in->gc, in->global, forms);
    }
    for (; !is_nil(forms); forms = list_tail(forms)) {
        result = eval_top_level(&in->gc, in->global, list_head(forms));
    }
    gc_root_restore(&in->gc, roots);
    return result;
}

// What `src` gives in `in`: its last value's repr, or "panic: " and the message.
static const char *outcome_in(Interp *in, const char *src, bool as_file) {
    static char text[1200];
    PanicHandler handler;
    panic_push(&handler, &in->gc);
    if (setjmp(handler.env) == 0) {
        Value *value = run_forms(in, src, as_file);
        snprintf(text, sizeof text, "%s", utstring_body(repr(&in->gc, value)));
        panic_pop(&handler);
    } else {
        snprintf(text, sizeof text, "panic: %s", panic_message());
    }
    return text;
}

// The same in a new interpreter
static const char *outcome(const char *src, bool as_file) {
    Interp in;
    interp_init(&in);
    const char *text = outcome_in(&in, src, as_file);
    gc_free_all(&in.gc);
    return text;
}

// The same in a new evaluation context of `in`, which shares its prelude: under
// GC stress, loading that for every program takes too long.
static const char *outcome_in_context(Interp *in, const char *src) {
    char program[4200];
    int n = snprintf(program, sizeof program, "(%%eval '(begin %s) (%%make-eval-env))", src);
    ck_assert_int_lt(n, (int)sizeof program);
    return outcome_in(in, program, false);
}

typedef struct Case {
    const char *src, *expected;
} Case;

static void check_case(const Case *c, bool as_file) {
    const char *got = outcome(c->src, as_file);
    ck_assert_msg(strcmp(got, c->expected) == 0, "%s (%s)\n  gave     %s\n  expected %s", c->src,
                  as_file ? "file" : "REPL", got, c->expected);
}

#define CHECK_CASES(cases)                                          \
    for (size_t i = 0; i < sizeof(cases) / sizeof(cases)[0]; i++) { \
        check_case(&(cases)[i], false);                             \
        check_case(&(cases)[i], true);                              \
    }

#define CHK "(import \"" DIR "/chk.lyra\" "
#define UNBOUND(name) \
    "panic: undefined variable: `" name "`: a name in a macro's template means what it means in the template's file"
#define PRIVATE(name)                                                                                             \
    "panic: undefined variable: `" name "`: what a macro's template defines is private to that use of the macro"

// ---- Free names ----------------------------------------------------------------

START_TEST(test_free_names_mean_what_they_mean_in_the_macros_module)
{
    static const Case cases[] = {
        // A private function, a private macro, one the module imports
        {CHK "(my-assert)) (my-assert 1)", "(helped 1)"},
        {CHK "(when-ok)) (when-ok true 2)", "(helped 2)"},
        {CHK "(use-imp)) (use-imp 5)", "15"},
        // The caller has its own, at the top level or as a local
        {CHK "(my-assert)) (define helper (lambda (x) 'HIJACKED)) (my-assert 1)", "(helped 1)"},
        {CHK "(my-assert)) (let ((helper 5)) (my-assert helper))", "(helped 5)"},
        {CHK "(sq-list)) (let ((list (lambda (*x) 'HIJACKED)) (map 1)) (sq-list 1 2))", "((helped 1) (helped 2))"},
        {CHK "(sq-list)) (define list 1) (define cons 5) (sq-list 1 2)", "((helped 1) (helped 2))"},
        {"(define-macro my-cond (lambda (*cs)\n"
         "  (if (is-nil cs) `(panic \"no clause matched\")\n"
         "    `(if ,(car (car cs)) ,(car (cdr (car cs))) (my-cond ,@(cdr cs))))))\n"
         "(fn f (panic) (my-cond (false 1)))\n"
         "(f (lambda (m) 'HIJACKED))", "panic: no clause matched"},
        {"(define-macro m (lambda (x) `(map car ,x))) (fn f (map car) (m '((1) (2)))) (f 1 2)", "(1 2)"},
        // Three modules, all using `t`
        {CHK "(deep)) (define t 'my-t) (deep t t)", "(pair (helped my-t) my-t)"},
        // A name belongs where its template is written, not where the macro is
        {"(import \"" DIR "/gen.lyra\" (gen-call)) (define tag 'user)\n"
         "(define-macro m (lambda (x) `(list ,(gen-call x) tag))) (m 1)", "((secret (1 gen) gen) user)"},
        {"(import \"" DIR "/re.lyra\" (my-assert)) (my-assert 3)", "(helped 3)"},
        // The macro's own file: a definition further down, or a macro
        {"(define-macro m (lambda () `(later 1))) (define later (lambda (x) (list x))) (m)", "(1)"},
        {"(define-macro a (lambda (x) `(b ,x))) (define-macro b (lambda (x) `(+ ,x 1))) (a 1)", "2"},
        // As an argument, in `dict`, in `match`
        {"(define hid 3) (define-macro d (lambda (v) `(dict ('k (list ,v hid))))) (let ((hid 1)) (get (d hid) 'k))",
         "(1 3)"},
        {"(define-macro kind (lambda (e) `(match ,e (('add a b) (+ a b)) ((x *rest) (list x rest)) (_ 'other))))\n"
         "(let ((list 1) (+ 2)) (cons (kind '(add 1 2)) (cons (kind '(z 1 2)) (cons (kind 4) nil))))",
         "(3 (z (1 2)) other)"},
        {"(define five 5) (define-macro is-five (lambda (e) `(match ,e (,(list 'unquote `five) 'yes) (_ 'no))))\n"
         "(let ((five 6)) (is-five 5))", "yes"},
        // A macro that expands to a name
        {"(define hid 3) (define-macro h (lambda () `hid)) (let ((hid 1)) (list hid (h)))", "(1 3)"},
        // Spreads, in calls and as rest parameters
        {"(define xs '(1 2)) (define-macro m (lambda () `(list *xs 3))) (let ((xs 9)) (m))", "(1 2 3)"},
        {"(define-macro m (lambda () `(lambda (a *xs) (list a xs)))) ((m) 1 2 3)", "(1 (2 3))"},
    };
    CHECK_CASES(cases);
}
END_TEST

START_TEST(test_unbound_template_name_is_an_error_at_expansion)
{
    static const Case cases[] = {
        {"(define-macro m (lambda (x) `(helprr ,x))) (m 1)", UNBOUND("helprr")},
        {"(define-macro m (lambda (x) `(list ,x one))) (m 1)", UNBOUND("one")},
        // The caller's own name doesn't count, and `,'one` asks for it
        {"(define-macro m (lambda (x) `(list ,x one))) (let ((one 1)) (m 1))", UNBOUND("one")},
        {"(define-macro m (lambda (x) `(list ,x ,'one))) (let ((one 1)) (m 2))", "(2 1)"},
        // At expansion: even in code that never runs
        {"(define-macro m (lambda () `helprr)) (define f (lambda () (m)))", UNBOUND("helprr")},
        {"(define-macro m (lambda () `helprr)) (if false (m) 1)", UNBOUND("helprr")},
        // The transformer's own locals aren't there when the expansion runs
        {"(define-macro m (lambda (x) `(+ x 1))) (m 1)", UNBOUND("x")},
        // Not a template, so it is the caller's
        {CHK "(quoted-list)) (quoted-list 1)", "panic: undefined variable: `helper`"},
        {CHK "(quoted-list)) (define helper list) (quoted-list 1)", "(1)"},
        // How to name a private function without a template
        {CHK "(named-list)) (define helper 5) (named-list helper)", "(helped 5)"},
    };
    CHECK_CASES(cases);
}
END_TEST

// Special forms, `_`, spreads and quoted data are written as they are.
START_TEST(test_exempt_names)
{
    static const Case cases[] = {
        {"(define-macro q (lambda (x) `(list 'tag '(p q) (quote ,x)))) (q r)", "(tag (p q) r)"},
        {"(define-macro q (lambda (x) `(list 'tag (quote ,x)))) (= (q r) '(tag r))", "true"},
        // A name passed through two macros is data again once it is quoted
        {"(define-macro q (lambda (x) `(quote ,x))) (define-macro m (lambda () `(q (a (b c))))) (= (m) '(a (b c)))",
         "true"},
        {"(define-macro m (lambda () `(lambda (_ *_) 1))) ((m) 1 2)", "1"},
        {"(define-macro is-let (lambda (f) (= (car f) 'let))) (define-macro ask (lambda () `(is-let (let () 1)))) (ask)",
         "true"},
        // An unquote inside a `quote` is evaluated as code, and what it leads
        // to in an inner template is code too
        {"(define-macro def-q (lambda (n) `(define-macro ,n (lambda (x) `(list ',x 'x)))))\n"
         "(def-q q2) (= (q2 (a b)) '((a b) x))", "true"},
        {"(define-macro m (lambda () `(list '(a `(b ,c))))) (= (m) '((a `(b ,c))))", "true"},
        // `doc` and other names that aren't variables
        {"(define-macro m (lambda () `(quote (define if _)))) (= (m) '(define if _))", "true"},
    };
    CHECK_CASES(cases);
}
END_TEST

// ---- Names a template binds ----------------------------------------------------

START_TEST(test_bound_names_are_private_to_the_use)
{
    static const Case cases[] = {
        {CHK "(my-or)) (let ((t 7)) (my-or false t))", "7"},
        {CHK "(my-or)) (let ((t 7)) (my-or false (my-or false (my-or nil t))))", "7"},
        {CHK "(count-up)) (count-up 4)", "(4 4)"},
        {"(define-macro m (lambda (e) `((lambda (x) (list x ,e)) 1))) (let ((x 2)) (m x))", "(1 2)"},
        {"(define-macro m (lambda (e) `(match 1 (x (list x ,e))))) (let ((x 2)) (m x))", "(1 2)"},
        {"(define-macro m (lambda (e) `(let (((a *b) '(1 2 3))) (list a b ,e)))) (let ((a 7) (b 8)) (m (+ a b)))",
         "(1 (2 3) 15)"},
        {"(define-macro m (lambda (e) `((lambda () (define x 1) (list x ,e))))) (let ((x 2)) (m x))", "(1 2)"},
        // One of the prelude's names, bound by the template
        {"(define-macro m (lambda (x) `((lambda (list) (cons ,x list)) nil))) (m (list 1 2))", "((1 2))"},
        // The caller can't see them...
        {"(define-macro m (lambda (e) `(let ((secret 1)) ,e))) (m secret)", PRIVATE("secret")},
        // ...unless the template says so
        {"(define-macro aif (lambda (c then) `(let ((,'it ,c)) (if ,'it ,then nil)))) (aif (+ 1 2) (* it 10))", "30"},
        // In one template, one name twice is one name
        {"(define-macro m (lambda () `(lambda (x x) 1))) (m)", "panic: parameter list binds `x` more than once"},
        {"(define-macro m (lambda (n) `(lambda (x ,n) (list x ,n)))) ((m x) 1 2)", "(1 2)"},
        // Closures keep theirs, over a recursion through one expansion
        {"(define-macro my-or (lambda (a b) `(let ((t ,a)) (if t t ,b))))\n"
         "(fn f (n t) (if (= n 0) t (my-or false (f (- n 1) (+ t 1))))) (f 5 0)", "5"},
        // `gensym` still does the same
        {"(define-macro m (lambda (a b) (define g (gensym)) `(let ((,g ,a)) (if ,g ,g ,b)))) (m false 3)", "3"},
    };
    CHECK_CASES(cases);
}
END_TEST

START_TEST(test_macro_defining_macros)
{
    static const Case cases[] = {
        {"(define-macro def-adder (lambda (name n) `(define-macro ,name (lambda (x) `(let ((t ,,n)) (+ t ,x))))))\n"
         "(def-adder add5 5) (let ((t 100) (+ 1)) (add5 t))", "105"},
        // Each use of the outer macro defines its own `t`, which the inner
        // macro's template refers to
        {"(define-macro defconst (lambda (name val) `(begin (define t ,val) (define-macro ,name (lambda () `t)))))\n"
         "(defconst foo 42) (defconst bar 37) (let ((t 1)) (list (foo) (bar)))", "(42 37)"},
        {"(define-macro def-id (lambda (name) `(define-macro ,name (lambda (e) `(let ((x ,e)) x)))))\n"
         "(def-id id) (let ((x 3)) (id (id x)))", "3"},
        // A macro that a template defines for itself
        {"(define-macro m (lambda (n) `(begin (define-macro two (lambda (x) `(list ,x ,x))) (define ,n (two 1)))))\n"
         "(m a) (m b) (list a b)", "((1 1) (1 1))"},
        // A function that a macro defines, whose template is only data
        {"(define-macro mk (lambda (n) `(define ,n (lambda (x) `(list ,x foo))))) (mk f)\n"
         "(list (f 1) (= (f 1) '(list 1 foo)))", "((list 1 foo) true)"},
        // ...and the same function, called to build an expansion
        {"(define-macro mk (lambda (n) `(define ,n (lambda (x) `(cons ,x nil))))) (mk f)\n"
         "(define-macro m (lambda () (f 1))) (let ((cons 5)) (m))", "(1)"},
    };
    CHECK_CASES(cases);
}
END_TEST

// ---- Names a template defines ---------------------------------------------------

START_TEST(test_top_level_definitions_are_private_to_the_use)
{
    static const Case cases[] = {
        {"(define-macro def (lambda (n v) `(define ,n ,v))) (def q 1) q", "1"},
        {"(define-macro def (lambda (n v) `(begin (define hidden ,v) (define ,n (lambda () hidden)))))\n"
         "(def a 1) (def b 2) (list (a) (b))", "(1 2)"},
        // Used by the template before it is defined, whether or not the
        // macro's module has one of that name
        {CHK "(def-with-aux)) (def-with-aux go) (go)", "mine"},
        {"(define-macro def (lambda (n) `(begin (define ,n (lambda () (later))) (define later (lambda () 1)))))\n"
         "(def go) (go)", "1"},
        {"(define-macro def (lambda (n) `(begin (fn ,n () (later)) (fn later () 1)))) (def go) (go)", "1"},
        {"(define-macro defzz (lambda (v) `(define zz ,v))) (defzz 5) zz", PRIVATE("zz")},
        {"(define-macro deff (lambda () `(fn f () 1))) (deff) (f)",
         PRIVATE("f")},
        {"(define-macro defzz (lambda (v) `(define ,'zz ,v))) (defzz 5) zz", "5"},
        // In a body
        {"(define-macro defzz (lambda (v) `(define zz ,v))) ((lambda () (defzz 5) (defzz 6) 7))", "7"},
        {"(define-macro defzz (lambda (v) `(define zz ,v))) ((lambda () (defzz 5) zz))",
         PRIVATE("zz")},
        {"(define-macro defzz (lambda (v) `(define zz ,v))) (define zz 1) (defzz 5) zz", "1"},
        // A prelude name: the caller's code above and below means the built-in
        {"(define before (map car '((1)))) (define-macro m (lambda () `(define map 5))) (m) (map car '((1)))", "(1)"},
    };
    CHECK_CASES(cases);
}
END_TEST

START_TEST(test_import_and_export_in_a_template)
{
    static const Case cases[] = {
        {"(define-macro imp (lambda () `(import \"" DIR "/chk.lyra\" (my-assert)))) (imp) (my-assert 1)",
         PRIVATE("my-assert")},
        {"(define-macro imp (lambda () `(import \"" DIR "/chk.lyra\" (,'my-assert)))) (imp) (my-assert 1)", "(helped 1)"},
        {"(define-macro imp (lambda (n) `(import \"" DIR "/chk.lyra\" (,n)))) (imp my-assert) (my-assert 1)", "(helped 1)"},
        // The rest of the template sees it
        {"(define-macro imp (lambda (n) `(begin (import \"" DIR "/chk.lyra\" (my-assert)) (define ,n (my-assert 1)))))\n"
         "(imp x) x", "(helped 1)"},
        {"(define-macro imp (lambda () `(import \"" DIR "/chk.lyra\" (nope)))) (imp)",
         "panic: import: \"" DIR "/chk.lyra\" does not export `nope` (it exports `my-assert`, `when-ok`, `sq-list`, "
         "`my-or`, `use-imp`, `deep`, `count-up`, `def-with-aux`, `inc`, `quoted-list`, `named-list`)"},
        {"(import \"" DIR "/exports.lyra\" (zz))",
         "panic: export can't export `zz`: the macro's template wrote it, so it is private to that use of the macro"},
        {"(import \"" DIR "/hidden.lyra\" (zz))",
         "panic: export: `zz` is not defined in \"" DIR "/hidden.lyra\": what a macro's template defines is private to "
         "that use of the macro"},
    };
    CHECK_CASES(cases);
}
END_TEST

// A `type` that a template writes, and constructors in its code and patterns
START_TEST(test_types_in_templates)
{
#define SHAPES "(import \"" DIR "/shapes.lyra\" "
#define DEF_BOX                                                                                          \
    "(define-macro def-box (lambda (n)\n"                                                                \
    "  `(begin (type Box (Box item) (deriving Eq Hash Repr)) (define ,n (lambda (x) (Box x))))))\n"
    static const Case cases[] = {
        // Constructors of the macro's own module, which the caller doesn't see
        {SHAPES "(area make-square)) (area (make-square 2))", "4"},
        // ...or has others of the same names
        {SHAPES "(area make-square)) (type Mine (Circle x y) (Square)) (area (make-square 2))", "4"},
        {SHAPES "(area make-square)) (define Circle 1) (let ((Square 2)) (area (make-square Square)))", "4"},
        // A template's variable isn't the caller's constructor
        {SHAPES "(area make-square)) (type T (r) (a x)) (area (make-square 2))", "4"},
        // ...but it can't be its own module's
        {SHAPES "(show-it)) (show-it 1)", "panic: `Square` is a constructor, so a pattern can't bind it as a variable"},
        // What is missing could be named by the template
        {SHAPES "(is-round)) (is-round 1)", "panic: match can miss `(Square _)`"},
        {SHAPES "(aux-type)) (aux-type)",
         "panic: undefined variable: `Shape` (it is a type, whose constructors are `Circle`, `Square`)"},
        // The constructors of a file that it declares further down
        {"(define-macro m (lambda (v) `(match ,v ((A y) y)))) (type T (A x)) (m (A 1))", "1"},
        // A whole type of its own: each use's is another
        {DEF_BOX "(def-box a) (def-box b) (list (a 1) (= (a 1) (a 1)) (= (a 1) (b 1)) (get (a 1) 'item))",
         "((Box 1) true false 1)"},
        {DEF_BOX "(def-box a) (get (dict ((a 1) 'found)) (a 1))", "found"},
        {DEF_BOX "(def-box a) (Box 1)", PRIVATE("Box")},
        {DEF_BOX "(type Box (Box x y)) (def-box a) (def-box b) (list (get (a 1) 'item) (get (Box 1 2) 'y))", "(1 2)"},
        // Used above its definition
        {"(define-macro m (lambda (n) `(begin (define ,n (lambda (x) (match (Box x) ((Box i) i)))) (type Box (Box item)))))\n"
         "(m f) (f 5)", "5"},
        {"(define-macro m (lambda (n) `(begin (define ,n (lambda () (Box 5))) (type Box (Box item) (deriving Repr)))))\n"
         "(m f) (f)", "(Box 5)"},
        // For the code around, named by the caller or with `,'`
        {"(define-macro def-rec (lambda (name *fields) `(type ,name (,name ,@fields) (deriving Eq Repr))))\n"
         "(def-rec Point x y) (list (Point 1 2) (match (Point 1 2) ((Point a b) (+ a b))) (get (Point 1 2) 'y))",
         "((Point 1 2) 3 2)"},
        {"(define-macro m (lambda () `(type Box (,'Box item)))) (m) (match (Box 3) ((Box i) i))", "3"},
        // Fields are data, whoever writes them
        {"(define-macro m (lambda (f) `(type T (,'T x ,f)))) (m y) (match (T 1 2) ((T a b) (+ a b)))", "3"},
        {"(define-macro m (lambda (f) `(type T (,'T x ,f)))) (m x)", "panic: the constructor `T` has two fields called `x`"},
        // Some constructors private, and a match outside that misses one
        {"(define-macro m (lambda () `(type T (,'A) (B)))) (m) (match (A) ((A) 1))",
         "panic: match can miss `(B)`, but `B` is private to a macro's template"},
        {"(define-macro m (lambda () `(begin (type T (,'A) (B)) (match (B) ((,'A) 1) ((B) 2))))) (m)", "2"},
        // An import in a template
        {"(define-macro m (lambda (n) `(begin (import \"" DIR "/round.lyra\" (Round radius-of))\n"
         "  (define ,n (match (Round 4) ((Round r) (list r (radius-of (Round 5))))))))) (m v) v", "(4 5)"},
        // A name that only a later part of the expansion makes a constructor
        {"(define-macro def-type (lambda (n) `(type ,n (,n x)))) (define-macro m (lambda (v)\n"
         "  `(begin (def-type A) (match (A ,v) ((A x) x))))) (m 7)", "7"},
    };
    CHECK_CASES(cases);
    static const Case in_file = {
        "(define-macro def-type (lambda (n) `(type ,n (,n x))))\n"
        "(define-macro m (lambda () `(begin (define f (lambda (v) (match v ((A x) x) (_ 1)))) (def-type A)))) (m)",
        "panic: `A` becomes a constructor only here, but a pattern above already uses the name (first at <string>:2:69)"};
    check_case(&in_file, true);
}
END_TEST

// A file loaded for two contexts has one type of each name, a template's too.
START_TEST(test_private_type_in_two_contexts)
{
    static const Case same = {
        "(define run (lambda () (%eval '(begin\n"
        "  (define-macro def-box (lambda (n) `(begin (type Box (Box item) (deriving Eq Hash)) (define ,n Box))))\n"
        "  (def-box a) (def-box b) (list (a 1) (b 1))) (%make-eval-env))))\n"
        "(list (= (car (run)) (car (cdr (run)))) (get (car (run)) 'item))", "(false 1)"};
    check_case(&same, false);
    FILE *file = fopen(DIR "/two.lyra", "wb");
    ck_assert_ptr_nonnull(file);
    fputs("(export a b)\n" DEF_BOX "(def-box a)\n(def-box b)\n", file);
    fclose(file);
    static const Case loaded = {
        "(define run (lambda () (%eval '(begin (import \"" DIR "/two.lyra\" (a b)) (list (a 1) (b 1))) (%make-eval-env))))\n"
        "(define x (run)) (define y (run))\n"
        "(list (= (car x) (car y)) (= (car x) (car (cdr y))) (get (dict ((car x) 'found)) (car y)))", "(true false found)"};
    const char *got = outcome(loaded.src, false);
    remove(DIR "/two.lyra");
    ck_assert_str_eq(got, loaded.expected);
}
END_TEST

// A template's use of a built-in counts as the file's (#400, Q1), so that
// name can't be defined by a macro call further down.
START_TEST(test_template_mentions_a_built_in)
{
    static const Case in_file = {
        "(define-macro m (lambda (x) `(map car ,x))) (define-macro def (lambda (n) `(define ,n 5)))\n"
        "(m '((1))) (def map)",
        "panic: `map` is defined by a macro here, but code above already uses the built-in one (first at <string>:1:31)"};
    check_case(&in_file, true);
    // Another module's template is that module's affair
    static const Case other = {
        CHK "(inc)) (define-macro def (lambda (n) `(define ,n 5))) (define two (inc 1)) (def +) (list two +)", "(2 5)"};
    check_case(&other, true);
    // The REPL may define it later, for code expanded before too
    static const Case repl = {
        "(define-macro m (lambda (x) `(+ ,x 1))) (define f (lambda () (m 1))) (define + -) (list (f) (m 1))", "(0 0)"};
    check_case(&repl, false);
}
END_TEST

// ---- As data, and printed -------------------------------------------------------

START_TEST(test_names_as_data)
{
    static const Case cases[] = {
        // Not equal to the plain symbol (Q9); its text is
        {"(define-macro is-map (lambda (f) `(list ,(= (car f) 'map) ,(= (string (car f)) \"map\"))))\n"
         "(define-macro ask (lambda () `(is-map (map car nil)))) (list (is-map (map car nil)) (ask))",
         "((true true) (false true))"},
        {"(define-macro my-for (lambda (x in xs body) (if (= in 'in) `(map (lambda (,x) ,body) ,xs) (panic \"no\"))))\n"
         "(define-macro incs (lambda (xs) `(my-for y ,'in ,xs (+ y 1)))) (incs '(1 2))", "(2 3)"},
        {"(define-macro my-for (lambda (x in xs body) (if (= in 'in) `(map (lambda (,x) ,body) ,xs) (panic (repr in)))))\n"
         "(define-macro incs (lambda (xs) `(my-for y in ,xs (+ y 1)))) (incs '(1 2))", "panic: <name in 1>"},
        // Outside a transformer a template gives plain symbols
        {"(= `(a b) '(a b))", "true"},
        {"(define f (lambda (x) `(a ,x))) (= (f 'b) '(a b))", "true"},
    };
    CHECK_CASES(cases);
}
END_TEST

START_TEST(test_printing)
{
    static const Case cases[] = {
        {CHK "(inc)) (expand-macro '(inc 5))", "(+ 5 1)"},
        {CHK "(inc)) (= (expand-macro '(inc 5)) '(+ 5 1))", "true"},
        // The plain name means something else here
        {CHK "(inc)) (let ((+ -)) (expand-macro '(inc 5)))", "(<name + prelude> 5 1)"},
        {CHK "(my-assert)) (expand-macro '(my-assert 1))", "(<name helper \"" DIR "/chk.lyra\"> 1)"},
        {CHK "(my-assert)) (define helper 1) (expand-macro '(my-assert helper))",
         "(<name helper \"" DIR "/chk.lyra\"> helper)"},
        {"(define-macro m (lambda () `(helper))) (define helper list) (let ((helper 1)) (expand-macro '(m)))",
         "(<name helper>)"},
        // A template written by a template: the file of the binding, not of the macro
        {"(import \"" DIR "/mk.lyra\" (mk-b)) (define hid 1) (mk-b q) (list (expand-macro '(q 5)) (q 5))",
         "((<name hid \"" DIR "/mk.lyra\"> 5) (5))"},
        // The template's own variable, though the file has one of that name
        {"(define t 5) (define-macro my-or (lambda (a b) `(let ((t ,a)) (if t t ,b)))) (expand-macro '(my-or 1 t))",
         "(let ((<name t 1> 1)) (if <name t 1> <name t 1> t))"},
        {"(define t 5) (define-macro m (lambda (a) `(match ,a (t ((lambda (u) (list t u)) 1))))) (let ((t 1)) (expand-macro '(m 2)))",
         "(match 2 (t ((lambda (u) (list t u)) 1)))"},
        {"(define zz 1) (define-macro defzz (lambda (v) `(define zz ,v))) (expand-macro '(defzz 5))",
         "(define <name zz 1> 5)"},
        {"(define h list) (define-macro my-let (lambda (n v b) `(let ((,n ,v)) ,b))) "
         "(define-macro m (lambda () `(my-let h 1 (h)))) (let ((h 2)) (expand-macro-once '(m)))",
         "(my-let <name h 1> 1 (<name h 1>))"},
        // One symbol that is the module's in one place and bound in another
        {"(import \"" DIR "/e.lyra\" (two)) (define h 9) (expand-macro '(two))",
         "(begin (print <name h \"" DIR "/e.lyra\">) (let ((<name h 1> 1)) (print <name h 1>)))"},
        {"(define t 5) (define-macro m (lambda () `(let ((t t)) (list t)))) (let ((t 9)) (expand-macro '(m)))",
         "(let ((<name t 1> <name t>)) (list <name t 1>))"},
        {"(define t 5) (define-macro m (lambda () `(let ((t t)) (list t)))) (expand-macro '(m))",
         "(let ((t t)) (list t))"},
        // Two names spelled the same
        {CHK "(my-or)) (expand-macro '(my-or a b))", "(let ((t a)) (if t t b))"},
        {CHK "(my-or)) (expand-macro '(my-or a t))", "(let ((<name t 1> a)) (if <name t 1> <name t 1> t))"},
        // It defines nothing that the caller can use
        {"(define-macro defzz (lambda (v) `(define zz ,v))) (expand-macro '(defzz 5))", "(define <name zz 1> 5)"},
        {"(define-macro defs (lambda (v) `(begin (fn f () g) (define g ,v)))) (expand-macro '(defs 5))",
         "(begin (fn <name f 1> () <name g 1>) (define <name g 1> 5))"},
        // ...also by an `import`, and a macro that the same template defines
        // may bind what it is given
        {"(import \"" DIR "/a.lyra\" (imp)) (expand-macro '(imp))",
         "(begin (import \"y.lyra\" (<name z 1>)) (print <name z 1>))"},
        {"(import \"" DIR "/a.lyra\" (def-ml)) (expand-macro '(def-ml))",
         "(begin (define-macro <name ml 1> (lambda (n v b) (list (quote let) (list (list n v)) b))) "
         "(<name ml 1> <name z 1> 1 (print <name z 1>)))"},
        // Types: the fields and what they derive are data
        {"(import \"" DIR "/a.lyra\" (def-type)) (expand-macro '(def-type))",
         "(begin (type <name z 1> (<name z 1> z) (deriving Eq)) (match (<name z 1> 1) ((<name z 1> y) y)))"},
        {"(type T (A x)) (define-macro m (lambda (v) `(match ,v ((A y) y)))) (expand-macro '(m 1))",
         "(match 1 ((A y) y))"},
        {"(type T (A x)) (define-macro m (lambda (v) `(match ,v ((A y) y)))) (let ((A 1)) (expand-macro '(m A)))",
         "(match A ((<name A> y) y))"},
        {SHAPES "(is-round)) (type S (Circle)) (expand-macro '(is-round 1))",
         "(match 1 ((<name Circle \"" DIR "/shapes.lyra\"> _) true))"},
        // Plain, the variable would be a constructor here
        {"(define-macro m (lambda (v) `(match ,v ((a b) (list a b))))) (expand-macro '(m 1))",
         "(match 1 ((a b) (list a b)))"},
        {"(import \"" DIR "/e.lyra\" (bind-h)) (type T (h x)) (expand-macro '(bind-h 1))",
         "(match 1 (<name h 1> <name h 1>))"},
        // Evaluating the result means the same as the call
        {CHK "(my-assert)) (define helper 5) (%eval (expand-macro '(my-assert helper)) (%make-eval-env))",
         "panic: undefined variable: `helper`"},
        {CHK "(my-assert)) (%eval (expand-macro '(my-assert 1)) (%make-eval-env))", "(helped 1)"},
        // Messages that show an expansion
        {"(import \"" DIR "/not-def.lyra\" (x))",
         "panic: a module may contain only definitions (`define`, `define-macro`, `fn`, `type`, `export`, `import`) "
         "at its top level, but got (helper 1)"},
        {"(define-macro m (lambda () `(let (x) 1))) (m)", "panic: let expects each binding to be `(name value)`, but got x"},
        {"(define-macro m (lambda () `(define (f x) 1))) (m)",
         "panic: define expects a symbol as its name, but got (f x)"},
        {"(define-macro m (lambda () `(match 1 (2 1) y))) (m)", "panic: match expects each clause to be `(pattern body ...)`, but got y"},
        {"(define-macro m (lambda () `(lambda (x 5) 1))) (m)", "panic: a parameter must be a name or a pattern, but got 5"},
    };
    CHECK_CASES(cases);
}
END_TEST

// ---- What is printed is what runs ------------------------------------------------
//
// Every combination of a template that uses, binds or defines `h`, where the
// macro is, and what `h` is where it is used. The value of the call must be the
// value of the printed expansion, read back with each `<name h ...>` replaced
// by a name that means what it says: `module-h` for a module's and `own-h` for
// one with a number. And a name is only printed that way if the plain one
// would have given another value.

typedef struct Shape {
    const char *body;  // the template, `,x` being the caller's `h` or `u`
    bool top_only;     // it defines something, so not in a `let`
    bool may_overtag;  // a definition, or a macro call whose syntax isn't known
    bool unclear;      // the module's `h` is in such a call, so its number may mean that one
} Shape;

static const Shape shapes[] = {
    {"`(list h ,x)", false, false, false},
    {"`(list 'h h ,x)", false, false, false},
    {"`(dict (h ,x))", false, false, false},
    {"`(let ((h 'own)) (list h ,x))", false, false, false},
    {"`(let ((h h)) (list h ,x))", false, false, false},
    {"`(let ((u h) (h u)) (list u h ,x))", false, false, false},
    {"`(let (((h *r) (list 'own h))) (list h r ,x))", false, false, false},
    {"`(list h (let ((h 'own)) (list h ,x)))", false, false, false},
    {"`(let ((,x 'arg)) (list h ,x))", false, false, false},
    {"`((lambda (h) (list h ,x)) h)", false, false, false},
    {"`(list h ((lambda (h *r) (list h r ,x)) 'own h))", false, false, false},
    {"`((lambda (*h) (list h ,x)) h)", false, false, false},
    {"`(match h (h (list h ,x)))", false, false, false},
    {"`(match (list 'own h) ((h *u) (list h u ,x)))", false, false, false},
    {"`(match h (,(list 'unquote `h) (list 'same h ,x)) (h (list h ,x)))", false, false, false},
    {"`(match (car '(h)) ('h (list h ,x)))", false, false, false},
    {"`((lambda () (define h 'own) (list h ,x)))", false, false, false},
    {"`(list h ((lambda () (begin (define h 'own)) (list h ,x))))", false, false, false},
    {"`(list h ((lambda () (fn h () 'own) (list (h) ,x))))", false, false, false},
    {"`(list h (let ((f (lambda (n) (let ((h n)) (list h ,x))))) (f 'own)))", false, false, false},
    {"`(begin (fn f (h) (list h ,x)) (list h (f 'own)))", true, true, false},
    {"`(begin (define h 'own) (list h ,x))", true, true, false},
    {"`(begin (fn h () 'own) (list (h) ,x))", true, true, false},
    {"`(begin (define ,x 'arg) (list h ,x))", true, true, false},
    {"`(begin (define-macro h (lambda (a) (list 'list a))) (list (h 1) ,x))", true, true, false},
    {"`(begin (define-macro ml (lambda (n b) (list 'let (list (list n 1)) b))) (list h (ml h (list h ,x))))",
     true, true, false},
    {"`(begin (type T (h a)) (list (get (h 1) 'a) (match (h 2) ((h v) v)) ,x))", true, true, false},
    {"`(my-let h 'own (list h ,x))", false, true, false},
    {"`(list h (my-let h 'own (list h ,x)))", false, true, false},
    {"`(list h (my-let k 'own (list k h ,x)))", false, true, true},
};

#define MY_LET(name) "(define-macro " name " (lambda (n v b) `(let ((,n ,v)) ,b)))\n"

// `text` with each `<name x ...>` as `module-x` or `own-x`, or as `x` if `plain`.
static void name_what_is_meant(const char *text, bool plain, char *out, size_t size) {
    size_t n = 0;
    while (*text != '\0') {
        ck_assert_uint_lt(n + 100, size);
        if (strncmp(text, "<name ", 6) != 0) {
            out[n++] = *text++;
            continue;
        }
        text += 6;
        size_t length = strcspn(text, " >");
        const char *rest = text + length;
        bool is_own = rest[0] == ' ' && rest[1] >= '0' && rest[1] <= '9';
        bool is_h = length == 1 && text[0] == 'h';
        n += (size_t)snprintf(out + n, size - n, "%s%.*s", plain && is_h ? "" : is_own ? "own-" : "module-",
                              (int)length, text);
        text = strchr(rest, '>') + 1;
    }
    out[n] = '\0';
}

START_TEST(test_printed_expansion_means_what_runs)
{
    Interp in;
    interp_init(&in);
    int tagged = 0, untagged = 0;
    for (size_t i = 0; i < sizeof shapes / sizeof shapes[0]; i++) {
        const Shape *shape = &shapes[i];
        char code[600], path[60];
        snprintf(code, sizeof code, MY_LET("my-let") "(define-macro m (lambda (x) %s))\n", shape->body);
        // A path of its own, since a module is loaded once
        snprintf(path, sizeof path, DIR "/shape%d.lyra", (int)i);
        FILE *file = fopen(path, "wb");
        ck_assert_ptr_nonnull(file);
        fprintf(file, "(export m)\n(define h 'mod)\n%s", code);
        fclose(file);
        // Bits: the macro is imported, the caller's top level has an `h`, a
        // `let` around the call has one, and the call's argument is that `h`
        for (int where = 0; where < 16; where++) {
            bool imported = where & 1, has_top = where & 2, in_let = where & 4,
                 passes_h = where & 8;
            if ((!imported && !has_top) || (in_let && shape->top_only) || (passes_h && !has_top && !in_let)) continue;
            const char *arg = passes_h ? "h" : "u";
            char import[100], before[1200], program[4000], ran[1200], printed[1200], text[1200];
            snprintf(import, sizeof import, "(import \"%s\" (m))", path);
            snprintf(before, sizeof before, "(define u 'u) (define module-h '%s) " MY_LET("module-my-let") "%s %s\n",
                     imported ? "mod" : "top", has_top ? "(define h 'top)" : "",
                     imported ? import : code);
            if (shape->unclear) {
                size_t n = strlen(before);
                snprintf(before + n, sizeof before - n, "(define own-h module-h)\n");
            }
            const char *open = in_let ? "(let ((h 'let)) " : "", *close = in_let ? ")" : "";
            snprintf(program, sizeof program, "%s%s(m %s)%s", before, open, arg, close);
            snprintf(ran, sizeof ran, "%s", outcome_in_context(&in, program));
            ck_assert_msg(strncmp(ran, "panic", 5) != 0, "%s\n  gave %s", program, ran);
            snprintf(program, sizeof program, "%s%s(expand-macro '(m %s))%s", before, open, arg, close);
            snprintf(printed, sizeof printed, "%s", outcome_in_context(&in, program));

            name_what_is_meant(printed, false, text, sizeof text);
            snprintf(program, sizeof program, "%s%s%s%s", before, open, text, close);
            const char *got = outcome_in_context(&in, program);
            ck_assert_msg(strcmp(got, ran) == 0, "%s\n  gave %s\n  printed %s\n  which reads as %s", program, ran,
                          printed, got);
            if (strstr(printed, "<name h") == NULL) {
                untagged++;
                continue;
            }
            tagged++;
            // Where every `h` outside the template is the same one, a wrong
            // reading can give the right value
            if (shape->may_overtag || (!imported && !in_let)) continue;
            name_what_is_meant(printed, true, text, sizeof text);
            snprintf(program, sizeof program, "%s%s%s%s", before, open, text, close);
            ck_assert_msg(strcmp(outcome_in_context(&in, program), ran) != 0, "%s\n  could be plain: %s", program, printed);
        }
        remove(path);
    }
    gc_free_all(&in.gc);
    // Both happen a lot, or this tests nothing
    ck_assert_int_gt(tagged, 30);
    ck_assert_int_gt(untagged, 30);
}
END_TEST

// name_plain_code reads each special form as the walker in body.c does.
START_TEST(test_printing_knows_every_special_form)
{
    Interp in;
    interp_init(&in);
    int seen = 0;
    for (size_t i = 0; i < builtin_doc_count; i++) {
        if (builtin_docs[i].kind != DOC_SPECIAL_FORM) continue;
        char src[200];
        snprintf(src, sizeof src, "(define-macro m (lambda () `(%s (h) (h) (h)))) (define h 1) (string (expand-macro-once '(m)))",
                 builtin_docs[i].name);
        const char *got = outcome_in(&in, src, false);
        ck_assert_msg(strstr(got, "internal error") == NULL, "%s: %s", builtin_docs[i].name, got);
        seen++;
    }
    ck_assert_int_ge(seen, 15);
    gc_free_all(&in.gc);
}
END_TEST

// A macro that expands a call itself puts the result into its caller's code, so
// the names in it keep their meaning there.
START_TEST(test_expand_macro_in_a_macro)
{
    static const Case cases[] = {
        {"(define-macro n (lambda (x) `(list ,x))) (define-macro m (lambda (x) (expand-macro-once `(n ,x))))\n"
         "(fn g (list) (m 3)) (g (lambda (*x) 'hijacked))", "(3)"},
        {"(define-macro n (lambda (x) `(list ,x))) (define-macro m (lambda (x) (expand-macro `(n ,x))))\n"
         "(fn g (list) (m 3)) (g (lambda (*x) 'hijacked))", "(3)"},
        // Through a function
        {"(define-macro n (lambda (x) `(list ,x))) (define ex (lambda (f) (expand-macro f)))\n"
         "(define-macro m (lambda (x) (ex `(n ,x)))) (fn g (list) (m 3)) (g (lambda (*x) 'hijacked))", "(3)"},
        // A private variable
        {"(define-macro my-or (lambda (a b) `(let ((t ,a)) (if t t ,b))))\n"
         "(define-macro m (lambda (a b) (expand-macro (list 'my-or a b)))) (let ((t 7)) (m false t))", "7"},
    };
    CHECK_CASES(cases);
}
END_TEST

// ---- Keys, numbers and the collector ---------------------------------------------

// Every name in `form`, printed.
static void describe(Value *form, UT_string *out) {
    if (form->type == TYPE_SYMBOL) {
        repr_append(form, out);
        utstring_printf(out, " ");
    }
    for (; form->type == TYPE_CONS && !is_nil(form); form = list_tail(form)) describe(list_head(form), out);
}

// Two interpreters expanding the same program get the same names, and two uses
// of a macro get equal ones for the module's own function.
START_TEST(test_expanded_names_are_stable)
{
    char text[2][300];
    for (int run = 0; run < 2; run++) {
        Interp in;
        interp_init(&in);
        run_forms(&in, CHK "(deep)) (define t 1)", true);
        Value *form = parse(&in.gc, "(deep t (deep 1 2))");
        GC_ROOT(&in.gc, form);
        Value *expanded = expand_expression(&in.gc, in.global, form);
        GC_ROOT(&in.gc, expanded);
        UT_string *out = gc_alloc_string(&in.gc);
        describe(expanded, out);
        snprintf(text[run], sizeof text[run], "%s", utstring_body(out));

        // (let ((t t)) (pair-up (helper ...) t)): the function of another
        // use is the same name
        Value *again = expand_expression(&in.gc, in.global, form);
        Value *first = list_head(list_index(expanded, 2));
        Value *second = list_head(list_index(again, 2));
        ck_assert_int_eq(name_tag(first->data.as_symbol), NAME_PINNED);
        ck_assert(symbol_eq(first, second));
        // and the variable isn't
        ck_assert(!symbol_eq(list_head(list_head(list_index(expanded, 1))), list_head(list_head(list_index(again, 1)))));
        gc_free_all(&in.gc);
    }
    ck_assert_str_eq(text[0], text[1]);
}
END_TEST

// A name that left its context keeps the module it means alive.
START_TEST(test_name_keeps_its_module)
{
    Interp in;
    interp_init(&in);
    run_forms(&in,
              "(define make (lambda ()\n"
              "  (%eval '(begin (define helper (lambda (x) (list 'helped x)))\n"
              "                 (define-macro m (lambda (x) `(helper ,x)))\n"
              "                 (let ((helper 1)) (expand-macro '(m 5)))) (%make-eval-env))))\n"
              "(define form (make))", false);
    for (int i = 0; i < 3; i++) gc_collect(&in.gc, NULL);
    ck_assert_str_eq(utstring_body(repr(&in.gc, run_forms(&in, "form", false))), "(<name helper> 5)");
    ck_assert_str_eq(utstring_body(repr(&in.gc, run_forms(&in, "(%eval form (%make-eval-env))", false))), "(helped 5)");
    gc_free_all(&in.gc);
}
END_TEST

// A tag is never seen in a key that has none.
START_TEST(test_ordinary_keys_have_no_tag)
{
    Interp in;
    interp_init(&in);
    const char *sources[] = {
        "(symbol \"\")", "'x", "(symbol \"\x01\")", "(symbol \"abcdefghijklmnopqrstuvwxyz\x01\")",
        "(symbol \"abcdefghijklmnopqrstuvwxyz\x02\")", "(gensym)", "(unique \"abc\x02\")", "(unique \"\")", "missing",
    };
    for (size_t i = 0; i < sizeof sources / sizeof sources[0]; i++) {
        Value *sym = run_forms(&in, sources[i], false);
        ck_assert_msg(name_tag(sym->data.as_symbol) == NAME_PLAIN, "%s", sources[i]);
    }
    gc_free_all(&in.gc);
}
END_TEST

// A panic in a transformer leaves none running: templates give plain symbols.
START_TEST(test_panic_ends_the_use)
{
    Interp in;
    interp_init(&in);
    PanicHandler handler;
    panic_push(&handler, &in.gc);
    if (setjmp(handler.env) == 0) {
        run_forms(&in, "(define-macro m (lambda () (panic \"stop\"))) (m)", false);
        ck_abort_msg("expected a panic");
    }
    ck_assert_uint_eq(macro_use_current.file, 0);
    ck_assert_str_eq(utstring_body(repr(&in.gc, run_forms(&in, "(= `(a) '(a))", false))), "true");
    gc_free_all(&in.gc);
}
END_TEST

static Suite *template_names_suite(void)
{
    Suite *s = suite_create("TemplateNames");
    TCase *tc = tcase_create("Core");
    tcase_add_checked_fixture(tc, write_files, remove_files);
    tcase_add_test(tc, test_free_names_mean_what_they_mean_in_the_macros_module);
    tcase_add_test(tc, test_unbound_template_name_is_an_error_at_expansion);
    tcase_add_test(tc, test_exempt_names);
    tcase_add_test(tc, test_bound_names_are_private_to_the_use);
    tcase_add_test(tc, test_macro_defining_macros);
    tcase_add_test(tc, test_top_level_definitions_are_private_to_the_use);
    tcase_add_test(tc, test_import_and_export_in_a_template);
    tcase_add_test(tc, test_types_in_templates);
    tcase_add_test(tc, test_private_type_in_two_contexts);
    tcase_add_test(tc, test_template_mentions_a_built_in);
    tcase_add_test(tc, test_names_as_data);
    tcase_add_test(tc, test_printing);
    tcase_add_test(tc, test_printing_knows_every_special_form);
    tcase_add_test(tc, test_expand_macro_in_a_macro);
    tcase_add_test(tc, test_expanded_names_are_stable);
    tcase_add_test(tc, test_name_keeps_its_module);
    tcase_add_test(tc, test_ordinary_keys_have_no_tag);
    tcase_add_test(tc, test_panic_ends_the_use);
    suite_add_tcase(s, tc);

    TCase *reading = tcase_create("Reading");
    tcase_set_timeout(reading, 30);  // over a thousand small programs
    tcase_add_checked_fixture(reading, write_files, remove_files);
    tcase_add_test(reading, test_printed_expansion_means_what_runs);
    suite_add_tcase(s, reading);
    return s;
}

int main(int argc, char **argv)
{
    SRunner *sr = srunner_create(template_names_suite());
    int failed = run_test_tier(sr, argc, argv);
    srunner_free(sr);
    return failed == 0 ? EXIT_SUCCESS : EXIT_FAILURE;
}
