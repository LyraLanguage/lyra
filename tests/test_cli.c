// Unit tests for command-line splitting (cli_parse), (command-line-args) and
// the argument checks of (exit). The process-level behavior (real exit codes,
// the actual argv) is covered by tests/cli_process_test.cmake.
#include <check.h>
#include <stdbool.h>
#include <string.h>
#include "cli/cli.h"
#include "eval/eval.h"
#include "eval/body.h"
#include "reader/parser.h"
#include "builtins/prelude.h"
#include "eval/closure.h"
#include "gc/gc.h"
#include "panic/panic.h"
#include "cli/program_args.h"
#include "types/repr.h"
#include "types/value.h"
#include "test_support.h"

#define PARSE(opts, ...)                                                       \
    char *argv_[] = {"lyra", __VA_ARGS__};                                     \
    CliOptions opts = cli_parse((int)(sizeof(argv_) / sizeof(argv_[0])), argv_)

// Assert the program args are exactly `expected` (NULL-terminated list).
static void assert_args(const CliOptions *o, const char *const *expected) {
    int n = 0;
    while (expected[n]) n++;
    ck_assert_int_eq(o->program_argc, n);
    for (int i = 0; i < n; i++) {
        ck_assert_str_eq(o->program_args[i], expected[i]);
    }
}

START_TEST(test_no_args_is_repl) {
    char *argv_[] = {"lyra"};
    CliOptions o = cli_parse(1, argv_);
    ck_assert_int_eq(o.mode, CLI_REPL);
    const char *expected[] = {"", NULL};
    assert_args(&o, expected);
    cli_free(&o);
}
END_TEST

START_TEST(test_file_and_args) {
    PARSE(o, "build.lyra", "a", "b");
    ck_assert_int_eq(o.mode, CLI_FILE);
    ck_assert_str_eq(o.source, "build.lyra");
    const char *expected[] = {"build.lyra", "a", "b", NULL};
    assert_args(&o, expected);
    cli_free(&o);
}
END_TEST

START_TEST(test_flags_after_file_belong_to_program) {
    PARSE(o, "x.lyra", "-c", "code", "-h", "--");
    ck_assert_int_eq(o.mode, CLI_FILE);
    const char *expected[] = {"x.lyra", "-c", "code", "-h", "--", NULL};
    assert_args(&o, expected);
    cli_free(&o);
}
END_TEST

START_TEST(test_double_dash_allows_dashed_file) {
    PARSE(o, "--", "-weird.lyra", "a", "b");
    ck_assert_int_eq(o.mode, CLI_FILE);
    ck_assert_str_eq(o.source, "-weird.lyra");
    const char *expected[] = {"-weird.lyra", "a", "b", NULL};
    assert_args(&o, expected);
    cli_free(&o);
}
END_TEST

START_TEST(test_trailing_double_dash_is_repl) {
    PARSE(o, "--");
    ck_assert_int_eq(o.mode, CLI_REPL);
    cli_free(&o);
}
END_TEST

START_TEST(test_command_mode) {
    PARSE(o, "-c", "(+ 1 2)", "x", "-y");
    ck_assert_int_eq(o.mode, CLI_COMMAND);
    ck_assert_str_eq(o.source, "(+ 1 2)");
    const char *expected[] = {"-c", "x", "-y", NULL};
    assert_args(&o, expected);
    cli_free(&o);
}
END_TEST

START_TEST(test_command_mode_without_args) {
    PARSE(o, "-c", "1");
    ck_assert_int_eq(o.mode, CLI_COMMAND);
    const char *expected[] = {"-c", NULL};
    assert_args(&o, expected);
    cli_free(&o);
}
END_TEST

START_TEST(test_help_and_errors) {
    {
        PARSE(o, "-h");
        ck_assert_int_eq(o.mode, CLI_HELP);
    }
    {
        PARSE(o, "--help");
        ck_assert_int_eq(o.mode, CLI_HELP);
    }
    {
        PARSE(o, "-c");
        ck_assert_int_eq(o.mode, CLI_ERROR);
        ck_assert_ptr_null(o.error_arg);
    }
    {
        PARSE(o, "-x", "file.lyra");
        ck_assert_int_eq(o.mode, CLI_ERROR);
        ck_assert_str_eq(o.error_arg, "-x");
    }
}
END_TEST

// A lone "-" is a file name, not a flag.
START_TEST(test_lone_dash_is_a_file) {
    PARSE(o, "-");
    ck_assert_int_eq(o.mode, CLI_FILE);
    cli_free(&o);
}
END_TEST

// `doc` as the first argument is the documentation subcommand.
START_TEST(test_doc_subcommand) {
    {
        PARSE(o, "doc", "foldl");
        ck_assert_int_eq(o.mode, CLI_DOC);
        ck_assert_int_eq(o.doc_action, CLI_DOC_NAME);
        ck_assert_str_eq(o.doc_arg, "foldl");
        cli_free(&o);
    }
    {
        PARSE(o, "doc", "-");  // a name may start with a dash
        ck_assert_int_eq(o.doc_action, CLI_DOC_NAME);
        ck_assert_str_eq(o.doc_arg, "-");
        cli_free(&o);
    }
    {
        PARSE(o, "doc", "--all");
        ck_assert_int_eq(o.mode, CLI_DOC);
        ck_assert_int_eq(o.doc_action, CLI_DOC_ALL);
        cli_free(&o);
    }
    {
        PARSE(o, "doc", "--markdown", "out");
        ck_assert_int_eq(o.doc_action, CLI_DOC_MARKDOWN);
        ck_assert_str_eq(o.doc_arg, "out");
        cli_free(&o);
    }
    {
        PARSE(o, "doc");
        ck_assert_int_eq(o.mode, CLI_ERROR);
        cli_free(&o);
    }
    {
        PARSE(o, "doc", "a", "b");
        ck_assert_int_eq(o.mode, CLI_ERROR);
        cli_free(&o);
    }
    {
        PARSE(o, "doc", "--markdown");
        ck_assert_int_eq(o.mode, CLI_ERROR);
        cli_free(&o);
    }
    {
        // Only as the first argument: after `--`, or after a script, it's ordinary.
        PARSE(o, "--", "doc");
        ck_assert_int_eq(o.mode, CLI_FILE);
        ck_assert_str_eq(o.source, "doc");
        cli_free(&o);
    }
    {
        PARSE(o, "x.lyra", "doc");
        ck_assert_int_eq(o.mode, CLI_FILE);
        cli_free(&o);
    }
}
END_TEST

