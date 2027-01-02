// Property tests for values of user-defined types (#409), over generated values.
//
// Each round makes two values as trees in C, the second usually a copy of the first
// with one part changed, and writes them as Lyra code. A comparison of the trees,
// which knows nothing of the interpreter, says what these must give:
//
//  1. `=` agrees with it in both directions, whichever way a value was made: by a
//     call, with `apply`, with a field set by `assoc`, or from a dict or set whose
//     entries were written in another order, and with 0.0 for -0.0.
//  2. Set membership agrees with `=`, so equal values hash alike.
//  3. The text `repr` gives evaluates to an equal value, which prints as that text.
//  4. A value written as a `match` pattern matches exactly the values equal to it.
//  5. `<`, `<=`, `>` and `>=` agree with it, on a type that derives Order.
//  6. A dict with such values as keys holds what was put in it: a reference, searched
//     with that comparison, says what `get` and `count` give after many `assoc`s
//     and `dissoc`s, and a set made from the keys has as many members.
//
// The values mix constructors of two types with lists, dicts, sets and atoms at any
// depth. Seeded; a failure prints the seed, the round and the code, and the hash key
// of the run, which decides the shape of the dicts. Set LYRA_HASH_SEED to it to see
// the failure again.
//
// Printing of values without types is in test_repr_props.c, and which `match`es are
// complete is checked at random in test_match_types.c.

#include <check.h>
#include <inttypes.h>
#include <setjmp.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <utstring.h>
#include "builtins/module.h"
#include "eval/body.h"
#include "gc/gc.h"
#include "panic/panic.h"
#include "platform/platform_random.h"
#include "reader/parser.h"
#include "test_support.h"
#include "types/repr.h"
#include "types/value.h"

#ifdef LYRA_GC_STRESS
#define ROUNDS 15
#define ROUNDS_HEAVY 100
#define KEY_ROUNDS 2
#define KEY_ROUNDS_HEAVY 10
#else
#define ROUNDS 400
#define ROUNDS_HEAVY 2000
#define KEY_ROUNDS 50
#define KEY_ROUNDS_HEAVY 400
#endif

static const char TYPES[] =
        "(type Tree (Leaf) (Node l r) (Tag name (inner Tree)) (Wide a b c) (deriving Eq Hash Repr Order))"
        "(type Box (Leaf2) (Box x) (deriving Eq Hash Repr))";

typedef struct Constructor {
    const char *name;
    int count;
    const char *fields[3];
} Constructor;

// The first TREE_COUNT are Tree's, in its order
#define TREE_COUNT 4
#define CONSTRUCTOR_COUNT 6
static const Constructor constructors[CONSTRUCTOR_COUNT] = {
        {"Leaf", 0, {NULL}},     {"Node", 2, {"l", "r"}}, {"Tag", 2, {"name", "inner"}},
        {"Wide", 3, {"a", "b", "c"}}, {"Leaf2", 0, {NULL}},    {"Box", 1, {"x"}},
};

// Atoms with the same `value` are equal, and no others.
static const struct {
    const char *text;
    int value;
} atoms[] = {
        {"0", 0},   {"1", 1},    {"-9223372036854775808", 2}, {"0.0", 3},  {"-0.0", 3},     {"1.0", 4},      {"inf", 5},
        {"\"\"", 6}, {"\"a\"", 7}, {"\"a\\0b\"", 8},             {"'a", 9}, {"'@\"true\"", 10}, {"'@\"a b\"", 11}, {"true", 12},
        {"false", 13}, {"'Leaf", 14}, {"\"Leaf\"", 15},
};
#define ATOM_COUNT ((int)(sizeof atoms / sizeof atoms[0]))

// ---- Values as trees ---------------------------------------------------------------

typedef enum Kind { ATOM, LIST, DICT, SET, RECORD } Kind;

// A dict's keys and a set's members are atoms no two of which are equal; `parts` holds
// a dict's values.
typedef struct Tree {
    Kind kind;
    int which;  // the atom, or the constructor
    int count;
    int keys[3];
    struct Tree *parts[3];
} Tree;

static Tree trees[10000];
static int tree_count;
static uint64_t random_state;

