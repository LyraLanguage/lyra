// Tests for file modules: `import`, `export` and the loader
// (src/builtins/intrinsics_module.c, #122). The t-numbers are the cases of
// the #122 research, which today's loader got wrong.
//
// Covers module scope, re-export, cycles, paths and libraries, loading once,
// the definitions-only rule, the Q9 gap, and the one prelude that every module
// and context shares and never writes to (#346).
//
// Each test writes its module files under a directory of its own (Check
// forks a test per process on Linux, but not on Windows), and removes them.
#include <check.h>
#include <stdlib.h>
#include <stdio.h>
#include <errno.h>
#include <string.h>
#include <stdbool.h>
#ifdef _WIN32
#include <direct.h>
#define make_dir(path) _mkdir(path)
#define remove_dir(path) _rmdir(path)
#else
#include <sys/stat.h>
#include <sys/wait.h>
#include <fcntl.h>
#include <signal.h>
#include <unistd.h>
#define make_dir(path) mkdir(path, 0755)
#define remove_dir(path) rmdir(path)
#endif
#include "eval/eval.h"
#include "eval/body.h"
#include "reader/parser.h"
#include "builtins/prelude.h"
#include "builtins/module.h"
#include "platform/platform_file.h"
#include "eval/closure.h"
#include "gc/gc.h"
#include "types/repr.h"
#include "types/list.h"
#include "panic/panic.h"
#include "types/value.h"
#include "test_support.h"

typedef struct Interp {
    GC gc;
    Closure *global;
} Interp;

static void interp_init(Interp *in) {
    gc_init(&in->gc);
    in->global = module_new_program(&in->gc);  // the program shape main.c runs
    GC_ROOT(&in->gc, in->global);
}

static void interp_free(Interp *in) {
    gc_free_all(&in->gc);
}

// Evaluate every form of `src` in order and return the last value.
static Value *run(Interp *in, const char *src) {
    ParseSource ps;
    parse_source_init(&ps, src, strlen(src));
    Value *result = NIL;
    for (;;) {
        ParseStatus status;
        Value *form = parse_next(&in->gc, &ps, &status, false);
        if (status == PARSE_EOF) break;
        ck_assert_msg(status == PARSE_OK, "parse failed: %s", src);
        result = eval_top_level(&in->gc, in->global, form);
        ck_assert_msg(result != NULL, "evaluation failed: %s", src);
    }
    return result;
}

static const char *run_repr(Interp *in, const char *src) {
    return utstring_body(repr(&in->gc, run(in, src)));
}

// Whether evaluating `src` panics; if so, the message must be `message`.
static bool panics_with(Interp *in, const char *src, const char *message) {
    PanicHandler handler;
    panic_push(&handler, &in->gc);
    if (setjmp(handler.env) == 0) {
        run(in, src);
        panic_pop(&handler);
        return false;
    }
    ck_assert_msg(strcmp(panic_message(), message) == 0, "%s panicked with \"%s\", expected \"%s\"",
                  src, panic_message(), message);
    return true;
}

#define ASSERT_REPR(in, src, expected) ck_assert_str_eq(run_repr((in), (src)), (expected))
#define ASSERT_PANICS(in, src, msg) ck_assert_msg(panics_with((in), (src), (msg)), "expected a panic: %s", (src))

// ---- Files ----------------------------------------------------------------

#define MAX_TRACKED 32
static char tracked[MAX_TRACKED][256];
static bool tracked_is_dir[MAX_TRACKED];
static int tracked_count = 0;

static void track(const char *path, bool is_dir) {
    for (int i = 0; i < tracked_count; i++) {
        if (strcmp(tracked[i], path) == 0) return;
    }
    ck_assert_int_lt(tracked_count, MAX_TRACKED);
    snprintf(tracked[tracked_count], sizeof tracked[0], "%s", path);
    tracked_is_dir[tracked_count++] = is_dir;
}

static void dir(const char *path) {
    make_dir(path);
    track(path, true);
}

static void write_file(const char *path, const char *contents) {
    FILE *file = fopen(path, "wb");
    ck_assert_msg(file != NULL, "could not create %s", path);
    fputs(contents, file);
    fclose(file);
    track(path, false);
}

// Remove everything written, newest first (files before their directories).
static void cleanup(void) {
    while (tracked_count > 0) {
        tracked_count--;
        if (tracked_is_dir[tracked_count]) {
            remove_dir(tracked[tracked_count]);
        } else {
            remove(tracked[tracked_count]);
        }
    }
}

// The research's `math` example: is-even calls is-odd, and only is-even is
// exported.
static void write_parity(const char *path) {
    write_file(path,
               "(export is-even)\n"
               "(fn is-even (n) (if (= n 0) true (is-odd (- n 1))))\n"
               "(fn is-odd (n) (if (= n 0) false (is-even (- n 1))))\n");
}

// ---- Names resolve in their own module --------------------------------------

// t11: importing only is-even works, because it closes over its module.
START_TEST(test_function_sees_its_own_module)
{
    dir("modt_own");
    write_parity("modt_own/parity.lyra");
    Interp in; interp_init(&in);
    run(&in, "(import \"modt_own/parity.lyra\" (is-even))");
    ASSERT_REPR(&in, "(list (is-even 10) (is-even 3))", "(true false)");
    // is-odd stays private
    ASSERT_PANICS(&in, "is-odd", "undefined variable: `is-odd`");
    interp_free(&in);
    cleanup();
}
END_TEST

// t12: an importer's definition can't hijack a module's internals.
START_TEST(test_importer_cannot_hijack_module)
{
    dir("modt_hijack");
    write_parity("modt_hijack/parity.lyra");
    Interp in; interp_init(&in);
    run(&in, "(define is-odd (lambda (n) \"HIJACKED\"))");
    run(&in, "(import \"modt_hijack/parity.lyra\" (is-even))");
    run(&in, "(define is-odd (lambda (n) \"HIJACKED\"))");
    ASSERT_REPR(&in, "(is-even 3)", "false");
    interp_free(&in);
    cleanup();
}
END_TEST

// t3: a macro's transformer runs in its module, so it can use private helpers.
START_TEST(test_macro_transformer_sees_its_module)
{
    dir("modt_macro");
    write_file("modt_macro/m.lyra",
               "(export twice)\n"
               "(define dbl (lambda (x) (* 2 x)))\n"
               "(define-macro twice (lambda (x) (dbl x)))\n");
    Interp in; interp_init(&in);
    run(&in, "(import \"modt_macro/m.lyra\" (twice))");
    ASSERT_REPR(&in, "(twice 21)", "42");
    ASSERT_PANICS(&in, "dbl", "undefined variable: `dbl`");
    interp_free(&in);
    cleanup();
}
END_TEST

