/*
 * DS-hashmap-grow-on-overwrite — ld_hashmap_set of a key the map holds
 * replaces the key's value in place: it never grows or rehashes the
 * table, never allocates, and never fails, not even when the heap has no
 * room. Only a key the map does not hold is copied, and only it may grow
 * the table.
 *
 * set grew the table before it looked for the key, and copied the key
 * before it knew whether the map held it. So in a map at its growth
 * threshold, 3/4 of its slots full, a set of a key it held doubled and
 * rehashed the table; and every such set allocated a copy of the key,
 * which it then freed, so where the heap had no room it failed with
 * LC_ERR_NOMEM, though it needed no memory. set now looks for the key
 * first, and replaces the value of a key it finds, with nothing else to
 * do; a new key is copied, and the table grown, only after that.
 *
 * lc_heap_allocate, lc_heap_allocate_zeroed and lc_heap_free are wrapped:
 * tests/regress/DS-hashmap-grow-on-overwrite.ldflags links this with
 * -Wl,--wrap for each. The wrappers count the calls and the blocks given
 * and not freed, and, as refusing says, fail both allocations, or only
 * lc_heap_allocate_zeroed, which the map's tables come from, as a heap
 * with no room does, allocating nothing.
 */

#include "test.h"
#include <lightc/format.h>
#include <lightc/heap.h>
#include <lightdata/hashmap.h>

#define KEY_SIZE 16

lc_result_ptr __real_lc_heap_allocate(size_t size);
lc_result_ptr __real_lc_heap_allocate_zeroed(size_t size);
void          __real_lc_heap_free(void *ptr);

static size_t allocations, frees, live;
static enum { REFUSE_NONE, REFUSE_ALL, REFUSE_TABLES } refusing;

/* Count a call, and a block given, which live counts until it is freed. */
static lc_result_ptr counted(lc_result_ptr block) {
    allocations++;
    if (!lc_ptr_is_err(block)) live++;
    return block;
}

lc_result_ptr __wrap_lc_heap_allocate(size_t size);
lc_result_ptr __wrap_lc_heap_allocate(size_t size) {
    if (refusing == REFUSE_ALL) return counted(lc_err_ptr(LC_ERR_NOMEM));
    return counted(__real_lc_heap_allocate(size));
}

lc_result_ptr __wrap_lc_heap_allocate_zeroed(size_t size);
lc_result_ptr __wrap_lc_heap_allocate_zeroed(size_t size) {
    if (refusing != REFUSE_NONE) return counted(lc_err_ptr(LC_ERR_NOMEM));
    return counted(__real_lc_heap_allocate_zeroed(size));
}

void __wrap_lc_heap_free(void *ptr);
void __wrap_lc_heap_free(void *ptr) {
    if (ptr != NULL) {
        frees++;
        live--;
    }
    __real_lc_heap_free(ptr);
}

static const uint8_t map_key[16] = { 0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15 };

/* The key "k<n>" in buf. */
static const char *numbered_key(char *buf, uint32_t n) {
    lc_format f = lc_format_start(buf, KEY_SIZE);
    lc_format_add_text(&f, "k");
    lc_format_add_unsigned(&f, n);
    lc_format_finish(&f);
    return buf;
}

/* A map of the keys k0 up to count, k<n> with the value n + 1. */
static bool make_map(ld_hashmap *map, uint32_t count) {
    *map = ld_hashmap_create_keyed(map_key);
    char key[KEY_SIZE];
    for (uint32_t n = 0; n < count; n++)
        if (lc_is_err(ld_hashmap_set(map, numbered_key(key, n), (void *)(uintptr_t)(n + 1)))) return false;
    return ld_hashmap_count(map) == count;
}

/* What a set must leave as it found it: the table, its size, the count,
 * and the copy of each key in each slot. */
#define MAX_SLOTS 4096
static char *copies[MAX_SLOTS];

typedef struct {
    ld_hashmap_entry *entries;
    size_t capacity, count;
} table_seen;

static table_seen see(const ld_hashmap *map) {
    for (size_t i = 0; i < map->capacity && i < MAX_SLOTS; i++) copies[i] = map->entries[i].key;
    return (table_seen){ map->entries, map->capacity, map->count };
}

/* The slots whose copy of a key is not the one see() saw there. */
static size_t keys_moved(const ld_hashmap *map) {
    size_t moved = 0;
    for (size_t i = 0; i < map->capacity && i < MAX_SLOTS; i++) moved += map->entries[i].key != copies[i];
    return moved;
}

/* Overwrite each of the count keys of map, k<n> with the value
 * n + 1 + shift: how many sets failed. */
