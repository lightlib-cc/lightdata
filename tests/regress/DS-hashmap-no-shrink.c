/*
 * DS-hashmap-no-shrink — a map must be able to give its table back after
 * bulk removals: ld_hashmap_shrink moves the entries to the smallest
 * table that holds them, or frees the table when there are none, and a
 * later pass walks that table alone.
 *
 * The table only ever grew. A removal leaves the table as it is, and so
 * does ld_hashmap_clear, so one burst of keys left the map with the
 * largest table it ever had: its memory held for the map's life, and
 * every later ld_hashmap_iterate, remove_if and clear walking each of its
 * slots, empty or not, to find the few entries left. ld_hashmap_shrink
 * now gives it back when the caller asks, as ld_array_shrink does for an
 * array. It places each entry again under the map's own key, from the
 * hash the entry keeps, so no key is hashed again and none is placed
 * without the key; it takes its new table before it changes anything, so
 * a shrink that cannot have one says LC_ERR_NOMEM and leaves the map as
 * it was; and it is a change a pass forbids, as a growth is, which stops
 * the program.
 *
 * The program builds against a tree with no ld_hashmap_shrink: it
 * declares it weak, so that the link leaves its address 0 where no
 * library defines it, and calls it through shrink(), which then says
 * LC_ERR_NOSYS. There each test fails by its first assertion on what the
 * shrink said, as the death test does by finding the shrink missing.
 */

#include "test.h"
#include "misuse.h"
#include <lightc/allocator.h>
#include <lightc/format.h>
#include <lightdata/hashmap.h>

[[gnu::weak]] lc_result ld_hashmap_shrink(ld_hashmap *map);

#define BURST 10000   /* keys at once: a table of 16,384 slots */
#define KEPT  10      /* the keys left after the removals: one of 16 */

static const uint8_t map_key[16] = { 0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15 };

static lc_result shrink(ld_hashmap *map) {
    if (ld_hashmap_shrink == NULL) return lc_err(LC_ERR_NOSYS);
    return ld_hashmap_shrink(map);
}

/* The key "k<n>", n in 6 digits, in buf. */
static const char *numbered_key(char *buf, size_t size, uintptr_t n) {
    lc_format fmt = lc_format_start(buf, size);
    lc_format_add_text(&fmt, "k");
    lc_format_add_unsigned_padded(&fmt, n, 6, '0');
    lc_format_finish(&fmt);
    return buf;
}

/* A map that had BURST keys, each with the value n + 1, and has the
 * first KEPT of them left. */
static bool make_burst_map(ld_hashmap *map) {
    char buf[16];
    for (uintptr_t n = 0; n < BURST; n++)
        if (lc_is_err(ld_hashmap_set(map, numbered_key(buf, sizeof buf, n), (void *)(n + 1)))) return false;
    for (uintptr_t n = KEPT; n < BURST; n++)
        if (!ld_hashmap_remove(map, numbered_key(buf, sizeof buf, n), NULL)) return false;
    return ld_hashmap_count(map) == KEPT && map->capacity == 16384;
}

/* The keys of the map are the first KEPT, each with its value. */
static size_t keys_not_kept(const ld_hashmap *map) {
    char buf[16];
    size_t missing = 0;
    for (uintptr_t n = 0; n < KEPT; n++) {
        void *value = NULL;
        missing += !ld_hashmap_find(map, numbered_key(buf, sizeof buf, n), &value) || value != (void *)(n + 1);
    }
    return missing + (ld_hashmap_count(map) != KEPT);
}

static size_t walked;

static bool count_entry(const char *key, void *value, void *context) {
    (void)key, (void)value, (void)context;
    walked++;
    return true;
}

/* After a burst, the shrink gives the map the table of 16 slots its
 * KEPT keys fit, under the same key, every key with its value; a pass
 * gives them all from it, and a burst after it grows the map again. */
static void test_a_shrink_gives_the_table_of_a_burst_back(void) {
    ld_hashmap map = ld_hashmap_create_keyed(map_key);
    TEST_REQUIRE(make_burst_map(&map));
    uint64_t generation = map.generation;
    lc_result shrunk = shrink(&map);
    TEST_ASSERT_EQ(shrunk.error, 0);
    TEST_ASSERT_EQ(map.capacity, (size_t)16);
    TEST_ASSERT_EQ(keys_not_kept(&map), (size_t)0);
    TEST_ASSERT_EQ(map.generation, generation + 1);
    for (size_t i = 0; i < 16; i++) TEST_ASSERT_EQ(map.hash_key[i], map_key[i]);
    walked = 0;
    ld_hashmap_iterate(&map, count_entry, NULL);
    TEST_ASSERT_EQ(walked, (size_t)KEPT);
    ld_hashmap_check(&map);

    char buf[16];
    for (uintptr_t n = KEPT; n < 1000; n++)
        TEST_ASSERT_OK(ld_hashmap_set(&map, numbered_key(buf, sizeof buf, n), (void *)(n + 1)));
    TEST_ASSERT_EQ(map.capacity, (size_t)2048);
    ld_hashmap_check(&map);
    ld_hashmap_destroy(&map);
}