// Known gap, kept on purpose: #122's Q9' is decided as (b), the template
// remembers its module (https://github.com/LyraLanguage/lyra/issues/122#issuecomment-7643073270),
// and a follow-up PR implements it, replacing this test. Until then a macro's *expansion* is
// evaluated in the importer, so a private name it mentions is unbound there,
// or worse, the importer's own binding of that name.
START_TEST(test_macro_expansion_private_names_known_gap)
{
    dir("modt_q9");
    write_file("modt_q9/check.lyra",
               "(export my-assert)\n"
               "(define %fail (lambda (msg) (panic (string \"assertion failed: \" msg))))\n"
               "(define-macro my-assert (lambda (e) `(if ,e true (%fail ,(repr e)))))\n");
    Interp in; interp_init(&in);
    run(&in, "(import \"modt_q9/check.lyra\" (my-assert))");
    ASSERT_REPR(&in, "(my-assert (= 1 1))", "true");
    ASSERT_PANICS(&in, "(my-assert (= 1 2))", "undefined variable used as function/macro: `%fail`");
    run(&in, "(define %fail (lambda (msg) (string \"importer's \" msg)))");
    ASSERT_REPR(&in, "(my-assert (= 1 3))", "\"importer's (= 1 3)\"");
    interp_free(&in);
    cleanup();
}
END_TEST

// ---- Exports ------------------------------------------------------------------

// t7: a module can re-export what it imports.
START_TEST(test_reexport)
{
    dir("modt_re");
    dir("modt_re/inner");
    write_parity("modt_re/inner/parity.lyra");
    write_file("modt_re/root.lyra",
               "(import \"inner/parity.lyra\" (is-even))\n"
               "(export is-even)\n");
    Interp in; interp_init(&in);
    run(&in, "(import \"modt_re/root.lyra\" (is-even))");
    ASSERT_REPR(&in, "(is-even 2)", "true");
    interp_free(&in);
    cleanup();
}
END_TEST

// Importing a name that isn't exported is an error, not a silent nil.
START_TEST(test_import_unexported_is_error)
{
    dir("modt_unexp");
    write_parity("modt_unexp/parity.lyra");
    write_file("modt_unexp/none.lyra", "(define y 1)\n");
    Interp in; interp_init(&in);
    ASSERT_PANICS(&in, "(import \"modt_unexp/parity.lyra\" (is-odd))",
                  "import: \"modt_unexp/parity.lyra\" does not export `is-odd` (it is defined there but not "
                  "exported)");
    ASSERT_PANICS(&in, "(import \"modt_unexp/parity.lyra\" (nope))",
                  "import: \"modt_unexp/parity.lyra\" does not export `nope` (it exports `is-even`)");
    ASSERT_PANICS(&in, "(import \"modt_unexp/none.lyra\" (x))",
                  "import: \"modt_unexp/none.lyra\" does not export `x` (it exports nothing)");
    // Nothing was bound by the failed imports, not even the names before
    // the bad one
    ASSERT_PANICS(&in, "(import \"modt_unexp/parity.lyra\" (is-even nope))",
                  "import: \"modt_unexp/parity.lyra\" does not export `nope` (it exports `is-even`)");
    ASSERT_PANICS(&in, "is-even", "undefined variable: `is-even`");
    interp_free(&in);
    cleanup();
}
END_TEST

// export may come anywhere at the top level, repeat, and list a name twice.
START_TEST(test_export_anywhere)
{
    dir("modt_exp");
    write_file("modt_exp/m.lyra",
               "(export b)\n"
               "(define a 1)\n"
               "(define b 2)\n"
               "(export a b)\n");
    Interp in; interp_init(&in);
    run(&in, "(import \"modt_exp/m.lyra\" (a b))");
    ASSERT_REPR(&in, "(list a b)", "(1 2)");
    ASSERT_PANICS(&in, "(import \"modt_exp/m.lyra\" (c))",
                  "import: \"modt_exp/m.lyra\" does not export `c` (it exports `b`, `a`)");
    interp_free(&in);
    cleanup();
}
END_TEST

// An exported name must be defined in the module: checked when it loads.
// A prelude name the module sees but didn't define doesn't count.
START_TEST(test_export_undefined_is_error)
{
    dir("modt_undef");
    write_file("modt_undef/m.lyra", "(export a missing-one)\n(define a 1)\n");
    write_file("modt_undef/prelude.lyra", "(export map)\n");
    write_file("modt_undef/shadow.lyra", "(export map)\n(define map (lambda (f l) \"mine\"))\n");
    Interp in; interp_init(&in);
    ASSERT_PANICS(&in, "(import \"modt_undef/m.lyra\" (a))",
                  "export: `missing-one` is not defined in \"modt_undef/m.lyra\"");
    ASSERT_PANICS(&in, "(import \"modt_undef/prelude.lyra\" (map))",
                  "export: `map` is not defined in \"modt_undef/prelude.lyra\"");
    run(&in, "(import \"modt_undef/shadow.lyra\" (map))");
    ASSERT_REPR(&in, "(map 1 2)", "\"mine\"");
    interp_free(&in);
    cleanup();
}
END_TEST

// ---- Only definitions at a module's top level ---------------------------------

START_TEST(test_module_top_level_only_definitions)
{
    dir("modt_top");
    write_file("modt_top/ok.lyra",
               "(export a b c d m)\n"
               "(define-macro two-defs (lambda (x y) `(begin (define ,x 1) (define ,y 2))))\n"
               "(two-defs a b)\n"
               "(begin (define c 3) (fn d () 4))\n"
               "(define m (begin (print \"rhs may do anything\") 5))\n");
    write_file("modt_top/print.lyra", "(define a 1)\n(print \"hi\")\n");
    write_file("modt_top/atom.lyra", "42\n");
    write_file("modt_top/begin.lyra", "(begin (define a 1) (+ a 1))\n");
    write_file("modt_top/macro.lyra", "(let ((x 1)) x)\n");
    Interp in; interp_init(&in);
    run(&in, "(import \"modt_top/ok.lyra\" (a b c d m))");
    ASSERT_REPR(&in, "(list a b c (d) m)", "(1 2 3 4 5)");
    const char *msg = "a module may contain only definitions (define, define-macro, fn, export, import) at its "
                      "top level, but got ";
    char expected[256];
    snprintf(expected, sizeof expected, "%s(print \"hi\")", msg);
    ASSERT_PANICS(&in, "(import \"modt_top/print.lyra\" (a))", expected);
    snprintf(expected, sizeof expected, "%s42", msg);
    ASSERT_PANICS(&in, "(import \"modt_top/atom.lyra\" (a))", expected);
    snprintf(expected, sizeof expected, "%s(+ a 1)", msg);
    ASSERT_PANICS(&in, "(import \"modt_top/begin.lyra\" (a))", expected);
    snprintf(expected, sizeof expected, "%s(let ((x 1)) x)", msg);
    ASSERT_PANICS(&in, "(import \"modt_top/macro.lyra\" (a))", expected);
    interp_free(&in);
    cleanup();
}
END_TEST