// ---- (command-line-args) and (exit) ------------------------------------

static const char *eval_repr(GC *gc, Closure *closure, const char *input) {
    Value *result = eval_top_level(gc, closure, parse(gc, input));
    ck_assert_ptr_nonnull(result);
    return utstring_body(repr(gc, result));
}

START_TEST(test_command_line_args_default_and_set) {
    GC gc;
    gc_init(&gc);
    Closure *closure = make_closure(&gc, NULL);
    GC_ROOT(&gc, closure);
    prelude(&gc, closure);

    // Before main sets anything: the REPL's single empty string.
    ck_assert_str_eq(eval_repr(&gc, closure, "(command-line-args)"), "(\"\")");

    char *argv[] = {"build.lyra", "a b", "h\xC3\xA9llo", ""};
    program_args_set(4, argv);
    ck_assert_str_eq(eval_repr(&gc, closure, "(command-line-args)"),
                     "(\"build.lyra\" \"a b\" \"h\xC3\xA9llo\" \"\")");
    ck_assert_str_eq(eval_repr(&gc, closure, "(count (command-line-args))"), "4");

    // A fresh list each call, so one caller can't see another's changes.
    Value *first = eval_top_level(&gc, closure, parse(&gc, "(command-line-args)"));
    GC_ROOT(&gc, first);  // held while the second list is built
    Value *second = eval_top_level(&gc, closure, parse(&gc, "(command-line-args)"));
    ck_assert_ptr_ne(first, second);
    ck_assert_ptr_ne(first->data.as_cons, second->data.as_cons);

    gc_free_all(&gc);
}
END_TEST

static bool panics(GC *gc, Closure *closure, const char *input) {
    Value *parsed = parse(gc, input);
    ck_assert_ptr_nonnull(parsed);
    PanicHandler handler;
    panic_push(&handler, gc);
    if (setjmp(handler.env) == 0) {
        eval_top_level(gc, closure, parsed);
        panic_pop(&handler);
        return false;
    }
    return true;
}

START_TEST(test_exit_and_args_bad_arguments) {
    GC gc;
    gc_init(&gc);
    Closure *closure = make_closure(&gc, NULL);
    GC_ROOT(&gc, closure);
    prelude(&gc, closure);

    ck_assert(panics(&gc, closure, "(exit \"1\")"));
    ck_assert_str_eq(panic_message(), "exit expects an int exit status, but got \"1\"");
    ck_assert(panics(&gc, closure, "(exit 1.5)"));
    ck_assert_str_eq(panic_message(), "exit expects an int exit status, but got 1.5");
    ck_assert(panics(&gc, closure, "(exit 1 2)"));
    ck_assert_str_eq(panic_message(), "exit expects at most 1 argument, but got 2");
    // Cut to a C int, 2^32 would be 0: success (#398). 2^32 + 1 goes first: if
    // it is cut, this process exits with 1, which ctest sees without a fork.
    ck_assert(panics(&gc, closure, "(exit 4294967297)"));
    ck_assert_str_eq(panic_message(), "exit expects an exit status from -2147483648 to 2147483647, but got 4294967297");
    ck_assert(panics(&gc, closure, "(exit 4294967296)"));
    ck_assert_str_eq(panic_message(), "exit expects an exit status from -2147483648 to 2147483647, but got 4294967296");
    ck_assert(panics(&gc, closure, "(exit -4294967296)"));
    ck_assert_str_eq(panic_message(), "exit expects an exit status from -2147483648 to 2147483647, but got -4294967296");
    ck_assert(panics(&gc, closure, "(command-line-args 1)"));
    ck_assert_str_eq(panic_message(), "command-line-args expects exactly 0 arguments, but got 1");

    gc_free_all(&gc);
}
END_TEST

int main(int argc, char **argv) {
    Suite *s = suite_create("Cli");
    TCase *tc = tcase_create("Cli");
    tcase_add_test(tc, test_no_args_is_repl);
    tcase_add_test(tc, test_file_and_args);
    tcase_add_test(tc, test_flags_after_file_belong_to_program);
    tcase_add_test(tc, test_double_dash_allows_dashed_file);
    tcase_add_test(tc, test_trailing_double_dash_is_repl);
    tcase_add_test(tc, test_command_mode);
    tcase_add_test(tc, test_command_mode_without_args);
    tcase_add_test(tc, test_help_and_errors);
    tcase_add_test(tc, test_lone_dash_is_a_file);
    tcase_add_test(tc, test_doc_subcommand);
    tcase_add_test(tc, test_command_line_args_default_and_set);
    tcase_add_test(tc, test_exit_and_args_bad_arguments);
    suite_add_tcase(s, tc);
    SRunner *sr = srunner_create(s);
    int failed = run_test_tier(sr, argc, argv);
    srunner_free(sr);
    return failed == 0 ? 0 : 1;
}
