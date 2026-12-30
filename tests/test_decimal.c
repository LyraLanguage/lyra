// types/decimal.c, the decimal to double conversion that the reader and repr
// share (#367): published hard cases, ties at every binary exponent and the
// limits. Also types/ascii.h, the reader's character classes (#386).
// tests/test_number_fuzz.c checks the reader's literals against the same exact
// reference, and tests/test_parser.c the reader in a decimal-comma locale.

#include <check.h>
#include <ctype.h>
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "exact_float.h"
#include "test_support.h"
#include "types/ascii.h"
#include "types/decimal.h"

static uint64_t text_bits(const char *text) {
    return bits_of_double(decimal_text_to_double(text, strlen(text)));
}

static uint64_t next_random(void) {
    static uint64_t state = 0x367386;
    state ^= state >> 12;
    state ^= state << 25;
    state ^= state >> 27;
    return state * 0x2545F4914F6CDD1DULL;
}

typedef struct {
    const char *text;
    uint64_t bits;
} Literal;

static void check_literals(const Literal *rows, size_t n) {
    for (size_t i = 0; i < n; i++) {
        uint64_t got = text_bits(rows[i].text);
        ck_assert_msg(got == rows[i].bits, "%s: bits %016llx, expected %016llx", rows[i].text,
                      (unsigned long long)got, (unsigned long long)rows[i].bits);
        ck_assert_msg(exact_literal_bits(rows[i].text) == rows[i].bits, "the reference disagrees on %s", rows[i].text);
    }
}
#define CHECK_LITERALS(rows) check_literals(rows, sizeof rows / sizeof rows[0])

// The decimals of 1 to 22 digits that come closest to a tie without being one:
// Tables 1 (just below half) and 2 (just above) of Vern Paxson, "A Program for
// Testing IEEE Decimal-Binary Conversion", 1991,
// https://www.icir.org/vern/papers/testbase-report.pdf. The paper gives no
// bits; these were worked out with exact fractions in Python.
START_TEST(test_paxson_hard_cases)
{
    static const Literal ROWS[] = {
        {"5e+125", 0x5a07a2ecc414a03full},
        {"69e+267", 0x77c0b7cb60c994daull},
        {"999e-026", 0x3b282782afe1869eull},
        {"7861e-034", 0x39afe3544145e9d8ull},
        {"75569e-254", 0x0c35a462d91c6ab3ull},
        {"928609e-261", 0x0afbe2dd66200befull},
        {"9210917e+080", 0x51fda232347e6032ull},
        {"84863171e+114", 0x59406e98f5ec8f37ull},
        {"653777767e+273", 0x7a720223f2b3a881ull},
        {"5232604057e-298", 0x041465b896c24520ull},
        {"27235667517e-109", 0x2b77d41824d64fb2ull},
        {"653532977297e-123", 0x28d925a0aabcdc68ull},
        {"3142213164987e-294", 0x057d3409dfbca26full},
        {"46202199371337e-072", 0x33d28f9edfbd341full},
        {"231010996856685e-073", 0x33c28f9edfbd341full},
        {"9324754620109615e+212", 0x6f43ae60753af6caull},
        {"78459735791271921e+049", 0x4d9dcd0089c1314eull},
        {"272104041512242479e+200", 0x6d13bbb4bf05f087ull},
        {"6802601037806061975e+198", 0x6cf3bbb4bf05f087ull},
        {"20505426358836677347e-221", 0x161012954b6aabbaull},
        {"836168422905420598437e-234", 0x13b20403a628a9caull},
        {"4891559871276714924261e+222", 0x7286ecaf7694a3c7ull},
        {"9e-265", 0x091d05244fe5066aull},
        {"85e-037", 0x38a698ccdc60015aull},
        {"623e+100", 0x554640a62f3a83dfull},
        {"3571e+263", 0x77462644c61d41aaull},
        {"81661e+153", 0x60b7ca8e3d68578eull},
        {"920657e-023", 0x3c653a9985dbde6cull},
        {"4603285e-024", 0x3c553a9985dbde6cull},
        {"87575437e-309", 0x016e07320602056cull},
        {"245540327e+122", 0x5b01b6231e18c5cbull},
        {"6138508175e+120", 0x5ae1b6231e18c5cbull},
        {"83356057653e+193", 0x6a4544e6daee2a18ull},
        {"619534293513e+124", 0x5c210c20303fe0f1ull},
        {"2335141086879e+218", 0x6fc340a1c932c1eeull},
        {"36167929443327e-159", 0x21bce77c2b3328fcull},
        {"609610927149051e-255", 0x0e104273b18918b1ull},
        {"3743626360493413e-165", 0x20e8823a57adbef9ull},
        {"94080055902682397e-242", 0x11364981e39e66caull},
        {"899810892172646163e+283", 0x7e6adf51fa055e03ull},
        {"7120190517612959703e+120", 0x5cc3220dcd5899fdull},
        {"25188282901709339043e-252", 0x0fa4059af3db2a84ull},
        {"308984926168550152811e-052", 0x39640de48676653bull},
        {"6372891218502368041059e+064", 0x51c067047dbb38feull},
    };
    CHECK_LITERALS(ROWS);
}
END_TEST

