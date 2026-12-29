// platform_console_use_utf8: on Windows with a console attached, switches the
// output code page to UTF-8 and restores it. A CI runner may have no console
// (GetConsoleOutputCP() == 0); the test then skips. Elsewhere the function is
// a no-op.
#include <check.h>
#include <stdio.h>
#include "platform/platform_console.h"
#include "test_support.h"
#ifdef _WIN32
#include <windows.h>
#endif

START_TEST(test_use_utf8_then_restore) {
#ifdef _WIN32
    UINT original = GetConsoleOutputCP();
    if (original == 0 || original == CP_UTF8) {
        fprintf(stderr, "test_platform_console: skipped (%s)\n",
                original == 0 ? "no console attached" : "console already UTF-8");
        return;
    }
    ck_assert(platform_console_use_utf8());
    ck_assert_uint_eq(GetConsoleOutputCP(), CP_UTF8);
    ck_assert(platform_console_use_utf8());  // idempotent
    platform_console_restore();
    ck_assert_uint_eq(GetConsoleOutputCP(), original);
#else
    ck_assert(!platform_console_use_utf8());  // no-op elsewhere
    platform_console_restore();
#endif
}
END_TEST

int main(int argc, char **argv) {
    Suite *s = suite_create("PlatformConsole");
    TCase *tc = tcase_create("utf8");
    tcase_add_test(tc, test_use_utf8_then_restore);
    suite_add_tcase(s, tc);
    SRunner *sr = srunner_create(s);
    int failed = run_test_tier(sr, argc, argv);
    srunner_free(sr);
    return failed == 0 ? 0 : 1;
}