// import and export only at a file's top level, never inside a function
// (#122 research t6: today's import ran at call time).
START_TEST(test_import_export_only_at_top_level)
{
    dir("modt_scope");
    write_file("modt_scope/m.lyra", "(export x)\n(define x 1)\n(define f (lambda () (export x)))\n(f)\n");
    write_file("modt_scope/fn.lyra", "(export x)\n(define x (begin (export x) 1))\n");
    Interp in; interp_init(&in);
    const char *import_msg = "import is only allowed at the top level of a file, not inside a function or other scope";
    ASSERT_PANICS(&in, "(define f (lambda () (import \"modt_scope/m.lyra\" (x)))) (f)", import_msg);
    ASSERT_PANICS(&in, "(let ((y 1)) (import \"modt_scope/m.lyra\" (x)))", import_msg);
    ASSERT_PANICS(&in, "((lambda () (export x)))",
                  "export is only allowed at the top level of a file, not inside a function or other scope");
    // In a module, a function body's export is caught as a non-definition
    // first; an export nested in a definition's value runs at the top level.
    ASSERT_PANICS(&in, "(import \"modt_scope/m.lyra\" (x))",
                  "a module may contain only definitions (define, define-macro, fn, export, import) at its "
                  "top level, but got (f)");
    run(&in, "(import \"modt_scope/fn.lyra\" (x))");
    ASSERT_REPR(&in, "x", "1");
    // At a program's top level (here, the REPL's), export does nothing
    ASSERT_REPR(&in, "(export nothing-here)", "()");
    interp_free(&in);
    cleanup();
}
END_TEST

// In a module, imports take effect before its definitions, wherever written.
START_TEST(test_module_imports_hoisted)
{
    dir("modt_hoist");
    write_file("modt_hoist/a.lyra", "(export inc)\n(define inc (lambda (x) (+ x 1)))\n");
    write_file("modt_hoist/b.lyra", "(export two)\n(define two (inc 1))\n(import \"a.lyra\" (inc))\n");
    Interp in; interp_init(&in);
    run(&in, "(import \"modt_hoist/b.lyra\" (two))");
    ASSERT_REPR(&in, "two", "2");
    interp_free(&in);
    cleanup();
}
END_TEST

// ---- Paths, loading once, cycles ----------------------------------------------

// A string path is relative to the importing file, not the working directory.
START_TEST(test_path_relative_to_importing_file)
{
    dir("modt_rel");
    dir("modt_rel/sub");
    write_file("modt_rel/helper.lyra", "(export which)\n(define which \"outer\")\n");
    write_file("modt_rel/sub/helper.lyra", "(export which)\n(define which \"inner\")\n");
    write_file("modt_rel/sub/user2.lyra", "(import \"helper.lyra\" (which))\n(export which)\n");
    Interp in; interp_init(&in);
    run(&in, "(import \"modt_rel/sub/user2.lyra\" (which))");
    ASSERT_REPR(&in, "which", "\"inner\"");
    interp_free(&in);
    cleanup();
}
END_TEST

// A module is loaded once per program, however it is reached and spelled
// (a diamond, `..` and `.` segments): every importer shares one instance.
START_TEST(test_module_loaded_once)
{
    dir("modt_once");
    dir("modt_once/d");
    write_file("modt_once/d/tok.lyra", "(export tok)\n(define tok (unique \"t\"))\n");
    write_file("modt_once/b.lyra", "(import \"d/tok.lyra\" (tok))\n(export tok)\n");
    write_file("modt_once/c.lyra", "(import \"./d/../d/tok.lyra\" (tok))\n(export tok)\n");
    Interp in; interp_init(&in);
    run(&in, "(import \"modt_once/b.lyra\" (tok))");
    run(&in, "(define b-tok tok)");
    run(&in, "(import \"modt_once/c.lyra\" (tok))");
    ASSERT_REPR(&in, "(= tok b-tok)", "true");
    run(&in, "(import \"modt_once/d/tok.lyra\" (tok))");
    ASSERT_REPR(&in, "(= tok b-tok)", "true");
    ck_assert_uint_eq(module_loaded_count(&in.gc, in.global), 3);
    interp_free(&in);
    cleanup();
}
END_TEST

// ---- One prelude per interpreter (#346) -------------------------------------

// The root of `closure`'s chain: the prelude's root P.
static Closure *root_of(Closure *closure) {
    while (closure->parent != NULL) closure = closure->parent;
    return closure;
}

// Every binding of a closure (its inline slots, then its hash table), to
// check that nothing rebinds or adds to the shared prelude root.
typedef struct Snapshot {
    size_t count;
    UT_string **keys;
    Value **values;
} Snapshot;

static Snapshot snapshot(Closure *closure) {
    Snapshot snap = {0};
    size_t n = closure->count;
    for (Variable *v = closure->defs; v != NULL; v = v->hh.next) n++;
    snap.keys = malloc(sizeof *snap.keys * (n + 1));
    snap.values = malloc(sizeof *snap.values * (n + 1));
    ck_assert(snap.keys != NULL && snap.values != NULL);
    for (size_t i = 0; i < closure->count; i++) {
        snap.keys[snap.count] = closure->slots[i].key;
        snap.values[snap.count++] = closure->slots[i].value;
    }
    for (Variable *v = closure->defs; v != NULL; v = v->hh.next) {
        snap.keys[snap.count] = v->key;
        snap.values[snap.count++] = v->value;
    }
    return snap;
}

static void assert_unchanged(Snapshot *before, Closure *closure) {
    Snapshot after = snapshot(closure);
    ck_assert_uint_eq(after.count, before->count);
    for (size_t i = 0; i < before->count; i++) {
        ck_assert_msg(after.keys[i] == before->keys[i] && after.values[i] == before->values[i],
                      "the prelude's root changed at `%s`", utstring_body(before->keys[i]));
    }
    free(after.keys);
    free(after.values);
}

// The `Closure` of an eval-env value, or of a derived function value.
static Closure *env_of(Value *v) {
    ck_assert_int_eq(v->type, TYPE_EVAL_ENV);
    return v->data.as_eval_env;
}

static Closure *defined_in(Value *v) {
    ck_assert_int_eq(v->type, TYPE_FUNCTION);
    ck_assert_int_eq(v->data.as_function->type, DERIVED_FUNCTION);
    return v->data.as_function->data.as_derived.closure;
}