static int below(int n) {  // xorshift64*
    random_state ^= random_state >> 12;
    random_state ^= random_state << 25;
    random_state ^= random_state >> 27;
    return (int)((uint32_t)((random_state * 0x2545F4914F6CDD1DULL) >> 32) % (uint32_t)n);
}

static Tree *new_tree(Kind kind, int which, int count) {
    ck_assert_int_lt(tree_count, (int)(sizeof trees / sizeof trees[0]));
    Tree *tree = &trees[tree_count++];
    *tree = (Tree){kind, which, count, {0}, {NULL}};
    return tree;
}

static Tree *random_tree(int depth) {
    int pick = below(10);
    if (depth == 0 || pick < 2) return new_tree(ATOM, below(ATOM_COUNT), 0);
    Tree *tree;
    if (pick < 4) {
        tree = new_tree(LIST, 0, below(4));
    } else if (pick < 6) {
        tree = new_tree(pick == 4 ? DICT : SET, 0, below(4));
        for (int i = 0; i < tree->count; i++) {
            // One in each third, so that no two are equal
            do tree->keys[i] = below(ATOM_COUNT);
            while (atoms[tree->keys[i]].value % 3 != i);
        }
    } else {
        int which = below(CONSTRUCTOR_COUNT);
        tree = new_tree(RECORD, which, constructors[which].count);
    }
    for (int i = 0; tree->kind != SET && i < tree->count; i++) tree->parts[i] = random_tree(depth - 1);
    return tree;
}

// Values of Tree with an order: a field is always an int in one position, and a
// Tree in the others.
static Tree *random_ordered_tree(int depth) {
    int which = depth == 0 ? 0 : below(TREE_COUNT);
    Tree *tree = new_tree(RECORD, which, constructors[which].count);
    for (int i = 0; i < tree->count; i++) {
        tree->parts[i] = i == 0 ? new_tree(ATOM, below(3), 0) : random_ordered_tree(depth - 1);
    }
    return tree;
}

static Tree *copy_changed(Tree *tree, bool ordered) {
    int i = tree->count == 0 || tree->kind == SET ? -1 : below(tree->count + 1) - 1;
    if (i < 0) {
        if (!ordered) return random_tree(1);
        return tree->kind == ATOM ? new_tree(ATOM, below(3), 0) : random_ordered_tree(1);
    }
    Tree *copy = new_tree(tree->kind, tree->which, tree->count);
    memcpy(copy->keys, tree->keys, sizeof copy->keys);
    memcpy(copy->parts, tree->parts, sizeof copy->parts);
    copy->parts[i] = copy_changed(tree->parts[i], ordered);
    return copy;
}

static int find_key(const Tree *tree, int key) {
    for (int i = 0; i < tree->count; i++) {
        if (atoms[tree->keys[i]].value == atoms[key].value) return i;
    }
    return -1;
}

static bool same(const Tree *a, const Tree *b) {
    if (a->kind != b->kind || a->count != b->count) return false;
    if (a->kind == ATOM) return atoms[a->which].value == atoms[b->which].value;
    if (a->which != b->which) return false;
    for (int i = 0; i < a->count; i++) {
        int j = a->kind == DICT || a->kind == SET ? find_key(b, a->keys[i]) : i;
        if (j < 0 || (a->kind != SET && !same(a->parts[i], b->parts[j]))) return false;
    }
    return true;
}

static int order(const Tree *a, const Tree *b) {
    if (a->kind == ATOM) {
        static const int rank[] = {1, 2, 0};  // 0, 1 and the least int
        return rank[a->which] - rank[b->which];
    }
    if (a->which != b->which) return a->which - b->which;
    for (int i = 0; i < a->count; i++) {
        int result = order(a->parts[i], b->parts[i]);
        if (result != 0) return result;
    }
    return 0;
}

// ---- Writing them as code ------------------------------------------------------------

static bool swap_zeros;  // write 0.0 for -0.0 and the other way round

static const char *atom_text(int atom) {
    bool is_zero = atoms[atom].value == 3;
    return is_zero && swap_zeros ? atoms[atom].text[0] == '-' ? "0.0" : "-0.0" : atoms[atom].text;
}

