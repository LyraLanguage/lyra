// Regression test: windows.h and types/value.h must be able to share a
// translation unit. value.h's enum constants used to be named INT, FLOAT and
// BOOLEAN, which collide with windows.h typedefs; this file failing to
// compile under MSVC is the failure mode. Off Windows it just checks the
// constants exist.
#include <check.h>
#ifdef _WIN32
#include <windows.h>
#endif
#include "types/value.h"
#include "test_support.h"

START_TEST(test_value_h_coexists_with_windows_h) {
    ValueType t = TYPE_INT;
#ifdef _WIN32
    // Use the windows.h typedefs next to the Lyra constants.
    INT win_int = 1;
    FLOAT win_float = 1.0f;
    BOOLEAN win_bool = TRUE;
    ck_assert_int_eq(win_int, 1);
    ck_assert(win_float == 1.0f);
    ck_assert(win_bool);
#endif
    ck_assert_int_ne(t, TYPE_FLOAT);
    ck_assert_int_ne(TYPE_BOOLEAN, TYPE_STRING);
}
END_TEST

int main(int argc, char **argv) {
    Suite *s = suite_create("WindowsHeaders");
    TCase *tc = tcase_create("coexist");
    tcase_add_test(tc, test_value_h_coexists_with_windows_h);
    suite_add_tcase(s, tc);
    SRunner *sr = srunner_create(s);
    int failed = run_test_tier(sr, argc, argv);
    srunner_free(sr);
    return failed == 0 ? 0 : 1;
}