// The prelude runs once per interpreter: every module and every context is a
// frame under the program's own prelude root, so a prelude function is one
// object everywhere (the visible difference #346 accepted).
START_TEST(test_one_prelude_shared)
{
    dir("modt_shared");
    write_file("modt_shared/m.lyra",
               "(export m-map m-ctx-map rev twice m-id)\n"
               "(define m-map map)\n"
               "(define m-id (lambda (x) x))\n"
               "(define m-ctx-map (%eval 'map (%make-eval-env)))\n"
               "(define reverse (lambda (l) 'mine))\n"
               "(fn rev (l) (reverse l))\n"
               "(define-macro twice (lambda (x) `(* 2 ,x)))\n");
    write_file("modt_shared/n.lyra", "(import \"m.lyra\" (m-map))\n(export n-map)\n(define n-map m-map)\n");
    Interp in; interp_init(&in);
    Closure *root = root_of(in.global);
    ck_assert_ptr_eq(in.global->parent, root);
    Snapshot before = snapshot(root);

    run(&in, "(import \"modt_shared/m.lyra\" (m-map m-ctx-map rev twice m-id))");
    run(&in, "(import \"modt_shared/n.lyra\" (n-map))");
    ASSERT_REPR(&in, "(= map (%eval 'map (%make-eval-env)))", "true");
    ASSERT_REPR(&in, "(list (= m-map map) (= m-ctx-map map) (= n-map map))", "(true true true)");
    ASSERT_REPR(&in, "(= fn (%eval 'fn (%make-eval-env)))", "true");
    // A module's definition shadows the prelude for the module only
    ASSERT_REPR(&in, "(list (rev '(1 2)) (reverse '(1 2)) (twice 21))", "(mine (2 1) 42)");
    // So does a context's, and the program's: neither reaches another
    run(&in, "(define e (%make-eval-env))");
    run(&in, "(define f (%make-eval-env))");
    run(&in, "(%eval '(define map 5) e)");
    run(&in, "(%eval '(define-macro fn (lambda (*xs) ''shadowed)) e)");
    run(&in, "(%eval '(%eval-string \"(define filter 6)\") e)");
    ASSERT_REPR(&in, "(list (%eval 'map e) (%eval '(fn a () 1) e) (%eval 'filter e))", "(5 shadowed 6)");
    ASSERT_REPR(&in, "(list (= (%eval 'map f) map) (%eval '((lambda () (fn a () 1) (a))) f))", "(true 1)");
    run(&in, "(define map 7)");
    ASSERT_REPR(&in, "(list map (= (%eval 'map f) m-map) (= (%eval 'map (%make-eval-env)) m-map))",
                "(7 true true)");
    // Prelude functions and macros used from everywhere
    run(&in, "(%eval '(fn sum (l) (foldl + 0 (map (lambda (x) (let ((y x)) y)) l))) f)");
    ASSERT_REPR(&in, "(%eval '(sum '(1 2 3)) f)", "6");
    ASSERT_REPR(&in, "(m-map (lambda (x) (let ((y (* x x))) y)) '(1 2 3))", "(1 4 9)");

    // Each frame is a child of the one root, and nothing was written into it
    ck_assert_ptr_eq(env_of(run(&in, "e"))->parent, root);
    ck_assert_ptr_eq(env_of(run(&in, "(%make-eval-env)"))->parent, root);
    ck_assert_ptr_eq(defined_in(run(&in, "m-id"))->parent, root);
    ck_assert_ptr_ne(defined_in(run(&in, "m-id")), in.global);
    gc_collect(&in.gc, in.global);
    assert_unchanged(&before, root);
    ASSERT_REPR(&in, "(list (m-map (lambda (x) (+ x 1)) '(1 2)) (%eval '(map car '((1) (2))) f))", "((2 3) (1 2))");
    free(before.keys);
    free(before.values);
    interp_free(&in);
    cleanup();
}
END_TEST

// Every program shares the prelude's code (#346). A module or a context that
// shadows the prelude's macros, and the functions their transformers use,
// changes nothing for the prelude or for the next module, whichever loads
// first: expanding code never writes into it (#355).
START_TEST(test_shadowed_prelude_macros_stay_in_module)
{
    dir("modt_shadow");
    write_file("modt_shadow/a.lyra",
               "(export a-result)\n"
               "(define map (lambda (f l) 'a-map))\n"
               "(define car (lambda (l) 'a-car))\n"
               "(define-macro fn (lambda (*xs) '(define a-fn 'a-fn)))\n"
               "(fn ignored (x) x)\n"
               "(define a-result (list a-fn (map car '((1)))\n"
               "                       (filter (lambda (x) (> x 1)) '(1 2 3)) (foldr cons nil '(1 2))))\n");
    write_file("modt_shadow/b.lyra",
               "(export b-result)\n"
               "(fn sq (x) (let ((y (* x x))) y))\n"
               "(define b-result (list (map sq '(1 2 3)) (let ((p 1) (q 2)) (+ p q))\n"
               "                       (filter (lambda (x) (> x 1)) '(1 2 3))))\n");
    Interp in; interp_init(&in);
    run(&in, "(import \"modt_shadow/a.lyra\" (a-result))");
    ASSERT_REPR(&in, "a-result", "(a-fn a-map (2 3) (1 2))");
    run(&in, "(import \"modt_shadow/b.lyra\" (b-result))");
    ASSERT_REPR(&in, "b-result", "((1 4 9) 3 (2 3))");
    ASSERT_REPR(&in, "(let ((x 5)) (map (lambda (y) (let ((z (+ y x))) z)) '(1 2)))", "(6 7)");
    run(&in, "(fn twice (x) (* 2 x))");
    ASSERT_REPR(&in, "(twice 4)", "8");
    // A context that shadows them, then a fresh one
    run(&in, "(define e (%make-eval-env))");
    run(&in, "(%eval '(define-macro fn (lambda (*xs) ''e-fn)) e)");
    run(&in, "(%eval '(define map (lambda (f l) 'e-map)) e)");
    ASSERT_REPR(&in, "(%eval '(list (fn x () 1) (map car '((1))) (foldr cons nil '(1 2))) e)",
                "(e-fn e-map (1 2))");
    ASSERT_REPR(&in, "(%eval '(let ((x 1)) (map (lambda (y) (+ x y)) '(1 2))) (%make-eval-env))", "(2 3)");
    interp_free(&in);
    cleanup();
}
END_TEST

// The macro panics leave the shared prelude (#346) usable by every program
// under it: a macro reached through a local (#341), including the parameter
// `f` of the prelude's own `map`, and an endless expansion (#370), each raised from a
// module's code, from the program and from a context. Nothing lands on the
// prelude's code or in its root.
#define THROUGH_LOCAL(name)                                                      \
    "`" name "` is a macro, which can only be called by name, not through a local variable: " \
    "macros are expanded at compile time, not applied at run time"
#define TOO_DEEP(name)                                                                           \
    "`" name "` is still expanding after 1024 levels: a macro that calls itself must stop by testing its " \
    "arguments, because it expands before the code runs"