static void write_value(UT_string *out, const Tree *tree);

static void write_entries(UT_string *out, const Tree *tree) {
    int first = tree->count > 0 ? below(tree->count) : 0;
    for (int n = 0; n < tree->count; n++) {
        int i = (first + n) % tree->count;
        if (tree->kind == SET) {
            utstring_printf(out, " %s", atom_text(tree->keys[i]));
            continue;
        }
        utstring_printf(out, " (%s", atom_text(tree->keys[i]));
        write_value(out, tree->parts[i]);
        utstring_printf(out, ")");
    }
}

// As an expression, with a space before it.
static void write_value(UT_string *out, const Tree *tree) {
    if (tree->kind == ATOM) {
        utstring_printf(out, " %s", atom_text(tree->which));
        return;
    }
    if (tree->kind == DICT || tree->kind == SET) {
        utstring_printf(out, tree->kind == DICT ? " (dict" : " (set");
        write_entries(out, tree);
        utstring_printf(out, ")");
        return;
    }
    const Constructor *constructor = &constructors[tree->which];
    int way = tree->kind == RECORD ? below(6) : 0;
    int replaced = way == 1 && tree->count > 0 ? below(tree->count) : -1;
    if (replaced >= 0) utstring_printf(out, " (assoc");
    if (way == 2) utstring_printf(out, " (apply %s (list", constructor->name);
    else utstring_printf(out, " (%s", tree->kind == LIST ? "list" : constructor->name);
    for (int i = 0; i < tree->count; i++) {
        if (i == replaced) utstring_printf(out, " 'old");
        else write_value(out, tree->parts[i]);
    }
    utstring_printf(out, way == 2 ? "))" : ")");
    if (replaced >= 0) {
        utstring_printf(out, " '%s", constructor->fields[replaced]);
        write_value(out, tree->parts[replaced]);
        utstring_printf(out, ")");
    }
}

// As a pattern that matches only values equal to it, with a space before it.
static void write_pattern(UT_string *out, const Tree *tree) {
    if (tree->kind == DICT || tree->kind == SET) {
        utstring_printf(out, tree->kind == DICT ? " ,(dict" : " ,(set");
        write_entries(out, tree);
    } else if (tree->kind == ATOM) {
        utstring_printf(out, " %s", atoms[tree->which].text);
        return;
    } else {
        utstring_printf(out, " (%s", tree->kind == RECORD ? constructors[tree->which].name : "");
        for (int i = 0; i < tree->count; i++) write_pattern(out, tree->parts[i]);
    }
    utstring_printf(out, ")");
}

// ---- The hash key -------------------------------------------------------------------

// Lyra draws a random hash key for each process. Draw a seed for it here instead,
// unless the caller has set one, so that a failure can name it. Before the first hash.
static void choose_hash_seed(void) {
    const char *given = getenv("LYRA_HASH_SEED");
    if (given != NULL && given[0] != '\0') return;
    uint32_t seed = 0;
    platform_random_bytes(&seed, sizeof seed);
    char text[16];
    snprintf(text, sizeof text, "%" PRIu32, seed);
#ifdef _WIN32
    _putenv_s("LYRA_HASH_SEED", text);
#else
    setenv("LYRA_HASH_SEED", text, 1);
#endif
}

// ---- Checking -----------------------------------------------------------------------------

// Run the forms of `code` and check the last one's repr.
static void check_code(GC *gc, Closure *global, const char *code, const char *expected, uint64_t seed, int round) {
    static char got[500];
    volatile bool panicked = true;
    size_t roots = gc_root_depth(gc);
    PanicHandler handler;
    panic_push(&handler, gc);
    if (setjmp(handler.env) == 0) {
        ParseSource source;
        parse_source_init(&source, code, strlen(code));
        ParseStatus status;
        Value *form;
        got[0] = '\0';
        while ((form = parse_next(gc, &source, &status, NULL)) != NULL && status == PARSE_OK) {
            Value *result = eval_top_level(gc, global, form);
            snprintf(got, sizeof got, "%s", utstring_body(repr(gc, result)));
        }
        panic_pop(&handler);
        panicked = false;
    } else {
        snprintf(got, sizeof got, "%s", panic_message());
    }
    gc_root_restore(gc, roots);
    bool ok = !panicked && strcmp(got, expected) == 0;
    // Check cuts its message at 512 characters on Windows, so print all of the code first.
    if (!ok) fprintf(stderr, "%s\n", code);
    ck_assert_msg(ok, "LYRA_HASH_SEED=%s, seed %llu, round %d: expected %s, got %s%s from\n%s",
                  getenv("LYRA_HASH_SEED"), (unsigned long long)seed, round, expected, panicked ? "the panic " : "", got, code);
}

