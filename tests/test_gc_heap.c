// The GC's heap (src/gc/heap.h): cells and blocks, closures' tables, what
// happens to memory after a peak, and that a use after free is still caught
// (freed objects are poisoned, quarantined, and reported when marked or
// written).
#include <check.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "eval/closure.h"
#include "gc/gc.h"
#include "gc/heap.h"
#include "types/champ.h"
#include "types/list.h"
#include "test_support.h"

// Every test drives the collector itself: collection during allocation is off,
// and `collect` runs until freed cells are out of quarantine (GC_QUARANTINE).
static GC gc;

static void setup(void) {
    gc_init(&gc);
    gc_set_auto_collect(&gc, false);
}

static void teardown(void) {
    gc_free_all(&gc);
}

static void collect(void) {
    for (int i = 0; i <= GC_QUARANTINE; i++) gc_collect(&gc, NULL);
}

static Value *new_int(int n) {
    return gc_alloc_value(&gc, TYPE_INT, (ValueData){.as_int = n});
}

// A GC object of any size: a trie node with empty bitmaps, so the collector
// follows none of its slots and the test may fill them with what it likes.
static ChampNode *new_blob(size_t slots) {
    ChampNode *node = gc_alloc_champ_node(&gc, slots);
    for (size_t i = 0; i < slots; i++) {  // no ck_assert per word: Check is slow
        if (node->slots[i] != NULL) ck_abort_msg("new object isn't zeroed at slot %zu", i);
    }
    return node;
}

static uintptr_t blob_word(size_t serial, size_t i) {
    return (uintptr_t)(serial * 2654435761u + i);
}

static uint32_t next_random(uint32_t *state) {
    *state ^= *state << 13;
    *state ^= *state >> 17;
    *state ^= *state << 5;
    return *state;
}

// Random allocations of every size, small and large, dropped at random. Live
// objects never overlap or change, and exactly the dropped ones are freed.
#define LIVE 500
START_TEST(test_random_allocations)
{
    static struct { ChampNode *node; size_t slots, serial; } live[LIVE];
    memset(live, 0, sizeof live);
    for (size_t i = 0; i < LIVE; i++) GC_ROOT(&gc, live[i].node);
    uint32_t seed = 411;
    size_t steps = GC_QUARANTINE > 2 ? 10000 : 30000;
    for (size_t step = 1; step <= steps; step++) {
        size_t k = next_random(&seed) % LIVE;
        if (next_random(&seed) % 4 == 0) {
            live[k].node = NULL;
        } else {
            size_t slots = next_random(&seed) % (next_random(&seed) % 8 == 0 ? 400 : 12);
            live[k].node = new_blob(slots);
            live[k].slots = slots;
            live[k].serial = step;
            ck_assert_uint_eq((uintptr_t)live[k].node % GC_GRANULE, 0);
            for (size_t i = 0; i < slots; i++) live[k].node->slots[i] = (void *)blob_word(step, i);
        }
        if (step % 1000 == 0) {
            collect();
            size_t count = 0;
            for (size_t j = 0; j < LIVE; j++) {
                if (live[j].node == NULL) continue;
                count++;
                for (size_t i = 0; i < live[j].slots; i++) {
                    if ((uintptr_t)live[j].node->slots[i] != blob_word(live[j].serial, i)) {
                        ck_abort_msg("object %zu changed at slot %zu", live[j].serial, i);
                    }
                }
            }
            ck_assert_uint_eq(gc.num_objects, count);
        }
    }
    gc_root_restore(&gc, 0);
    collect();
    ck_assert_uint_eq(gc.num_objects, 0);
}
END_TEST

#ifndef LYRA_GC_MALLOC
// Everything dropped after a peak: the blocks go back to the C allocator.
START_TEST(test_blocks_are_returned_after_a_peak)
{
    Value *kept = new_int(1);
    GC_ROOT(&gc, kept);
    for (int i = 0; i < 200000; i++) new_int(i);
    ck_assert_uint_gt(gc.heap->block_count, 100);
    collect();
    ck_assert_uint_eq(gc.num_objects, 1);
    ck_assert_uint_le(gc.heap->block_count, 2);
    ck_assert(kept->data.as_int == 1);
}
END_TEST