START_TEST(test_macro_panics_leave_shared_prelude_usable)
{
    dir("modt_mpanic");
    write_file("modt_mpanic/m.lyra",
               "(export f a b via-map via-local)\n"
               "(define-macro f (lambda (x) `(* 2 ,x)))\n"
               "(define-macro a (lambda () '(b)))\n"
               "(define-macro b (lambda () '(a)))\n"
               "(fn k () f)\n"
               "(fn via-map () (map f '(1 2)))\n"
               "(fn via-local () (define f (k)) (f 3))\n");
    write_file("modt_mpanic/cyclic.lyra",
               "(import \"m.lyra\" (a))\n(import \"m.lyra\" (b))\n(export g)\n(fn g () (let ((x 1)) (a)))\n");
    const char *prelude_works = "(let ((n 1)) (map (lambda (x) (+ x n)) (filter (lambda (x) (> x 1)) (list 1 2 3))))";
    char in_context[256];
    snprintf(in_context, sizeof in_context, "(%%eval '%s e)", prelude_works);

    Interp in; interp_init(&in);
    Closure *root = root_of(in.global);
    Snapshot before = snapshot(root);
    run(&in, "(import \"modt_mpanic/m.lyra\" (f a b via-map via-local))");
    run(&in, "(define e (%make-eval-env))");
    run(&in, "(%eval '(import \"modt_mpanic/m.lyra\" (f a b via-map via-local)) e)");

    // From the module's code, the program's and the context's; a context's
    // panic comes after the prelude's code already ran for the others
    ASSERT_PANICS(&in, "(via-map)", THROUGH_LOCAL("f"));
    ASSERT_PANICS(&in, "(via-local)", THROUGH_LOCAL("f"));
    ASSERT_PANICS(&in, "(map f '(1 2))", THROUGH_LOCAL("f"));
    ASSERT_PANICS(&in, "(%eval '(via-local) e)", THROUGH_LOCAL("f"));
    ASSERT_PANICS(&in, "(%eval '(map f (list 1 2)) e)", THROUGH_LOCAL("f"));
    ASSERT_REPR(&in, prelude_works, "(3 4)");
    ASSERT_REPR(&in, in_context, "(3 4)");

    // The endless expansion, in a `let`'s body. `fn` is an expansion too, so the
    // 1,024th inside one is of the other macro.
    ASSERT_PANICS(&in, "(import \"modt_mpanic/cyclic.lyra\" (g))", TOO_DEEP("b"));
    ASSERT_PANICS(&in, "(fn h () (let ((x 1)) (b)))", TOO_DEEP("a"));
    ASSERT_PANICS(&in, "(%eval '(let ((x 1)) (a)) e)", TOO_DEEP("a"));
    ASSERT_REPR(&in, prelude_works, "(3 4)");
    ASSERT_REPR(&in, in_context, "(3 4)");
    // The macro still works by name everywhere
    ASSERT_REPR(&in, "(list (f 4) (%eval '(f 5) e))", "(8 10)");

    assert_unchanged(&before, root);
    free(before.keys);
    free(before.values);
    interp_free(&in);
    cleanup();
}
END_TEST

// Neither a context nor a module runs the prelude again: making one costs a
// handful of allocations, not the thousands a prelude run makes.
START_TEST(test_contexts_and_modules_reuse_prelude)
{
    dir("modt_reuse");
    write_file("modt_reuse/m.lyra", "(export v)\n(define v 1)\n");
    Interp in; interp_init(&in);
    run(&in, "(define make (lambda () (%make-eval-env)))");
    size_t before = in.gc.total_allocs;
    run(&in, "(make)");
    size_t context_allocs = in.gc.total_allocs - before;
    ck_assert_msg(context_allocs < 100, "a context made %zu allocations", context_allocs);
    before = in.gc.total_allocs;
    run(&in, "(import \"modt_reuse/m.lyra\" (v))");
    size_t import_allocs = in.gc.total_allocs - before;
    ck_assert_msg(import_allocs < 1000, "an import made %zu allocations", import_allocs);
    // For scale: a prelude run
    before = in.gc.total_allocs;
    Closure *other = module_new_program(&in.gc);
    (void)other;
    ck_assert_uint_gt(in.gc.total_allocs - before, 10 * import_allocs);
    interp_free(&in);
    cleanup();
}
END_TEST

// t2: an import cycle is an error naming the cycle (it used to overflow the
// stack). The chain starts where the cycle does.
START_TEST(test_import_cycle_is_error)
{
    dir("modt_cyc");
    write_file("modt_cyc/a.lyra", "(import \"b.lyra\" (y))\n(export x)\n(define x 1)\n");
    write_file("modt_cyc/b.lyra", "(import \"c.lyra\" (z))\n(export y)\n(define y 1)\n");
    write_file("modt_cyc/c.lyra", "(import \"a.lyra\" (x))\n(export z)\n(define z 1)\n");
    write_file("modt_cyc/self.lyra", "(import \"self.lyra\" (s))\n(export s)\n(define s 1)\n");
    write_file("modt_cyc/lead.lyra", "(import \"b.lyra\" (y))\n(export w)\n(define w 1)\n");
    Interp in; interp_init(&in);
    ASSERT_PANICS(&in, "(import \"modt_cyc/a.lyra\" (x))",
                  "import cycle: modt_cyc/a.lyra -> modt_cyc/b.lyra -> modt_cyc/c.lyra -> modt_cyc/a.lyra");
    ASSERT_PANICS(&in, "(import \"modt_cyc/self.lyra\" (s))",
                  "import cycle: modt_cyc/self.lyra -> modt_cyc/self.lyra");
    ASSERT_PANICS(&in, "(import \"modt_cyc/lead.lyra\" (w))",
                  "import cycle: modt_cyc/b.lyra -> modt_cyc/c.lyra -> modt_cyc/a.lyra -> modt_cyc/b.lyra");
    // A failed load registers nothing
    ck_assert_uint_eq(module_loaded_count(&in.gc, in.global), 0);
    interp_free(&in);
    cleanup();
}
END_TEST

// A module that failed to load isn't registered: importing it again tries
// again (at the REPL, after fixing the file).
START_TEST(test_failed_load_retried)
{
    dir("modt_retry");
    write_file("modt_retry/m.lyra", "(export x)\n(define x (car 5))\n");
    Interp in; interp_init(&in);
    ASSERT_PANICS(&in, "(import \"modt_retry/m.lyra\" (x))", "car expects a list, but got 5");
    ASSERT_PANICS(&in, "(import \"modt_retry/m.lyra\" (x))", "car expects a list, but got 5");
    write_file("modt_retry/m.lyra", "(export x)\n(define x 5)\n");
    run(&in, "(import \"modt_retry/m.lyra\" (x))");
    ASSERT_REPR(&in, "x", "5");
    interp_free(&in);
    cleanup();
}
END_TEST

// A bare symbol names a library, `lib/NAME.lyra` beside the entry file (the
// working directory without one); `/` reaches subdirectories.
START_TEST(test_library_import)
{
    dir("modt_lib");
    dir("modt_lib/lib");
    dir("modt_lib/lib/web");
    write_file("modt_lib/lib/greet.lyra",
               "(import web/http (status))\n(export hello status)\n(define hello \"hi\")\n");
    write_file("modt_lib/lib/web/http.lyra", "(export status)\n(define status 200)\n");
    Interp in; interp_init(&in);
    module_set_entry_file(&in.gc, in.global, "modt_lib/main.lyra");
    run(&in, "(import greet (hello status))");
    ASSERT_REPR(&in, "(list hello status)", "(\"hi\" 200)");
    ASSERT_PANICS(&in, "(import nothere (x))", "import: no library `nothere` (looked for \"modt_lib/lib/nothere.lyra\")");
    interp_free(&in);
    cleanup();
}
END_TEST

#ifndef _WIN32
// Opening a FIFO nobody writes to must return at once (reported as a pipe),
// not wait for a writer. The open runs in a child with an alarm, so a
// regression fails this test with SIGALRM instead of hanging the suite.
START_TEST(test_import_fifo_does_not_block)
{
    dir("modt_fifo");
    unlink("modt_fifo/ff");  // a leftover from a failed run
    ck_assert_int_eq(mkfifo("modt_fifo/ff", 0600), 0);
    track("modt_fifo/ff", false);
    fflush(NULL);
    pid_t pid = fork();
    ck_assert_int_ge(pid, 0);
    if (pid == 0) {
        // Check installs a SIGALRM handler that kills the process group.
        signal(SIGALRM, SIG_DFL);
        alarm(10);
        PlatformFileKind kind = PLATFORM_FILE_REGULAR;
        FILE *f = platform_fopen_regular_utf8("modt_fifo/ff", &kind);
        _exit(f == NULL && kind == PLATFORM_FILE_PIPE ? 0 : 1);
    }
    int status = 0;
    ck_assert_int_eq(waitpid(pid, &status, 0), pid);
    ck_assert_msg(WIFEXITED(status) && WEXITSTATUS(status) == 0,
                  "opening a FIFO blocked or misreported it (status %d)", status);
    cleanup();
}
END_TEST
#endif