START_TEST(test_limits)
{
    static const Literal ROWS[] = {
        {"0.0", 0}, {"-0.0", 1ull << 63}, {"0e999999999999999999999", 0}, {"-0.000e-5", 1ull << 63},
        // the largest double, and the tie between it and 2^1024, which is
        // 2^1024 - 2^970
        {"1.7976931348623157e308", 0x7fefffffffffffffull},
        {"179769313486231580793728971405303415079934132710037826936173778980444968292764750946649017977587207096330286416692887910946555547851940402630657488671505820681908902000708383676273854845817711531764475730270069855571366959622842914819860834936475292719074168444365510704342711559699508093042880177904174497792.0", 0x7ff0000000000000ull},
        {"179769313486231580793728971405303415079934132710037826936173778980444968292764750946649017977587207096330286416692887910946555547851940402630657488671505820681908902000708383676273854845817711531764475730270069855571366959622842914819860834936475292719074168444365510704342711559699508093042880177904174497791.9", 0x7fefffffffffffffull},
        {"1e309", 0x7ff0000000000000ull}, {"-1e309", 0xfff0000000000000ull}, {"0.00001e314", 0x7ff0000000000000ull},
        // the smallest normal and the largest subnormal
        {"2.2250738585072014e-308", 0x0010000000000000ull}, {"2.2250738585072011e-308", 0x000fffffffffffffull},
        {"2.225073858507201e-308", 0x000fffffffffffffull},
        // the smallest subnormal, and around half of it
        {"4.9e-324", 1}, {"-5e-324", 1ull << 63 | 1}, {"2.4703282292062328e-324", 1}, {"2.4703282292062327e-324", 0},
        {"9.9e-325", 0}, {"-1e-400", 1ull << 63},
        // the point far from the digits
        {"100000000000000000000000000000000000000000000000000e-50", 0x3ff0000000000000ull},
        {"0.00000000000000000000000000000000000000000000000001e50", 0x3ff0000000000000ull},
        // exponents at the edges of the integer types
        {"1e2147483648", 0x7ff0000000000000ull}, {"1e-2147483649", 0},
        {"1e+9223372036854775807", 0x7ff0000000000000ull}, {"1e9223372036854775808", 0x7ff0000000000000ull},
        {"1e-9223372036854775809", 0}, {"1e18446744073709551617", 0x7ff0000000000000ull},
        {"1e-9999999999999999999", 0}, {"1e00000000000000000000000000001", 0x4024000000000000ull},
    };
    CHECK_LITERALS(ROWS);
}
END_TEST