// Survivors spread through the heap pin their blocks, but the cells between
// them are reused before the heap grows.
START_TEST(test_holes_are_reused)
{
    Value *kept = NIL;
    GC_ROOT(&gc, kept);
    for (int i = 0; i < 100000; i++) {
        Value *v = new_int(i);
        if (i % 100 == 0) kept = list_append(&gc, v, kept);
    }
    collect();
    size_t blocks = gc.heap->block_count;
    for (int i = 0; i < 90000; i++) new_int(i);
    ck_assert_uint_le(gc.heap->block_count, blocks);
    collect();
    ck_assert_uint_eq(gc.num_objects, 2 * 1000);
}
END_TEST

// A block that held objects of one size serves another once it is empty.
START_TEST(test_blocks_move_between_sizes)
{
    // Enough live data that trimming keeps the empty blocks
    ChampNode *kept[2000];
    for (size_t i = 0; i < 2000; i++) {
        kept[i] = new_blob(4);
        GC_ROOT(&gc, kept[i]);
    }
    for (int i = 0; i < 1500; i++) new_blob(3);
    collect();
    size_t blocks = gc.heap->block_count;
    ck_assert_ptr_nonnull(gc.heap->empty);
    for (int i = 0; i < 300; i++) new_blob(5);
    ck_assert_uint_eq(gc.heap->block_count, blocks);
}
END_TEST
#endif

// Closures' hash tables are uthash's memory: freed with the closure, whether
// it dies in a collection or in gc_free_all (the sanitizer build reports a
// leak), and kept while it lives.
START_TEST(test_closure_tables)
{
    Closure *live = make_closure(&gc, NULL);
    GC_ROOT(&gc, live);
    UT_string *key = gc_alloc_string(&gc);
    utstring_printf(key, "x");
    set_var(&gc, live, key, new_int(1));
    for (int i = 0; i < 200; i++) {
        Closure *dead = make_closure(&gc, NULL);
        set_var(&gc, dead, key, new_int(i));
    }
    ck_assert_uint_eq(gc.table_count, 201);
    collect();
    ck_assert_uint_eq(gc.table_count, 1);
    ck_assert(get_var(live, key)->data.as_int == 1);

    // Emptied, then filled again: the old table is gone and the new one is known
    del_var(live, key);
    collect();
    ck_assert_uint_eq(gc.table_count, 0);
    key = gc_alloc_string(&gc);
    utstring_printf(key, "y");
    set_var(&gc, live, key, new_int(2));
    collect();
    ck_assert(get_var(live, key)->data.as_int == 2);
    gc_root_restore(&gc, 0);
    collect();
    ck_assert_uint_eq(gc.table_count, 0);
    ck_assert_uint_eq(gc.num_objects, 0);
}
END_TEST

// ---- Use after free ----------------------------------------------------------

#ifndef LYRA_GC_MALLOC
// What a stale pointer sees. Reading it for real is a report under ASan, so
// that build asks the shadow memory instead.
START_TEST(test_freed_objects_are_poisoned)
{
    Value *stale = new_int(42);
    gc_collect(&gc, NULL);
#if GC_HEAP_ASAN
    ck_assert(__asan_address_is_poisoned((GCObject *)stale - 1));
    ck_assert(__asan_address_is_poisoned(stale));
    ck_assert(__asan_address_is_poisoned((char *)(stale + 1) - 1));
#else
    ck_assert_int_eq(((GCObject *)stale - 1)->type, GC_FREE);
#if GC_POISON
    unsigned char bytes[sizeof(Value)];
    memcpy(bytes, stale, sizeof bytes);
    for (size_t i = sizeof(void *); i < sizeof bytes; i++) ck_assert_uint_eq(bytes[i], GC_POISON_BYTE);
#endif
#endif
}
END_TEST