// A module file nested deeper than the stack allows is the file's fault, and
// the panic must name it and say why (#316). The caller here is shallow, so
// the parser's depth when the guard trips is large. (The other side, a good
// module imported with the stack nearly used up, is a stack overflow: see
// test_load_near_stack_limit in test_module_fuzz.c.)
START_TEST(test_import_too_deeply_nested_file)
{
    dir("modt_deep");
    int deep = depth_to_exhaust_stack();
    char *text = malloc((size_t)deep * 2 + 32);
    ck_assert(text != NULL);
    size_t n = 0;
    for (int i = 0; i < deep; i++) text[n++] = '(';
    for (int i = 0; i < deep; i++) text[n++] = ')';
    text[n] = '\0';
    write_file("modt_deep/d.lyra", text);
    free(text);

    Interp in; interp_init(&in);
    const char *src = "(import \"modt_deep/d.lyra\" (x))";
    PanicHandler handler;
    panic_push(&handler, &in.gc);
    if (setjmp(handler.env) == 0) {
        run(&in, src);
        panic_pop(&handler);
        ck_abort_msg("expected a panic");
    }
    const char *prefix = "import: could not parse \"modt_deep/d.lyra\": nesting too deep (depth ";
    ck_assert_msg(strncmp(panic_message(), prefix, strlen(prefix)) == 0, "panicked with \"%s\"", panic_message());
    size_t depth = (size_t)strtoul(panic_message() + strlen(prefix), NULL, 10);
    ck_assert_msg(depth >= PARSE_TEXT_TOO_DEEP_DEPTH, "depth %zu", depth);
    ck_assert_msg(strstr(panic_message(), " at line 1)") != NULL, "panicked with \"%s\"", panic_message());

    // The interpreter is still usable afterwards
    ASSERT_REPR(&in, "(+ 1 2)", "3");
    interp_free(&in);
    cleanup();
}
END_TEST

START_TEST(test_import_errors)
{
    dir("modt_err");
    write_file("modt_err/bad.lyra", "(export x)\n(define x (\n");
    Interp in; interp_init(&in);
    ASSERT_PANICS(&in, "(import \"modt_err/none.lyra\" (x))", "import: could not open \"modt_err/none.lyra\"");
    dir("modt_err/adir");
    ASSERT_PANICS(&in, "(import \"modt_err/adir\" (x))", "import: \"modt_err/adir\" is a directory, not a file");
#ifdef _WIN32
    ASSERT_PANICS(&in, "(import \"NUL\" (x))", "import: \"NUL\" is a device, not a file");
#else
    ASSERT_PANICS(&in, "(import \"/dev/null\" (x))", "import: \"/dev/null\" is a device, not a file");
    // A FIFO. This test holds it open read-write, so even a blocking open
    // would not wait for a writer: the test can't hang. That the open itself
    // never blocks is test_import_fifo_does_not_block.
    unlink("modt_err/ff");  // a leftover from a failed run
    ck_assert_int_eq(mkfifo("modt_err/ff", 0600), 0);
    track("modt_err/ff", false);
    int ff = open("modt_err/ff", O_RDWR | O_NONBLOCK);
    ck_assert_int_ge(ff, 0);
    ASSERT_PANICS(&in, "(import \"modt_err/ff\" (x))", "import: \"modt_err/ff\" is a pipe, not a file");
    close(ff);
#endif
    ASSERT_PANICS(&in, "(import \"modt_err/bad.lyra\" (x))", "import: could not parse \"modt_err/bad.lyra\"");
    ASSERT_PANICS(&in, "(import \"m.lyra\")",
                  "import expects a module and a list of names, as (import \"file.lyra\" (name ...)) or "
                  "(import library (name ...)), but got 1 arguments");
    ASSERT_PANICS(&in, "(import 5 (x))",
                  "import expects a file path string or a library name, as (import \"file.lyra\" (name ...)) or "
                  "(import library (name ...)), but got 5");
    ASSERT_PANICS(&in, "(import \"m.lyra\" x)",
                  "import expects a list of names to import, as (import \"file.lyra\" (name ...)) or "
                  "(import library (name ...)), but got x");
    ASSERT_PANICS(&in, "(import \"m.lyra\" (x x))", "import: `x` is listed twice");
    ASSERT_PANICS(&in, "(import \"\" (x))", "import expects a file path, but got an empty string");
    ASSERT_PANICS(&in, "(export 5)", "export expects symbols, but got 5");
    ASSERT_PANICS(&in, "(import \"m.lyra\" ((x)))", "import expects symbols to import, but got (x)");
    interp_free(&in);
    cleanup();
}
END_TEST

// The loader's bookkeeping can't be reached from Lyra (#268 review): user
// definitions of its old binding names, at the program root where user code
// defines, used to crash the next import.
START_TEST(test_bookkeeping_out_of_reach)
{
    dir("modt_reach");
    write_file("modt_reach/m.lyra", "(export x)\n(define x 1)\n(define %modules 5)\n(define %module-exports 6)\n");
    write_file("modt_reach/n.lyra", "(import \"m.lyra\" (x))\n(export x y)\n(define y 2)\n");
    Interp in; interp_init(&in);
    const char *names[] = {"%modules", "%module-file", "%module-id", "%module-chain", "%module-program",
                           "%module-frame", "%module-exports"};
    for (size_t i = 0; i < sizeof names / sizeof names[0]; i++) {
        char src[128];
        snprintf(src, sizeof src, "(define %s 5)", names[i]);
        run(&in, src);
    }
    run(&in, "(define %modules '((\"modt_reach/m.lyra\" 1)))");
    run(&in, "(import \"modt_reach/n.lyra\" (x y))");
    ASSERT_REPR(&in, "(list x y %modules %module-file)", "(1 2 ((\"modt_reach/m.lyra\" 1)) 5)");
    run(&in, "(import \"modt_reach/m.lyra\" (x))");
    ck_assert_uint_eq(module_loaded_count(&in.gc, in.global), 2);
    interp_free(&in);
    cleanup();
}
END_TEST

// `(import "<path>" (tok))` with `path` written as a Lyra string literal.
static void import_tok_from(Interp *in, const char *path) {
    char src[1024] = "(import \"";
    size_t o = strlen(src);
    for (const char *c = path; *c && o + 4 < sizeof src; c++) {
        if (*c == '\\' || *c == '"') src[o++] = '\\';
        src[o++] = *c;
    }
    src[o] = '\0';
    strncat(src, "\" (tok))", sizeof src - strlen(src) - 1);
    run(in, src);
}