// Every binary exponent: the exact halfway point rounds to the even neighbour,
// and any digit after it, however far along, or one less in its last place,
// rounds up or down.
START_TEST(test_ties_at_every_exponent)
{
    enum { TAIL = 3000 };
    static char text[sizeof(((ExactDecimal *)0)->digit) + TAIL + 64];
    for (uint64_t e = 0; e < 0x7ff; e++) {
        uint64_t fraction = next_random() >> 12;
        if (e % 16 == 0) fraction = 0xfffffffffffffull;  // the carry into the next exponent
        if (e % 16 == 1) fraction = 0;
        uint64_t b = e << 52 | fraction;
        uint64_t even = b + (b & 1);
        ExactDecimal d;
        exact_halfway(b, &d);

        int n = snprintf(text, sizeof text, "%.1s.%.*s", d.digit, d.len - 1, d.digit + 1);
        snprintf(text + n, sizeof text - (size_t)n, "e%lld", d.point - 1);
        ck_assert_msg(text_bits(text) == even, "tie above bits %016llx", (unsigned long long)b);

        // the last digit isn't zero, so this is below the tie
        text[n - 1]--;
        ck_assert_msg(text_bits(text) == b, "just below the tie above bits %016llx", (unsigned long long)b);
        text[n - 1]++;

        int zeros = e % 8 == 0 ? TAIL : (int)(next_random() % 40);
        memset(text + n, '0', (size_t)zeros);
        snprintf(text + n + zeros, sizeof text - (size_t)(n + zeros), "1e%lld", d.point - 1);
        ck_assert_msg(text_bits(text) == b + 1, "just above the tie above bits %016llx", (unsigned long long)b);
    }
}
END_TEST

// m * 10^exponent, the form repr uses, over the whole range of both.
START_TEST(test_integer_times_power_of_ten)
{
    char text[64];
    for (int i = 0; i < 4000; i++) {
        uint64_t m = next_random() >> (next_random() % 64);
        int exponent = (int)(next_random() % 700) - 360;
        snprintf(text, sizeof text, "%llue%d", (unsigned long long)m, exponent);
        uint64_t got = bits_of_double(decimal_to_double(m, exponent));
        ck_assert_msg(got == exact_literal_bits(text), "%s: bits %016llx", text, (unsigned long long)got);
        ck_assert_msg(got == text_bits(text), "%s differs as text", text);
    }
    ck_assert(decimal_to_double(0, 400) == 0.0);
    ck_assert(isinf(decimal_to_double(1, INT32_MAX)));
    ck_assert(decimal_to_double(UINT64_MAX, INT32_MIN) == 0.0);
}
END_TEST

START_TEST(test_ascii_classes_match_c_locale)
{
    for (int c = -1; c < 256; c++) {  // -1 is EOF, and the lexer's LEX_EOF
        ck_assert_msg(ascii_is_space(c) == !!isspace(c), "space %d", c);
        ck_assert_msg(ascii_is_digit(c) == !!isdigit(c), "digit %d", c);
        ck_assert_msg(ascii_is_letter(c) == !!isalpha(c), "letter %d", c);
        ck_assert_msg(ascii_is_hex_digit(c) == !!isxdigit(c), "hex digit %d", c);
        ck_assert_msg(ascii_is_printable(c) == !!isprint(c), "printable %d", c);
    }
}
END_TEST

static Suite *decimal_suite(void)
{
    Suite *s = suite_create("Decimal");
    TCase *tc = tcase_create("Conversion");
    tcase_add_test(tc, test_paxson_hard_cases);
    tcase_add_test(tc, test_limits);
    tcase_add_test(tc, test_ties_at_every_exponent);
    tcase_add_test(tc, test_integer_times_power_of_ten);
    suite_add_tcase(s, tc);

    TCase *tc_ascii = tcase_create("Ascii");
    tcase_add_test(tc_ascii, test_ascii_classes_match_c_locale);
    suite_add_tcase(s, tc_ascii);
    return s;
}

int main(int argc, char **argv)
{
    SRunner *sr = srunner_create(decimal_suite());
    int failed = run_test_tier(sr, argc, argv);
    srunner_free(sr);
    return failed == 0 ? EXIT_SUCCESS : EXIT_FAILURE;
}