#if GC_HEAP_ASAN
// The bytes after an object belong to nobody, as with malloc
START_TEST(test_redzone_after_object)
{
    char *v = (char *)new_int(42);
    ck_assert(!__asan_address_is_poisoned(v + sizeof(Value) - 1));
    ck_assert(__asan_address_is_poisoned(v + sizeof(Value)));
}
END_TEST
#endif

#if GC_QUARANTINE
// A freed cell isn't handed out again at once, so that a stale pointer finds
// poison and not a new object.
START_TEST(test_freed_cells_are_quarantined)
{
    Value *stale = new_int(42);
    for (int i = 0; i < GC_QUARANTINE; i++) {
        gc_collect(&gc, NULL);
        ck_assert_ptr_ne(new_int(i), stale);
    }
}
END_TEST
#endif

#ifndef _WIN32
// These end the process, so they need Check's fork mode, which Windows lacks.

// A root that was missing at one collection and is there at the next
START_TEST(test_marking_a_freed_object)
{
    Value *v = new_int(42);
    gc_collect(&gc, NULL);
    GC_ROOT(&gc, v);
    gc_collect(&gc, NULL);
}
END_TEST

#if GC_POISON
// Seen when the cell is handed out again, both in a block that still has a
// live object and in one that emptied
START_TEST(test_writing_to_a_freed_object)
{
    Value *live = _i ? new_int(1) : NULL;
    GC_ROOT(&gc, live);
    Value *v = new_int(42);
    collect();
    v->data.as_int = 7;
    for (int i = 0; i < 10; i++) new_int(i);
}
END_TEST
#endif
#endif
#endif  // LYRA_GC_MALLOC

static Suite *gc_heap_suite(void) {
    Suite *s = suite_create("GC heap");
    TCase *tc = tcase_create("Heap");
    tcase_add_checked_fixture(tc, setup, teardown);
    tcase_add_test(tc, test_random_allocations);
    tcase_add_test(tc, test_closure_tables);
#ifndef LYRA_GC_MALLOC
    tcase_add_test(tc, test_blocks_are_returned_after_a_peak);
    tcase_add_test(tc, test_holes_are_reused);
    tcase_add_test(tc, test_blocks_move_between_sizes);
#endif
    suite_add_tcase(s, tc);

#ifndef LYRA_GC_MALLOC
    TCase *tc_stale = tcase_create("UseAfterFree");
    tcase_add_checked_fixture(tc_stale, setup, teardown);
    tcase_add_test(tc_stale, test_freed_objects_are_poisoned);
#if GC_HEAP_ASAN
    tcase_add_test(tc_stale, test_redzone_after_object);
#endif
#if GC_QUARANTINE
    tcase_add_test(tc_stale, test_freed_cells_are_quarantined);
#endif
#ifndef _WIN32
#if GC_HEAP_ASAN
    // LYRA_SANITIZER_EXIT in CMakeLists.txt, which ctest passes to ASan
    tcase_add_exit_test(tc_stale, test_marking_a_freed_object, 99);
    tcase_add_loop_exit_test(tc_stale, test_writing_to_a_freed_object, 99, 0, 2);
#else
    tcase_add_test_raise_signal(tc_stale, test_marking_a_freed_object, SIGABRT);
#if GC_POISON
    tcase_add_loop_test_raise_signal(tc_stale, test_writing_to_a_freed_object, SIGABRT, 0, 2);
#endif
#endif
#endif
    suite_add_tcase(s, tc_stale);
#endif
    return s;
}

int main(int argc, char **argv) {
    SRunner *sr = srunner_create(gc_heap_suite());
    int failed = run_test_tier(sr, argc, argv);
    srunner_free(sr);
    return failed == 0 ? EXIT_SUCCESS : EXIT_FAILURE;
}