// One file is one module however it's spelled: relative, absolute, and on
// Windows with the drive letter or a name in another case.
START_TEST(test_spellings_are_one_module)
{
    dir("modt_spell");
    write_file("modt_spell/tok.lyra", "(export tok)\n(define tok (unique \"t\"))\n");
    char *absolute = platform_canonical_path("modt_spell/tok.lyra");
    ck_assert_ptr_nonnull(absolute);
    Interp in; interp_init(&in);
    run(&in, "(import \"modt_spell/tok.lyra\" (tok)) (define first tok)");
    import_tok_from(&in, absolute);
    ASSERT_REPR(&in, "(= tok first)", "true");
#ifdef _WIN32
    absolute[0] = (char)(absolute[0] >= 'a' ? absolute[0] - 32 : absolute[0] + 32);
    absolute[strlen(absolute) - 8] = 'T';  // tok.lyra -> Tok.lyra
    import_tok_from(&in, absolute);
    ASSERT_REPR(&in, "(= tok first)", "true");
#endif
    ck_assert_uint_eq(module_loaded_count(&in.gc, in.global), 1);
    free(absolute);
    interp_free(&in);
    cleanup();
}
END_TEST

// An uninterned symbol cannot name a library: its key is cut at the NUL, so
// it would load lib/G__0.lyra or lib/u.lyra (#319).
START_TEST(test_import_uninterned_library)
{
    dir("modt_unint");
    dir("modt_unint/lib");
    write_file("modt_unint/lib/G__0.lyra", "(export x)\n(define x 1)\n");
    write_file("modt_unint/lib/u.lyra", "(export x)\n(define x 1)\n");
    write_file("modt_unint/lib/unique.lyra", "(export x)\n(define x 1)\n");
    Interp in; interp_init(&in);
    const char *msg = "import: an uninterned symbol (from `gensym` or `unique`) cannot name a library, "
                      "because it has no spelling to find a file by; use an ordinary symbol or a path string";
    // import does not evaluate its first argument, so a macro supplies the symbol
    run(&in, "(define-macro imp-gensym (lambda () `(import ,(gensym) (x))))");
    run(&in, "(define-macro imp-u (lambda () `(import ,(unique 'u) (x))))");
    run(&in, "(define-macro imp-unique (lambda () `(import ,(unique) (x))))");
    ASSERT_PANICS(&in, "(imp-gensym)", msg);
    ASSERT_PANICS(&in, "(imp-u)", msg);
    ASSERT_PANICS(&in, "(imp-unique)", msg);
    interp_free(&in);
    cleanup();
}
END_TEST

// The reader's literals (#93) work as values in a module, and neither import
// nor export can bind one, or a symbol spelled like one.
START_TEST(test_import_export_literals)
{
    dir("modt_lit");
    write_file("modt_lit/vals.lyra",
               "(define flags (list true false nil inf -inf))\n"
               "(fn truthy (x) (match x (false 'no) (nil 'no) (_ 'yes)))\n"
               "(export flags truthy)\n");
    write_file("modt_lit/deftrue.lyra", "(define @\"true\" 1)\n(export @\"true\")\n");
    write_file("modt_lit/exptrue.lyra", "(define a 1)\n(export a true)\n");
    write_file("modt_lit/expnan.lyra", "(export @\"nan\")\n");
    Interp in; interp_init(&in);
    run(&in, "(import \"modt_lit/vals.lyra\" (flags truthy))");
    ASSERT_REPR(&in, "flags", "(true false () inf -inf)");
    ASSERT_REPR(&in, "(map truthy (list true false nil 0))", "(yes no no yes)");
    // Importing a literal, or a symbol spelled like one, is refused before loading
    ASSERT_PANICS(&in, "(import \"modt_lit/vals.lyra\" (true))", "`true` is a literal and can't be bound");
    ASSERT_PANICS(&in, "(import \"modt_lit/vals.lyra\" (flags nil))", "`nil` is a literal and can't be bound");
    ASSERT_PANICS(&in, "(import \"modt_lit/vals.lyra\" (@\"inf\"))", "`inf` is a literal and can't be bound");
    ASSERT_PANICS(&in, "(import \"modt_lit/vals.lyra\" (@\"nan\"))",
                  "`nan` is reserved and can't be bound: Lyra has no NaN");
    ASSERT_PANICS(&in, "(import \"modt_lit/nonexistent.lyra\" (false))", "`false` is a literal and can't be bound");
    // A non-symbol after a name: the repeat check used to read it as a symbol and crash
    ASSERT_PANICS(&in, "(import \"modt_lit/vals.lyra\" (flags 5))", "import expects symbols to import, but got 5");
    // A module can't define one to export it, nor export one
    ASSERT_PANICS(&in, "(import \"modt_lit/deftrue.lyra\" (a))", "`true` is a literal and can't be bound");
    ASSERT_PANICS(&in, "(import \"modt_lit/exptrue.lyra\" (a))", "`true` is a literal and can't be bound");
    ASSERT_PANICS(&in, "(import \"modt_lit/expnan.lyra\" (a))",
                  "`nan` is reserved and can't be bound: Lyra has no NaN");
    ASSERT_REPR(&in, "(list true false nil)", "(true false ())");
    interp_free(&in);
    cleanup();
}
END_TEST

#ifdef _WIN32
// A UNC path and a `\\?\` path keep both leading separators, and `..` doesn't
// fold above the share (#317, #269). The server is `localhost`, so nothing
// leaves the machine.
START_TEST(test_windows_unc_paths)
{
    Interp in; interp_init(&in);
    ASSERT_PANICS(&in, "(import \"\\\\\\\\localhost\\\\nosuchshare_zz\\\\d\\\\m.lyra\" (x))",
                  "import: could not open \"//localhost/nosuchshare_zz/d/m.lyra\"");
    ASSERT_PANICS(&in, "(import \"//localhost/nosuchshare_zz/d/../../../m.lyra\" (x))",
                  "import: could not open \"//localhost/nosuchshare_zz/m.lyra\"");
    ASSERT_PANICS(&in, "(import \"\\\\\\\\?\\\\Q:\\\\d\\\\..\\\\..\\\\m.lyra\" (x))",
                  "import: could not open \"//?/Q:/m.lyra\"");
    ASSERT_PANICS(&in, "(import \"\\\\\\\\?\\\\UNC\\\\localhost\\\\nosuchshare_zz\\\\..\\\\m.lyra\" (x))",
                  "import: could not open \"//?/UNC/localhost/nosuchshare_zz/m.lyra\"");
    // Odd edges, pinned literally: the share name is taken as written, even `..`; bare roots
    ASSERT_PANICS(&in, "(import \"//localhost/../x.lyra\" (x))", "import: could not open \"//localhost/../x.lyra\"");
    ASSERT_PANICS(&in, "(import \"//?/./x.lyra\" (x))", "import: could not open \"//?/./x.lyra\"");
    ASSERT_PANICS(&in, "(import \"\\\\\\\\?\\\\\" (x))", "import: could not open \"//?/\"");
    ASSERT_PANICS(&in, "(import \"//localhost\" (x))", "import: could not open \"//localhost\"");
    // A drive path still folds normally
    ASSERT_PANICS(&in, "(import \"Q:\\\\d\\\\..\\\\..\\\\m.lyra\" (x))", "import: could not open \"Q:/m.lyra\"");
    interp_free(&in);
}
END_TEST