static const char *yes_no(bool value) { return value ? "true" : "false"; }

static void run_properties(uint64_t seed, int rounds) {
    random_state = seed;
    GC gc;
    gc_init(&gc);
    Closure *global = module_new_program(&gc);
    GC_ROOT(&gc, global);
    check_code(&gc, global, TYPES, "()", seed, -1);
    int equal = 0, unequal = 0, less = 0;
    UT_string code;
    utstring_init(&code);
    char expected[200];
    for (int round = 0; round < rounds; round++) {
        tree_count = 0;
        Tree *a = random_tree(4);
        int pick = below(8);
        Tree *b = pick == 0 ? random_tree(3) : pick < 3 ? a : copy_changed(a, false);
        bool is_same = same(a, b);
        *(is_same ? &equal : &unequal) += 1;
        utstring_clear(&code);
        utstring_printf(&code, "(let ((a");
        write_value(&code, a);
        utstring_printf(&code, ") (again");
        swap_zeros = true;
        write_value(&code, a);
        swap_zeros = false;
        utstring_printf(&code, ") (b");
        write_value(&code, b);
        // In a list, since a list alone prints as data
        utstring_printf(&code, ")) (list (= a again) (= a b) (= b a) (contains (set a) again) (contains (set a) b)"
                               " (= (Box a) (%%eval-string (repr (Box a)))) (= (repr a) (repr (get (%%eval-string (repr (Box a))) 'x))) (match a (");
        write_pattern(&code, a);
        utstring_printf(&code, " true) (_ false)) (match a (");
        write_pattern(&code, b);
        utstring_printf(&code, " true) (_ false))))");
        const char *s = yes_no(is_same);
        snprintf(expected, sizeof expected, "(true %s %s true %s true true true %s)", s, s, s, s);
        check_code(&gc, global, utstring_body(&code), expected, seed, round);

        a = random_ordered_tree(3);
        b = below(3) == 0 ? random_ordered_tree(3) : copy_changed(a, true);
        int ordered = order(a, b);
        less += ordered < 0;
        utstring_clear(&code);
        utstring_printf(&code, "(let ((a");
        write_value(&code, a);
        utstring_printf(&code, ") (b");
        write_value(&code, b);
        utstring_printf(&code, ")) (list (< a b) (<= a b) (> a b) (>= a b)))");
        snprintf(expected, sizeof expected, "(%s %s %s %s)", yes_no(ordered < 0), yes_no(ordered <= 0),
                 yes_no(ordered > 0), yes_no(ordered >= 0));
        check_code(&gc, global, utstring_body(&code), expected, seed, round);
    }
    utstring_done(&code);
    gc_free_all(&gc);
    // Otherwise the checks prove little
    ck_assert_int_gt(equal, 0);
    ck_assert_int_gt(unequal, 0);
    ck_assert_int_gt(less, 0);
}

// Each round fills a dict, usually with more keys than the 32 places of a node of the
// trie, and then asks for them, written another way.
#define KEYS 120
#define PROBES 12