static size_t overwrite_all(ld_hashmap *map, uint32_t count, uint32_t shift) {
    char key[KEY_SIZE];
    size_t failed = 0;
    for (uint32_t n = 0; n < count; n++)
        failed += lc_is_err(ld_hashmap_set(map, numbered_key(key, n), (void *)(uintptr_t)(n + 1 + shift)));
    return failed;
}

/* The keys of map, of the count, that ld_hashmap_find does not find with
 * the value n + 1 + shift. */
static size_t wrong_values(const ld_hashmap *map, uint32_t count, uint32_t shift) {
    char key[KEY_SIZE];
    size_t wrong = 0;
    for (uint32_t n = 0; n < count; n++) {
        void *value = NULL;
        wrong += !ld_hashmap_find(map, numbered_key(key, n), &value) || value != (void *)(uintptr_t)(n + 1 + shift);
    }
    return wrong;
}

/* In tables of 16 up to 4,096 slots, each at its growth threshold, 3/4 of
 * its slots full, a set of each key the map holds grows nothing, moves no
 * key, allocates nothing and frees nothing, and gives each key its new
 * value; the next new key does grow the table. */
static void test_an_overwrite_at_the_growth_threshold_grows_nothing(void) {
    for (uint32_t capacity = 16; capacity <= MAX_SLOTS; capacity *= 2) {
        uint32_t count = capacity - capacity / 4;
        ld_hashmap map;
        TEST_REQUIRE(make_map(&map, count));
        TEST_REQUIRE_EQ(map.capacity, (size_t)capacity);
        table_seen before = see(&map);

        allocations = frees = 0;
        size_t failed = overwrite_all(&map, count, 1000);
        size_t allocated = allocations, freed = frees;
        TEST_ASSERT_EQ(failed, (size_t)0);
        TEST_ASSERT_EQ(map.capacity, before.capacity);
        TEST_ASSERT(map.entries == before.entries);
        TEST_ASSERT_EQ(map.count, before.count);
        TEST_ASSERT_EQ(keys_moved(&map), (size_t)0);
        TEST_ASSERT_EQ(allocated, (size_t)0);
        TEST_ASSERT_EQ(freed, (size_t)0);
        TEST_ASSERT_EQ(wrong_values(&map, count, 1000), (size_t)0);

        TEST_ASSERT_OK(ld_hashmap_set(&map, "a new key", NULL));
        TEST_ASSERT_EQ(map.capacity, (size_t)capacity * 2);
        ld_hashmap_destroy(&map);
    }
}

/* With a heap that has no room, a set of each key the map holds succeeds,
 * below the growth threshold and at it, and the map is as it was but for
 * the values. A set of a new key fails with LC_ERR_NOMEM, and leaves the
 * map as it was, the same table and keys with the values before it, and
 * no block allocated: also at the threshold when only the larger table is
 * refused, after the key's copy was given. */
static void test_an_overwrite_with_no_memory_succeeds(void) {
    const struct { uint32_t count; int refuse; } cases[] = {
        { 5, REFUSE_ALL },       /* below the threshold of 16 slots */
        { 12, REFUSE_ALL },      /* at it */
        { 12, REFUSE_TABLES },
    };
    for (size_t c = 0; c < 3; c++) {
        uint32_t count = cases[c].count;
        ld_hashmap map;
        TEST_REQUIRE(make_map(&map, count));
        TEST_REQUIRE_EQ(map.capacity, (size_t)16);
        table_seen before = see(&map);

        live = 0;
        refusing = cases[c].refuse;
        size_t failed = overwrite_all(&map, count, 500);
        lc_result added = ld_hashmap_set(&map, "a new key", (void *)1);
        refusing = REFUSE_NONE;
        TEST_ASSERT_EQ(failed, (size_t)0);
        TEST_ASSERT_EQ(wrong_values(&map, count, 500), (size_t)0);
        TEST_ASSERT_EQ(added.error, (int32_t)LC_ERR_NOMEM);
        TEST_ASSERT_EQ(live, (size_t)0);
        TEST_ASSERT(!ld_hashmap_contains(&map, "a new key"));
        TEST_ASSERT(map.entries == before.entries);
        TEST_ASSERT_EQ(map.capacity, before.capacity);
        TEST_ASSERT_EQ(map.count, before.count);
        TEST_ASSERT_EQ(keys_moved(&map), (size_t)0);
        ld_hashmap_destroy(&map);
    }
}

int main(int argc, char **argv, char **envp) {
    (void)envp;
    test_init(argc, argv);
    TEST_RUN(test_an_overwrite_at_the_growth_threshold_grows_nothing);
    TEST_RUN(test_an_overwrite_with_no_memory_succeeds);
    return test_main();
}