/* A map whose every key was removed gives its whole table back, and
 * takes a new one at its next set. */
static void test_a_shrink_of_an_empty_map_frees_its_table(void) {
    ld_hashmap map = ld_hashmap_create();
    TEST_REQUIRE(make_burst_map(&map));
    ld_hashmap_clear(&map, NULL);
    TEST_REQUIRE_EQ(map.capacity, (size_t)16384);
    TEST_ASSERT_EQ(shrink(&map).error, 0);
    TEST_ASSERT_NULL(map.entries);
    TEST_ASSERT_EQ(map.capacity, (size_t)0);
    ld_hashmap_check(&map);
    TEST_ASSERT_OK(ld_hashmap_set(&map, "again", (void *)1));
    TEST_ASSERT_EQ(map.capacity, (size_t)16);
    ld_hashmap_destroy(&map);
}

/* A shrink over a buffer with no room for the new table says
 * LC_ERR_NOMEM, and leaves the map as it was: its table, its capacity,
 * its key and every entry. */
static void test_a_shrink_that_cannot_have_its_table_leaves_the_map(void) {
    static _Alignas(16) uint8_t memory[1 << 16];
    lc_allocator_buffer buffer;
    lc_allocator allocator = lc_allocator_from_buffer(&buffer, memory, sizeof memory);
    ld_hashmap map = ld_hashmap_create_keyed_with(map_key, allocator, LD_LIMITS_NONE);
    char buf[16];
    for (uintptr_t n = 0; n < 200; n++)
        TEST_REQUIRE_OK(ld_hashmap_set(&map, numbered_key(buf, sizeof buf, n), (void *)(n + 1)));
    for (uintptr_t n = KEPT; n < 200; n++) TEST_REQUIRE(ld_hashmap_remove(&map, numbered_key(buf, sizeof buf, n), NULL));
    TEST_REQUIRE_EQ(map.capacity, (size_t)512);
    TEST_REQUIRE(!lc_ptr_is_err(lc_allocator_allocate(allocator, sizeof memory - buffer.used, 1)));
    const ld_hashmap_entry *table = map.entries;
    size_t capacity = map.capacity;
    uint64_t generation = map.generation;
    TEST_ASSERT_EQ(shrink(&map).error, (int32_t)LC_ERR_NOMEM);
    TEST_ASSERT(map.entries == table);
    TEST_ASSERT_EQ(map.capacity, capacity);
    TEST_ASSERT_EQ(map.generation, generation);
    TEST_ASSERT_EQ(keys_not_kept(&map), (size_t)0);
    ld_hashmap_check(&map);
    ld_hashmap_destroy(&map);
}

/* A shrink in a pass over the map would move every entry under the pass:
 * it stops the program, naming the shrink. The map is a small one, of 100
 * keys with all but KEPT removed, so that the child sets it up well within
 * misuse.h's wait, in a build with LD_PARANOID too, whose checks walk the
 * table at every call. */
static ld_hashmap pass_map;

static bool shrink_in_the_pass(const char *key, void *value, void *context) {
    (void)key, (void)value, (void)context;
    (void)shrink(&pass_map);
    return false;
}

static int32_t scenario_shrink_in_a_pass(void) {
    if (ld_hashmap_shrink == NULL) return MISUSE_STEP_SETUP;
    pass_map = ld_hashmap_create_keyed(map_key);
    char buf[16];
    for (uintptr_t n = 0; n < 100; n++)
        if (lc_is_err(ld_hashmap_set(&pass_map, numbered_key(buf, sizeof buf, n), (void *)(n + 1))))
            return MISUSE_STEP_SETUP + 1;
    for (uintptr_t n = KEPT; n < 100; n++) (void)ld_hashmap_remove(&pass_map, numbered_key(buf, sizeof buf, n), NULL);
    if (pass_map.capacity != 256) return MISUSE_STEP_SETUP + 2;
    ld_hashmap_iterate(&pass_map, shrink_in_the_pass, NULL);
    return MISUSE_WENT_ON;
}

static void test_a_shrink_in_a_pass_stops_the_program(void) {
    misuse_expect_panic(scenario_shrink_in_a_pass, "ld_hashmap_shrink");
}

int main(int argc, char **argv, char **envp) {
    (void)envp;
    test_init(argc, argv);
    TEST_RUN(test_a_shrink_gives_the_table_of_a_burst_back);
    TEST_RUN(test_a_shrink_of_an_empty_map_frees_its_table);
    TEST_RUN(test_a_shrink_that_cannot_have_its_table_leaves_the_map);
    TEST_RUN(test_a_shrink_in_a_pass_stops_the_program);
    return test_main();
}