static void run_dict_keys(uint64_t seed, int rounds) {
    random_state = seed;
    GC gc;
    gc_init(&gc);
    Closure *global = module_new_program(&gc);
    GC_ROOT(&gc, global);
    check_code(&gc, global, TYPES, "()", seed, -1);
    check_code(&gc, global, "(fn fill (d steps) (match steps (() d) (((key value) *rest)"
                            " (fill (if (= value -1) (dissoc d key) (assoc d key value)) rest))))", "<function>", seed, -1);
    int replaced = 0, removed = 0, absent = 0;
    UT_string code;
    utstring_init(&code);
    for (int round = 0; round < rounds; round++) {
        tree_count = 0;
        // Every key there has been, no two of them equal, with its value now or -1
        Tree *keys[KEYS];
        int values[KEYS], key_count = 0, size = 0;
        utstring_clear(&code);
        utstring_printf(&code, "(let ((d (fill (dict) (list");
        for (int step = 0; step < KEYS; step++) {
            Tree *key = random_tree(1 + below(3));
            if (key_count > 0 && below(3) == 0) key = keys[below(key_count)];
            else if (key_count > 0 && below(3) == 0) key = copy_changed(keys[below(key_count)], false);
            int value = below(5) == 0 ? -1 : step, i = 0;
            while (i < key_count && !same(keys[i], key)) i++;
            if (i == key_count) {
                keys[key_count] = key;
                values[key_count++] = -1;
            }
            replaced += values[i] >= 0 && value >= 0;
            removed += values[i] >= 0 && value < 0;
            size += (value >= 0) - (values[i] >= 0);
            values[i] = value;
            utstring_printf(&code, " (list");
            write_value(&code, key);
            utstring_printf(&code, " %d)", value);
        }
        utstring_printf(&code, ")))) (list (count d) (count (apply set (keys d)))");
        char expected[300];
        int n = snprintf(expected, sizeof expected, "(%d %d", size, size);
        swap_zeros = true;
        for (int probe = 0; probe < PROBES; probe++) {
            Tree *key = keys[below(key_count)];
            if (below(3) == 0) key = copy_changed(key, false);
            int i = 0;
            while (i < key_count && !same(keys[i], key)) i++;
            int value = i < key_count ? values[i] : -1;
            absent += value < 0;
            utstring_printf(&code, " (get d");
            write_value(&code, key);
            utstring_printf(&code, " -1)");
            n += snprintf(expected + n, sizeof expected - (size_t)n, " %d", value);
        }
        swap_zeros = false;
        utstring_printf(&code, "))");
        snprintf(expected + n, sizeof expected - (size_t)n, ")");
        check_code(&gc, global, utstring_body(&code), expected, seed, round);
    }
    utstring_done(&code);
    gc_free_all(&gc);
    // Otherwise the checks prove little
    ck_assert_int_gt(replaced, 0);
    ck_assert_int_gt(removed, 0);
    ck_assert_int_gt(absent, 0);
}

START_TEST(test_typed_values_as_keys) {
    run_dict_keys(0x489, KEY_ROUNDS);
}
END_TEST

START_TEST(test_typed_values_as_keys_long) {
    for (uint64_t seed = 1; seed <= 4; seed++) run_dict_keys(seed * 104729, KEY_ROUNDS_HEAVY);
}
END_TEST

START_TEST(test_typed_value_properties) {
    run_properties(0x409, ROUNDS);
}
END_TEST

START_TEST(test_typed_value_properties_long) {
    for (uint64_t seed = 1; seed <= 4; seed++) run_properties(seed * 104729, ROUNDS_HEAVY);
}
END_TEST

static Suite *type_props_suite(void) {
    Suite *s = suite_create("TypeProperties");
    TCase *tc = tcase_create("Properties");
    tcase_set_timeout(tc, 120);
    tcase_add_test(tc, test_typed_value_properties);
    tcase_add_test(tc, test_typed_values_as_keys);
    suite_add_tcase(s, tc);

    TCase *heavy = tcase_create("PropertiesHeavy");
    tcase_set_tags(heavy, TEST_TIER_HEAVY);
    tcase_set_timeout(heavy, 1200);
    tcase_add_test(heavy, test_typed_value_properties_long);
    tcase_add_test(heavy, test_typed_values_as_keys_long);
    suite_add_tcase(s, heavy);
    return s;
}

int main(int argc, char **argv) {
    choose_hash_seed();
    SRunner *sr = srunner_create(type_props_suite());
    int failed = run_test_tier(sr, argc, argv);
    srunner_free(sr);
    return failed == 0 ? EXIT_SUCCESS : EXIT_FAILURE;
}