// End to end, when the machine has the administrative share of the working
// directory's drive (not guaranteed, so the test passes without it): the
// entry file is spelled with a UNC path and imports a sibling relatively.
START_TEST(test_windows_unc_entry_file_imports)
{
    dir("modt_unc");
    write_file("modt_unc/lib.lyra", "(export x)\n(define x 7)\n");
    char *abs = platform_canonical_path("modt_unc");
    ck_assert_ptr_nonnull(abs);
    char unc[1024] = "", spell[1100];
    FILE *probe = NULL;
    if (abs[1] == ':' && abs[2] == '\\') {
        snprintf(unc, sizeof unc, "\\\\localhost\\%c$%s", abs[0], abs + 2);
        snprintf(spell, sizeof spell, "%s\\lib.lyra", unc);
        probe = fopen(spell, "rb");
    }
    if (probe == NULL) {
        fprintf(stderr, "test_windows_unc_entry_file_imports: skipped (no administrative share)\n");
    } else {
        fclose(probe);
        {
            for (int verbatim = 0; verbatim < 2; verbatim++) {
                char entry[1200];
                if (verbatim) snprintf(entry, sizeof entry, "\\\\?\\UNC\\localhost\\%c$%s\\main.lyra", abs[0], abs + 2);
                else snprintf(entry, sizeof entry, "%s\\main.lyra", unc);
                Interp in; interp_init(&in);
                module_set_entry_file(&in.gc, in.global, entry);
                run(&in, "(import \"lib.lyra\" (x))");
                ASSERT_REPR(&in, "x", "7");
                interp_free(&in);
            }
        }
    }
    free(abs);
    cleanup();
}
END_TEST

// A directory deeper than MAX_PATH, created through `\\?\` (no registry
// setting needed). The loader shows such a path as `//?/...`, which Windows
// would normalize and cap at MAX_PATH; it must reach Windows as `\\?\` both to
// open a file (the relative import) and to find its canonical path (module
// identity: two spellings of the file are one module).
#define LONG_DEPTH 8
#define LONG_SEG "\\dddddddddddddddddddddddddddddddddddddddd"

// The tree's directories, shallowest first, each a prefix of the next
static void long_tree_paths(char paths[LONG_DEPTH][1024]) {
    char *abs = platform_canonical_path("modt_long");
    ck_assert_ptr_nonnull(abs);
    char path[1024];
    snprintf(path, sizeof path, "\\\\?\\%s", abs);
    free(abs);
    for (int i = 0; i < LONG_DEPTH; i++) {
        strcat(path, LONG_SEG);
        snprintf(paths[i], sizeof paths[i], "%s", path);
    }
}

// Remove what a run (or a failed earlier run) left, deepest first
static void long_tree_remove(char paths[LONG_DEPTH][1024]) {
    char file[1100];
    for (int i = LONG_DEPTH - 1; i >= 0; i--) {
        snprintf(file, sizeof file, "%s\\lib.lyra", paths[i]);
        remove(file);
        snprintf(file, sizeof file, "%s\\main.lyra", paths[i]);
        remove(file);
        _rmdir(paths[i]);
    }
}

START_TEST(test_windows_verbatim_long_path)
{
    dir("modt_long");
    char paths[LONG_DEPTH][1024];
    long_tree_paths(paths);
    long_tree_remove(paths);
    for (int i = 0; i < LONG_DEPTH; i++) {
        ck_assert_msg(_mkdir(paths[i]) == 0 || errno == EEXIST, "could not create %s (errno %d)", paths[i], errno);
    }
    ck_assert_uint_gt(strlen(paths[LONG_DEPTH - 1]), 300);
    char file[1100];
    snprintf(file, sizeof file, "%s\\lib.lyra", paths[LONG_DEPTH - 1]);
    FILE *f = fopen(file, "wb");
    ck_assert_msg(f != NULL, "could not create the long file");
    fputs("(export x)\n(define x 9)\n", f);
    fclose(f);
    snprintf(file, sizeof file, "%s\\main.lyra", paths[LONG_DEPTH - 1]);
    f = fopen(file, "wb");
    ck_assert_msg(f != NULL, "could not create the long entry file");
    fclose(f);
    Interp in; interp_init(&in);
    module_set_entry_file(&in.gc, in.global, file);
    run(&in, "(import \"lib.lyra\" (x))");
    ASSERT_REPR(&in, "x", "9");
    // Another spelling of the same file (the name's case) is the same module
    run(&in, "(import \"LIB.LYRA\" (x))");
    ck_assert_uint_eq(module_loaded_count(&in.gc, in.global), 1);
    interp_free(&in);
    long_tree_remove(paths);
    cleanup();
}
END_TEST
#endif

static Suite *module_suite(void) {
    Suite *s = suite_create("Module");
    TCase *tc = tcase_create("Module");
    tcase_add_test(tc, test_function_sees_its_own_module);
    tcase_add_test(tc, test_importer_cannot_hijack_module);
    tcase_add_test(tc, test_macro_transformer_sees_its_module);
    tcase_add_test(tc, test_macro_expansion_private_names_known_gap);
    tcase_add_test(tc, test_reexport);
    tcase_add_test(tc, test_import_unexported_is_error);
    tcase_add_test(tc, test_export_anywhere);
    tcase_add_test(tc, test_export_undefined_is_error);
    tcase_add_test(tc, test_module_top_level_only_definitions);
    tcase_add_test(tc, test_import_export_only_at_top_level);
    tcase_add_test(tc, test_module_imports_hoisted);
    tcase_add_test(tc, test_path_relative_to_importing_file);
    tcase_add_test(tc, test_module_loaded_once);
    tcase_add_test(tc, test_one_prelude_shared);
    tcase_add_test(tc, test_shadowed_prelude_macros_stay_in_module);
    tcase_add_test(tc, test_macro_panics_leave_shared_prelude_usable);
    tcase_add_test(tc, test_contexts_and_modules_reuse_prelude);
    tcase_add_test(tc, test_import_cycle_is_error);
    tcase_add_test(tc, test_failed_load_retried);
    tcase_add_test(tc, test_library_import);
    tcase_add_test(tc, test_import_errors);
#ifndef _WIN32
    tcase_add_test(tc, test_import_fifo_does_not_block);
#endif
    tcase_add_test(tc, test_import_too_deeply_nested_file);
#ifdef _WIN32
    tcase_add_test(tc, test_windows_unc_paths);
    tcase_add_test(tc, test_windows_unc_entry_file_imports);
    tcase_add_test(tc, test_windows_verbatim_long_path);
#endif
    tcase_add_test(tc, test_bookkeeping_out_of_reach);
    tcase_add_test(tc, test_spellings_are_one_module);
    tcase_add_test(tc, test_import_export_literals);
    tcase_add_test(tc, test_import_uninterned_library);
    suite_add_tcase(s, tc);
    return s;
}

int main(int argc, char **argv) {
    SRunner *sr = srunner_create(module_suite());
    int failed = run_test_tier(sr, argc, argv);
    srunner_free(sr);
    return failed == 0 ? EXIT_SUCCESS : EXIT_FAILURE;
}
