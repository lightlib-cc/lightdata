/*
 * test_allocator.c — the containers over lightc's allocator
 * (<lightc/allocator.h>), and their failures of memory.
 *
 * Each container that allocates, the array, the hash map, the byte map,
 * the ring buffer and the byte buffer, keeps the allocator it was made
 * with and passes the size of each
 * block to its free and reallocate. These check, through the test
 * allocator of tests/test_allocator.h, which wraps lightc's heap in this
 * program's link alone:
 *
 *   - that each container survives the failure of each of its allocations
 *     in turn: a sequence of calls is run once to count its allocations,
 *     then again with the first refused, again with the second, and so on
 *     to the last; the call that met the refusal reports LC_ERR_NOMEM, the
 *     container keeps every element, key and value it had, and its
 *     buffer, and the sequence goes on with it; and once it is destroyed,
 *     every block it allocated has been freed;
 *   - that every free and reallocate gives the block's own size, which
 *     the test allocator checks against its record of each block;
 *   - that each container works over an arena and over a buffer the
 *     caller gives, and that a buffer that runs out is a failure of
 *     memory like the heap's: LC_ERR_NOMEM, and the container as it was;
 *   - that the allocator each was made with stays through destroy, and
 *     that one that is none of lightc's stops the program at the first
 *     allocation;
 *   - that each limit of <lightdata/limits.h> refuses before anything is
 *     allocated, with the container as it was, and that a removal makes
 *     room again; and that the bytes each container holds of its
 *     allocator, counted here block by block, are what max_bytes counts,
 *     and never more than it, through a run of growths and removals;
 *   - that after ld_bytemap_reserve(n), n sets and inserts of new keys
 *     allocate their keys' copies and nothing else, and free nothing: no
 *     growth and no rehash, which would allocate a table and free one.
 *
 * test_pages_only runs each over pages, in a program that links no
 * heap.o, and test_containers_pages, test_bytes_pages and
 * test_check_pages run the suites again with every container over pages.
 */

#include "test.h"
#include "test_allocator.h"
#include <lightc/allocator.h>
#include <lightc/format.h>
#include <lightc/memory.h>
#include <lightc/signal.h>
#include <lightdata/array.h>
#include <lightdata/bytes.h>
#include <lightdata/bytemap.h>
#include <lightdata/hashmap.h>
#include <lightdata/ringbuf.h>
#include <lightdata/limits.h>

#ifdef __x86_64__
#define TRAP_SIGNAL LC_SIGILL       /* ud2 */
#else
#define TRAP_SIGNAL LC_SIGTRAP      /* brk */
#endif

static const uint8_t map_key[16] = {
    0x00, 0x01, 0x02, 0x03, 0x04, 0x05, 0x06, 0x07, 0x08, 0x09, 0x0a, 0x0b, 0x0c, 0x0d, 0x0e, 0x0f,
};

/* The key "k<n>", n in 6 digits, in buf. */
static const char *numbered_key(char *buf, size_t size, uintptr_t n) {
    lc_format fmt = lc_format_start(buf, size);
    lc_format_add_text(&fmt, "k");
    lc_format_add_unsigned_padded(&fmt, n, 6, '0');
    lc_format_finish(&fmt);
    return buf;
}

/*
 * Run a sequence of calls on one container, run(fail_at), with the
 * allocation numbered fail_at refused, and 0 for none: once with none, to
 * count the allocations the sequence makes, then once with each refused in
 * turn. run checks each call, and returns the number of calls that
 * reported LC_ERR_NOMEM; here each run but the first must have one, as
 * each allocation is refused once, and no blocks may be left once run has
 * destroyed the container, nor any free or reallocate of a size not the
 * block's. Gives the count of allocations.
 */
static size_t each_failure_in_turn(size_t (*run)(size_t fail_at)) {
    size_t live = test_allocator.live;
    TEST_ASSERT_EQ(run(0), (size_t)0);
    size_t allocations = test_allocator.allocations;
    TEST_ASSERT(allocations > 0);
    TEST_ASSERT_EQ(test_allocator.live, live);
    for (size_t n = 1; n <= allocations; n++) {
        size_t failed = run(n);
        TEST_ASSERT_EQ(test_allocator.refused, (size_t)1);
        TEST_ASSERT_EQ(failed, (size_t)1);
        TEST_ASSERT_EQ(test_allocator.live, live);   /* nothing leaked */
        if (failed != 1 || test_allocator.live != live) {
            lc_print_string(1, "  with allocation ", 18);
            lc_print_unsigned(1, n);
            lc_print_string(1, " refused\n", 9);
            break;
        }
    }
    TEST_ASSERT_EQ(test_allocator.mismatches, (size_t)0);
    TEST_ASSERT(!test_allocator.overflowed);
    return allocations;
}

/* Whether the last call met the refusal: the count of refusals moved
 * since refused was read. */
static bool met_refusal(size_t refused) {
    return test_allocator.refused != refused;
}

/* ========================================================================
 * The array
 * ======================================================================== */

#define ARRAY_MOST 1024
static uint32_t array_model[ARRAY_MOST];
static size_t array_model_count;

/* The array holds what the model does, in order. */
static void array_matches(const ld_array *arr) {
    ld_array_check(arr);
    TEST_ASSERT_EQ(ld_array_count(arr), array_model_count);
    for (size_t i = 0; i < array_model_count && i < ld_array_count(arr); i++)
        TEST_ASSERT_EQ(*(uint32_t *)ld_array_get(arr, i), array_model[i]);
}

/* What a call that may grow the array saw: an error with the array as it
 * was, its buffer and capacity too, when it met the refusal; else
 * success. Gives whether it failed. */
static bool array_after(const ld_array *arr, int32_t error, size_t refused, const void *data, size_t capacity) {
    if (met_refusal(refused)) {
        TEST_ASSERT_EQ(error, (int32_t)LC_ERR_NOMEM);
        TEST_ASSERT(ld_array_data(arr) == data);
        TEST_ASSERT_EQ(arr->capacity, capacity);
        array_matches(arr);
        return true;
    }
    TEST_ASSERT_EQ(error, 0);
    return false;
}

/* What array_after compares with: the refusals so far, and the buffer
 * and capacity before a call. */
typedef struct {
    size_t      refused;
    const void *data;
    size_t      capacity;
} array_state;

static array_state array_state_of(const ld_array *arr) {
    return (array_state){ test_allocator.refused, ld_array_data(arr), arr->capacity };
}

/* Insert n copies of the model's elements from `from` at index, in the
 * model, as an insert of a range of the array's own does. */
static void array_model_insert(size_t index, size_t from, size_t n) {
    uint32_t copy[ARRAY_MOST];
    for (size_t i = 0; i < n; i++) copy[i] = array_model[from + i];
    for (size_t j = array_model_count; j > index; j--) array_model[j - 1 + n] = array_model[j - 1];
    for (size_t i = 0; i < n; i++) array_model[index + i] = copy[i];
    array_model_count += n;
}

/* Pushes through five growths, inserts at the front through one more, a
 * reserve, removals, then the ranges and shrinks: the buffer given back
 * down to the count, n elements appended from outside, a range of the
 * array's own inserted, the array appended to itself, a range removed, a
 * swap_remove and the buffer given back again, and all of it; a destroy
 * and a life again after it. */
static size_t array_run(size_t fail_at) {
    test_allocator_reset(fail_at);
    size_t failed = 0;
    array_model_count = 0;
    ld_array arr = ld_array_create(sizeof(uint32_t));
    for (int life = 0; life < 2; life++) {
        for (uint32_t i = 0; i < 130; i++) {
            size_t refused = test_allocator.refused;
            const void *data = ld_array_data(&arr);
            size_t capacity = arr.capacity;
            lc_result_ptr r = ld_array_push(&arr, &i);
            if (array_after(&arr, r.error, refused, data, capacity)) failed++;
            else array_model[array_model_count++] = i;
        }
        for (uint32_t i = 0; i < 140; i++) {
            size_t refused = test_allocator.refused;
            const void *data = ld_array_data(&arr);
            size_t capacity = arr.capacity;
            uint32_t value = 1000 + i;
            lc_result_ptr r = ld_array_insert(&arr, 0, &value);
            if (array_after(&arr, r.error, refused, data, capacity)) {
                failed++;
                continue;
            }
            for (size_t j = array_model_count; j > 0; j--) array_model[j] = array_model[j - 1];
            array_model[0] = value;
            array_model_count++;
        }
        array_matches(&arr);
        size_t refused = test_allocator.refused;
        const void *data = ld_array_data(&arr);
        size_t capacity = arr.capacity;
        lc_result r = ld_array_reserve(&arr, 3000);
        if (array_after(&arr, r.error, refused, data, capacity)) failed++;
        for (size_t i = 0; i < 20; i++) {
            TEST_ASSERT_OK(ld_array_remove(&arr, 3));
            for (size_t j = 3; j + 1 < array_model_count; j++) array_model[j] = array_model[j + 1];
            array_model_count--;
        }
        array_matches(&arr);

        array_state s = array_state_of(&arr);
        if (array_after(&arr, ld_array_shrink(&arr).error, s.refused, s.data, s.capacity)) failed++;
        array_matches(&arr);

        uint32_t outside[10];
        for (uint32_t i = 0; i < 10; i++) outside[i] = 5000 + i;
        s = array_state_of(&arr);
        if (array_after(&arr, ld_array_append(&arr, outside, 10).error, s.refused, s.data, s.capacity)) failed++;
        else for (uint32_t i = 0; i < 10; i++) array_model[array_model_count++] = outside[i];
        array_matches(&arr);

        s = array_state_of(&arr);
        if (array_after(&arr, ld_array_insert_range(&arr, 5, ld_array_get(&arr, 100), 100).error, s.refused, s.data, s.capacity)) failed++;
        else array_model_insert(5, 100, 100);
        array_matches(&arr);

        size_t count = ld_array_count(&arr);
        s = array_state_of(&arr);
        if (array_after(&arr, ld_array_append(&arr, ld_array_data(&arr), count).error, s.refused, s.data, s.capacity)) failed++;
        else array_model_insert(count, 0, count);
        array_matches(&arr);

        size_t gone = ld_array_count(&arr) - 170;
        TEST_ASSERT_OK(ld_array_remove_range(&arr, 50, gone));
        for (size_t j = 50; j + gone < array_model_count; j++) array_model[j] = array_model[j + gone];
        array_model_count -= gone;
        TEST_ASSERT_OK(ld_array_swap_remove(&arr, 0));
        array_model[0] = array_model[--array_model_count];
        array_matches(&arr);

        s = array_state_of(&arr);
        if (array_after(&arr, ld_array_shrink(&arr).error, s.refused, s.data, s.capacity)) failed++;
        else TEST_ASSERT_EQ(arr.capacity, ld_array_count(&arr));
        array_matches(&arr);
        ld_array_clear(&arr);
        array_model_count = 0;
        TEST_ASSERT_OK(ld_array_shrink(&arr));   /* a free: nothing to refuse */
        TEST_ASSERT_NULL(ld_array_data(&arr));

        ld_array_destroy(&arr);
        array_model_count = 0;
        array_matches(&arr);
    }
    return failed;
}

static void test_array_survives_each_failure_in_turn(void) {
    /* 2 lives, each of 6 growths in the pushes, to 256 elements, 1 in the
     * inserts, to 512, 1 in the reserve, to 4096, a shrink to 250, 1
     * growth in the append, to 500, none in the insert of 100, to 360, 1
     * in the append of itself, to 1000, and a shrink to 169 */
    TEST_ASSERT_EQ(each_failure_in_turn(array_run), (size_t)24);
}

/* ========================================================================
 * The hash map
 * ======================================================================== */

#define MAP_KEYS 150
static bool map_held[MAP_KEYS];
static uintptr_t map_value[MAP_KEYS];

/* The map holds the keys of the model, each with its value, and no other
 * of the MAP_KEYS. */
static void map_matches(const ld_hashmap *map) {
    ld_hashmap_check(map);
    size_t count = 0;
    char buf[16];
    for (uintptr_t i = 0; i < MAP_KEYS; i++) {
        void *value = (void *)1;
        bool found = ld_hashmap_find(map, numbered_key(buf, sizeof buf, i), &value);
        TEST_ASSERT_EQ(found, map_held[i]);
        if (map_held[i]) {
            TEST_ASSERT(value == (void *)map_value[i]);
            count++;
        }
    }
    TEST_ASSERT_EQ(ld_hashmap_count(map), count);
}

/* Set key i to value, on the map and the model: an error with the map as
 * it was, table and all, when the set met the refusal. Gives whether it
 * failed. */
static bool map_set(ld_hashmap *map, uintptr_t i, uintptr_t value) {
    char buf[16];
    size_t refused = test_allocator.refused;
    const ld_hashmap_entry *table = map->entries;
    size_t capacity = map->capacity;
    lc_result r = ld_hashmap_set(map, numbered_key(buf, sizeof buf, i), (void *)value);
    if (met_refusal(refused)) {
        TEST_ASSERT_EQ(r.error, (int32_t)LC_ERR_NOMEM);
        TEST_ASSERT(!map_held[i]);   /* a key it held needs no allocation */
        TEST_ASSERT(map->entries == table);
        TEST_ASSERT_EQ(map->capacity, capacity);
        map_matches(map);
        return true;
    }
    TEST_ASSERT_OK(r);
    map_held[i] = true;
    map_value[i] = value;
    return false;
}

/* Shrink the map: an error with the map as it was, table and all, when
 * the shrink met the refusal. Gives whether it failed. */
static bool map_shrink(ld_hashmap *map) {
    size_t refused = test_allocator.refused;
    const ld_hashmap_entry *table = map->entries;
    size_t capacity = map->capacity;
    lc_result r = ld_hashmap_shrink(map);
    map_matches(map);
    if (met_refusal(refused)) {
        TEST_ASSERT_EQ(r.error, (int32_t)LC_ERR_NOMEM);
        TEST_ASSERT(map->entries == table);
        TEST_ASSERT_EQ(map->capacity, capacity);
        return true;
    }
    TEST_ASSERT_OK(r);
    return false;
}

static bool odd_key(const char *key, void *value, void *context) {
    (void)value, (void)context;
    return (key[6] - '0') % 2 != 0;
}

/* New keys through five growths, new values for keys held, removals, new
 * keys again into the room they left, remove_if, a shrink, clear, a shrink
 * that frees the table, keys again, a destroy and a life again after it,
 * of a map made by make. */
static ld_hashmap (*map_make)(void);

static size_t map_run(size_t fail_at) {
    test_allocator_reset(fail_at);
    size_t failed = 0;
    char buf[16];
    for (size_t i = 0; i < MAP_KEYS; i++) map_held[i] = false;
    ld_hashmap map = map_make();
    for (int life = 0; life < 2; life++) {
        for (uintptr_t i = 0; i < 100; i++) failed += map_set(&map, i, i + 1);
        map_matches(&map);
        for (uintptr_t i = 0; i < 100; i += 3) failed += map_set(&map, i, i + 7);   /* held, or not if refused */
        for (uintptr_t i = 0; i < 100; i += 4) {
            void *value;
            TEST_ASSERT_EQ(ld_hashmap_remove(&map, numbered_key(buf, sizeof buf, i), &value), map_held[i]);
            map_held[i] = false;
        }
        map_matches(&map);
        for (uintptr_t i = 100; i < MAP_KEYS; i++) failed += map_set(&map, i, i + 2);
        map_matches(&map);
        size_t odd = 0;
        for (uintptr_t i = 0; i < MAP_KEYS; i++) {
            if (map_held[i] && i % 2 != 0) {
                map_held[i] = false;
                odd++;
            }
        }
        TEST_ASSERT_EQ(ld_hashmap_remove_if(&map, odd_key, NULL), odd);
        map_matches(&map);
        failed += map_shrink(&map);
        ld_hashmap_clear(&map, NULL);
        for (size_t i = 0; i < MAP_KEYS; i++) map_held[i] = false;
        map_matches(&map);
        TEST_ASSERT(!map_shrink(&map));   /* a free: nothing to refuse */
        TEST_ASSERT_NULL(map.entries);
        for (uintptr_t i = 0; i < 30; i++) failed += map_set(&map, i, i + 3);
        map_matches(&map);
        ld_hashmap_destroy(&map);
        for (size_t i = 0; i < MAP_KEYS; i++) map_held[i] = false;
        map_matches(&map);
    }
    return failed;
}

static ld_hashmap make_keyed(void) {
    return ld_hashmap_create_keyed(map_key);
}

static void test_hashmap_survives_each_failure_in_turn(void) {
    /* In each life, five tables, one more for the shrink and three for the
     * 30 keys after the shrink freed the table, and 100 + 50 + 30 copies
     * of keys, less those the removals let in again: counted, not
     * guessed. */
    map_make = make_keyed;
    size_t keyed = each_failure_in_turn(map_run);
    map_make = ld_hashmap_create;
    size_t kernel_keyed = each_failure_in_turn(map_run);
    TEST_ASSERT_EQ(keyed, kernel_keyed);
    TEST_ASSERT(keyed >= 2 * (5 + 1 + 3 + 150));
}

/* ========================================================================
 * The byte map
 * ======================================================================== */

#define BYTEMAP_KEYS 120
static uint8_t bytemap_keys[BYTEMAP_KEYS][12];
static size_t bytemap_length[BYTEMAP_KEYS];
static bool bytemap_held[BYTEMAP_KEYS];

/* Key i: 1 to 12 bytes, NULs among them, 0 bytes for key 0; no two of
 * the same length share a first byte, so no two are the same. */
static void bytemap_make_keys(void) {
    for (size_t i = 0; i < BYTEMAP_KEYS; i++) {
        bytemap_length[i] = i == 0 ? 0 : 1 + i % 12;
        for (size_t b = 0; b < 12; b++) bytemap_keys[i][b] = (uint8_t)((i >> (b % 3 * 3)) & 7);
        bytemap_keys[i][0] = (uint8_t)(i / 12);
    }
}

/* The map holds the model's keys, each with its value, i + 1. */
static void bytemap_matches(const ld_bytemap *map) {
    ld_bytemap_check(map);
    size_t count = 0;
    for (size_t i = 0; i < BYTEMAP_KEYS; i++) {
        void *value = (void *)1;
        bool found = ld_bytemap_find(map, bytemap_keys[i], bytemap_length[i], &value);
        TEST_ASSERT_EQ(found, bytemap_held[i]);
        if (found) {
            TEST_ASSERT(value == (void *)(i + 1));
            count++;
        }
    }
    TEST_ASSERT_EQ(ld_bytemap_count(map), count);
}

/* Key i set, through insert when by_insert, with value i + 1. Gives
 * whether it failed, with the map as it was, table and all. */
static bool bytemap_put(ld_bytemap *map, size_t i, bool by_insert) {
    size_t refused = test_allocator.refused;
    const ld_bytemap_entry *table = map->entries;
    size_t capacity = map->capacity;
    lc_result r;
    bool added = false;
    if (by_insert) {
        lc_result_ptr place = ld_bytemap_insert(map, bytemap_keys[i], bytemap_length[i], &added);
        r = lc_ptr_is_err(place) ? lc_err(place.error) : lc_ok(0);
        if (lc_ptr_is_ok(place)) {
            TEST_ASSERT_EQ(added, !bytemap_held[i]);
            *(void **)place.value = (void *)(i + 1);
        } else {
            TEST_ASSERT(!added);
        }
    } else {
        r = ld_bytemap_set(map, bytemap_keys[i], bytemap_length[i], (void *)(i + 1));
    }
    if (met_refusal(refused)) {
        TEST_ASSERT_EQ(r.error, (int32_t)LC_ERR_NOMEM);
        TEST_ASSERT(!bytemap_held[i]);
        TEST_ASSERT(map->entries == table);
        TEST_ASSERT_EQ(map->capacity, capacity);
        bytemap_matches(map);
        return true;
    }
    TEST_ASSERT_OK(r);
    bytemap_held[i] = true;
    return false;
}

/* A reserve, or a shrink: an error with the map as it was when it met the
 * refusal. */
static bool bytemap_resize(ld_bytemap *map, size_t reserve) {
    size_t refused = test_allocator.refused;
    const ld_bytemap_entry *table = map->entries;
    size_t capacity = map->capacity;
    lc_result r = reserve != 0 ? ld_bytemap_reserve(map, reserve) : ld_bytemap_shrink(map);
    bytemap_matches(map);
    if (met_refusal(refused)) {
        TEST_ASSERT_EQ(r.error, (int32_t)LC_ERR_NOMEM);
        TEST_ASSERT(map->entries == table);
        TEST_ASSERT_EQ(map->capacity, capacity);
        return true;
    }
    TEST_ASSERT_OK(r);
    return false;
}

static unsigned bytemap_flags;
static bool bytemap_keyed;

/* A reserve, then keys by set and by insert, held ones again, removals,
 * a reserve that grows, more keys, a shrink, clear, keys again, destroy,
 * and a life again after it. */
static size_t bytemap_run(size_t fail_at) {
    test_allocator_reset(fail_at);
    size_t failed = 0;
    for (size_t i = 0; i < BYTEMAP_KEYS; i++) bytemap_held[i] = false;
    ld_bytemap map = bytemap_keyed ? ld_bytemap_create_keyed(map_key, bytemap_flags) : ld_bytemap_create(bytemap_flags);
    for (int life = 0; life < 2; life++) {
        failed += bytemap_resize(&map, 40);
        for (size_t i = 0; i < 40; i++) failed += bytemap_put(&map, i, i % 2 == 0);
        bytemap_matches(&map);
        for (size_t i = 0; i < 40; i += 3) failed += bytemap_put(&map, i, i % 2 != 0);   /* held, or not if refused */
        for (size_t i = 0; i < 40; i += 4) {
            void *value;
            TEST_ASSERT_EQ(ld_bytemap_remove(&map, bytemap_keys[i], bytemap_length[i], &value), bytemap_held[i]);
            bytemap_held[i] = false;
        }
        failed += bytemap_resize(&map, 80);
        for (size_t i = 40; i < BYTEMAP_KEYS; i++) failed += bytemap_put(&map, i, i % 3 == 0);
        bytemap_matches(&map);
        failed += bytemap_resize(&map, 0);
        ld_bytemap_clear(&map, NULL);
        for (size_t i = 0; i < BYTEMAP_KEYS; i++) bytemap_held[i] = false;
        bytemap_matches(&map);
        for (size_t i = 0; i < 20; i++) failed += bytemap_put(&map, i, false);
        ld_bytemap_destroy(&map);
        for (size_t i = 0; i < BYTEMAP_KEYS; i++) bytemap_held[i] = false;
        bytemap_matches(&map);
    }
    return failed;
}

static void test_bytemap_survives_each_failure_in_turn(void) {
    bytemap_make_keys();
    size_t counts[2][2];
    for (unsigned flags = 0; flags <= LD_KEYS_BORROWED; flags++) {
        for (int keyed = 0; keyed < 2; keyed++) {
            bytemap_flags = flags;
            bytemap_keyed = keyed != 0;
            counts[flags][keyed] = each_failure_in_turn(bytemap_run);
        }
        TEST_ASSERT_EQ(counts[flags][0], counts[flags][1]);
    }
    /* A map of borrowed keys allocates its tables alone; one of copied
     * keys a copy for each key it adds besides. */
    TEST_ASSERT(counts[1][0] < counts[0][0]);
    TEST_ASSERT(counts[1][0] <= 2 * 8);
}

/* The bytes the live blocks hold. */
static size_t live_bytes(void);

/* After ld_bytemap_reserve(n), n sets and inserts of new keys allocate one
 * block each, their copies, in a map of copied keys, and none in a map of
 * borrowed keys, and free nothing: no growth, and no rehash, as each would
 * allocate a table and free the old one. The bytes held stay the table's
 * and the copies'. */
static void test_bytemap_reserve_then_no_rehash_which_the_allocator_counts(void) {
    static const size_t asks[] = { 1, 12, 13, 48, 49, 500, 3000 };
    static uint8_t keys[3000][18];
    for (size_t k = 0; k < 3000; k++) {   /* k in the first two bytes, then NULs among others */
        for (size_t b = 0; b < 18; b++) keys[k][b] = (uint8_t)(b < 2 ? k >> (8 * b) : (k * b) % 3);
    }
    for (size_t a = 0; a < sizeof asks / sizeof asks[0]; a++) {
        for (unsigned flags = 0; flags <= LD_KEYS_BORROWED; flags++) {
            for (int keyed = 0; keyed < 2; keyed++) {
                size_t n = asks[a], before = live_bytes(), blocks = test_allocator.live;
                ld_bytemap map = keyed ? ld_bytemap_create_keyed(map_key, flags) : ld_bytemap_create(flags);
                test_allocator_reset(0);
                TEST_REQUIRE_OK(ld_bytemap_reserve(&map, n));
                TEST_ASSERT_EQ(test_allocator.allocations, (size_t)1);   /* the table */
                TEST_ASSERT_EQ(test_allocator.frees, (size_t)0);
                const ld_bytemap_entry *table = map.entries;
                size_t capacity = map.capacity;
                test_allocator_reset(0);
                size_t key_bytes = 0;
                for (size_t k = 0; k < n; k++) {
                    size_t length = 2 + k % 17;    /* 2 to 18 bytes */
                    if (k % 2 == 0) {
                        TEST_REQUIRE_OK(ld_bytemap_set(&map, keys[k], length, (void *)(k + 1)));
                    } else {
                        bool added = false;
                        TEST_REQUIRE_PTR_OK(ld_bytemap_insert(&map, keys[k], length, &added));
                        TEST_REQUIRE(added);
                    }
                    if (flags == 0) key_bytes += length + 1;
                }
                TEST_ASSERT_EQ(ld_bytemap_count(&map), n);
                TEST_ASSERT_EQ(test_allocator.allocations, flags == 0 ? n : (size_t)0);
                TEST_ASSERT_EQ(test_allocator.frees, (size_t)0);   /* no table freed: no rehash */
                TEST_ASSERT(map.entries == table);
                TEST_ASSERT_EQ(map.capacity, capacity);
                TEST_ASSERT_EQ(map.key_bytes, key_bytes);
                TEST_ASSERT_EQ(live_bytes() - before, capacity * sizeof(ld_bytemap_entry) + key_bytes);
                ld_bytemap_check(&map);
                /* One more key past the reserve grows the table when the
                 * n filled 3/4 of it. */
                if (n == capacity - capacity / 4) {
                    test_allocator_reset(0);
                    TEST_REQUIRE_OK(ld_bytemap_set(&map, "past", 4, NULL));
                    TEST_ASSERT(map.capacity == 2 * capacity);
                    TEST_ASSERT_EQ(test_allocator.frees, (size_t)1);   /* the old table */
                }
                ld_bytemap_destroy(&map);
                TEST_ASSERT_EQ(test_allocator.live, blocks);
            }
        }
    }
}

/* ========================================================================
 * The ring buffer
 * ======================================================================== */

static size_t ring_run(size_t fail_at) {
    test_allocator_reset(fail_at);
    size_t failed = 0;
    ld_ringbuf ring;
    for (uint32_t life = 0; life < 3; life++) {
        size_t refused = test_allocator.refused;
        lc_result made = ld_ringbuf_init(&ring, sizeof(uint32_t), 100 << life);
        ld_ringbuf_check(&ring);
        if (met_refusal(refused)) {
            TEST_ASSERT_EQ(made.error, (int32_t)LC_ERR_NOMEM);
            TEST_ASSERT_NULL(ring.data);   /* a ring with no buffer, as the header says */
            TEST_ASSERT_EQ(ld_ringbuf_count(&ring), (size_t)0);
            ld_ringbuf_destroy(&ring);
            failed++;
            continue;
        }
        TEST_ASSERT_OK(made);
        for (uint32_t i = 0; i < 100; i++) TEST_ASSERT_OK(ld_ringbuf_push(&ring, &i));
        for (uint32_t i = 0; i < 100; i++) {
            uint32_t out = 0;
            TEST_ASSERT(ld_ringbuf_pop(&ring, &out));
            TEST_ASSERT_EQ(out, i);
        }
        ld_ringbuf_destroy(&ring);
        ld_ringbuf_check(&ring);
    }
    return failed;
}

static void test_ringbuf_survives_each_failure_in_turn(void) {
    TEST_ASSERT_EQ(each_failure_in_turn(ring_run), (size_t)3);
}

/* ========================================================================
 * The byte buffer
 * ======================================================================== */

#define BYTES_MOST 16384
static uint8_t bytes_model[BYTES_MOST];
static size_t bytes_model_count;

/* The buffer holds what the model does, in order, with the NUL after. */
static void bytes_matches(const ld_bytes *b) {
    ld_bytes_check(b);
    TEST_ASSERT_EQ(ld_bytes_count(b), bytes_model_count);
    if (bytes_model_count > 0 && ld_bytes_count(b) == bytes_model_count) {
        TEST_ASSERT(lc_bytes_compare(ld_bytes_data(b), bytes_model, bytes_model_count) == 0);
        TEST_ASSERT_EQ(ld_bytes_data(b)[bytes_model_count], (uint8_t)0);
    }
}

/* The refusals so far, and the buffer before a call: its block, its
 * capacity, where its readable bytes begin and its reserve. */
typedef struct {
    size_t         refused;
    const uint8_t *block;
    size_t         capacity;
    size_t         start;
    size_t         reserved;
} bytes_state;

static bytes_state bytes_state_of(const ld_bytes *b) {
    return (bytes_state){ test_allocator.refused, b->data, b->capacity, b->start, b->reserved };
}

/* The calls that met the refusal and succeeded, by the move of the
 * readable bytes to the front of the block they had. */
static size_t bytes_rescued;

/* What a call that may allocate saw, when it met the refusal: success,
 * when the block it had holds what was asked once the readable bytes move
 * to its front, which they then did, in the same block; else
 * LC_ERR_NOMEM with the buffer as it was, its block, capacity, start and
 * reserve too. Without the refusal, success. Gives whether it failed. */
static bool bytes_after(const ld_bytes *b, int32_t error, bytes_state s) {
    if (met_refusal(s.refused) && error == 0) {
        TEST_ASSERT(s.start > 0);   /* else the back would have held it */
        TEST_ASSERT(b->data == s.block);
        TEST_ASSERT_EQ(b->capacity, s.capacity);
        TEST_ASSERT_EQ(b->start, (size_t)0);
        bytes_rescued++;
        return false;
    }
    if (met_refusal(s.refused)) {
        TEST_ASSERT_EQ(error, (int32_t)LC_ERR_NOMEM);
        TEST_ASSERT(b->data == s.block);
        TEST_ASSERT_EQ(b->capacity, s.capacity);
        TEST_ASSERT_EQ(b->start, s.start);
        TEST_ASSERT_EQ(b->reserved, s.reserved);
        if (s.reserved == 0) bytes_matches(b);
        return true;
    }
    TEST_ASSERT_EQ(error, 0);
    return false;
}

static void bytes_model_add(const uint8_t *src, size_t n) {
    for (size_t i = 0; i < n; i++) bytes_model[bytes_model_count + i] = src[i];
    bytes_model_count += n;
}

static void bytes_model_take(size_t n) {
    for (size_t i = n; i < bytes_model_count; i++) bytes_model[i - n] = bytes_model[i];
    bytes_model_count -= n;
}

/* A life of a buffer, twice: small appends, through the first block and
 * its growths by reallocate; reads of 700 bytes reserved and committed; a
 * consume of part of it and appends that grow it with bytes consumed at
 * its front, by a new block; a shrink with bytes consumed, by a new block;
 * an append of its own bytes; a shrink without bytes consumed, by a
 * reallocate; a clear and a shrink, which frees; a destroy. */
static size_t bytes_run(size_t fail_at) {
    test_allocator_reset(fail_at);
    size_t failed = 0;
    bytes_model_count = 0;
    ld_bytes b = ld_bytes_create();
    uint8_t piece[700];
    for (size_t i = 0; i < sizeof piece; i++) piece[i] = (uint8_t)(i * 31 + 7);
    for (int life = 0; life < 2; life++) {
        for (size_t i = 0; i < 100; i++) {
            bytes_state s = bytes_state_of(&b);
            if (bytes_after(&b, ld_bytes_append(&b, piece + i, 1 + i % 5).error, s)) failed++;
            else bytes_model_add(piece + i, 1 + i % 5);
        }
        bytes_matches(&b);
        for (int read = 0; read < 4; read++) {
            bytes_state s = bytes_state_of(&b);
            size_t room = 0;
            lc_result_ptr r = ld_bytes_reserve(&b, 700, &room);
            if (bytes_after(&b, r.error, s)) {
                failed++;
                continue;
            }
            TEST_ASSERT(room >= 700);
            if (room < 700) return failed + 100;
            lc_bytes_copy(r.value, piece, 700);
            ld_bytes_commit(&b, 700);
            bytes_model_add(piece, 700);
        }
        bytes_matches(&b);

        /* A third of it consumed, then appends past the block: a growth
         * with bytes at the front consumed, as the front is smaller than
         * what is left, by a new block; refused, the block holds them once
         * the readable bytes move to its front, which they then do. */
        size_t taken = bytes_model_count / 3;
        TEST_ASSERT_OK(ld_bytes_consume(&b, taken));
        bytes_model_take(taken);
        for (int i = 0; i < 6; i++) {
            bytes_state s = bytes_state_of(&b);
            if (bytes_after(&b, ld_bytes_append(&b, piece, 700).error, s)) failed++;
            else bytes_model_add(piece, 700);
        }
        bytes_matches(&b);

        /* A shrink with bytes consumed: a new block. */
        TEST_ASSERT_OK(ld_bytes_consume(&b, bytes_model_count - 300));
        bytes_model_take(bytes_model_count - 300);
        bytes_state s = bytes_state_of(&b);
        if (bytes_after(&b, ld_bytes_shrink(&b).error, s)) failed++;
        else TEST_ASSERT_EQ(b.capacity, (size_t)301);
        bytes_matches(&b);

        /* Its own bytes appended: a growth by a reallocate, of a block
         * whose readable bytes begin at its front. */
        s = bytes_state_of(&b);
        if (bytes_after(&b, ld_bytes_append(&b, ld_bytes_data(&b), bytes_model_count).error, s)) failed++;
        else bytes_model_add(bytes_model, bytes_model_count);
        bytes_matches(&b);

        /* A shrink without bytes consumed: a reallocate. */
        if (b.start == 0 && b.capacity > bytes_model_count + 1) {
            s = bytes_state_of(&b);
            if (bytes_after(&b, ld_bytes_shrink(&b).error, s)) failed++;
            else TEST_ASSERT_EQ(b.capacity, bytes_model_count + 1);
            bytes_matches(&b);
        }

        ld_bytes_clear(&b);
        bytes_model_count = 0;
        TEST_ASSERT_OK(ld_bytes_shrink(&b));   /* a free: nothing to refuse */
        TEST_ASSERT_NULL(b.data);
        s = bytes_state_of(&b);
        if (bytes_after(&b, ld_bytes_append(&b, piece, 3).error, s)) failed++;
        ld_bytes_destroy(&b);
        bytes_matches(&b);
    }
    return failed;
}

/* each_failure_in_turn, for the byte buffer, where a refused growth that
 * the block it has can hold once its readable bytes move to its front
 * succeeds by that move: each run with a refusal has one call that failed,
 * or none and one that the move rescued, and which allocations those are
 * is given; nothing leaks either way, and bytes_matches has checked that
 * no byte was lost. */
static void test_bytes_survives_each_failure_in_turn(void) {
    /* 2 lives, each of 4 in the small appends, the first block of 64 and
     * 3 reallocates, to 512, 3 reallocates in the reads, to 4096, 1 new
     * block in the appends after the consume, to 8192, a new block in the
     * shrink, to 301, a reallocate in the append of itself, to 602, one in
     * the shrink, to 601, and the first block of the last append. Of
     * those, the growth after the consume, the 8th of each life, is the one
     * a move to the front rescues: 2,767 bytes from 1,033 in a block of
     * 4,096 that holds the 3,468 asked. */
    size_t live = test_allocator.live;
    bytes_rescued = 0;
    TEST_ASSERT_EQ(bytes_run(0), (size_t)0);
    TEST_ASSERT_EQ(bytes_rescued, (size_t)0);
    size_t allocations = test_allocator.allocations;
    TEST_ASSERT_EQ(allocations, (size_t)24);
    TEST_ASSERT_EQ(test_allocator.live, live);
    for (size_t n = 1; n <= allocations; n++) {
        bytes_rescued = 0;
        size_t failed = bytes_run(n);
        bool rescued = n == 8 || n == 20;
        TEST_ASSERT_EQ(test_allocator.refused, (size_t)1);
        TEST_ASSERT_EQ(failed, rescued ? (size_t)0 : (size_t)1);
        TEST_ASSERT_EQ(bytes_rescued, rescued ? (size_t)1 : (size_t)0);
        TEST_ASSERT_EQ(test_allocator.live, live);   /* nothing leaked */
        if (failed + bytes_rescued != 1 || test_allocator.live != live) {
            lc_print_string(1, "  with allocation ", 18);
            lc_print_unsigned(1, n);
            lc_print_string(1, " refused\n", 9);
            break;
        }
    }
    TEST_ASSERT_EQ(test_allocator.mismatches, (size_t)0);
    TEST_ASSERT(!test_allocator.overflowed);
}

/* The block a buffer of 64 bytes holds, 10 of them consumed and 40
 * readable, over an allocator that cannot grow it: an append of 20, which
 * needs 61, moves the 40 to the front of the same block and succeeds; one
 * of the buffer's own readable bytes the same, src moved with them; and
 * one the block cannot hold either is LC_ERR_NOMEM, the buffer as it was. */
static void bytes_refused_but_room(lc_allocator (*fresh)(void), size_t (*rest)(void)) {
    uint8_t piece[64];
    for (size_t i = 0; i < sizeof piece; i++) piece[i] = (uint8_t)(i + 1);
    for (int own = 0; own < 2; own++) {
        lc_allocator allocator = fresh();
        ld_bytes b = ld_bytes_create_with(allocator, LD_LIMITS_NONE);
        TEST_REQUIRE_OK(ld_bytes_append(&b, piece, 50));
        TEST_REQUIRE_EQ(b.capacity, (size_t)64);
        TEST_REQUIRE_OK(ld_bytes_consume(&b, 10));
        /* Nothing left for a growth: the allocator refuses it. */
        TEST_REQUIRE(lc_ptr_is_ok(lc_allocator_allocate(allocator, rest(), 1)));
        const uint8_t *block = b.data;
        uint8_t expect[60];
        lc_bytes_copy(expect, piece + 10, 40);
        if (own) lc_bytes_copy(expect + 40, piece + 15, 20);   /* readable bytes 5 to 25 */
        else lc_bytes_copy(expect + 40, piece, 20);
        lc_result r = own ? ld_bytes_append(&b, ld_bytes_data(&b) + 5, 20) : ld_bytes_append(&b, piece, 20);
        TEST_ASSERT_OK(r);
        TEST_ASSERT(b.data == block);
        TEST_ASSERT_EQ(b.capacity, (size_t)64);
        TEST_ASSERT_EQ(b.start, (size_t)0);
        TEST_ASSERT_EQ(ld_bytes_count(&b), (size_t)60);
        TEST_ASSERT(lc_bytes_compare(ld_bytes_data(&b), expect, 60) == 0);
        ld_bytes_check(&b);
        /* 4 more need 65: the block cannot hold them. */
        TEST_ASSERT_EQ(ld_bytes_append(&b, piece, 4).error, (int32_t)LC_ERR_NOMEM);
        TEST_ASSERT_EQ(ld_bytes_reserve(&b, 4, NULL).error, (int32_t)LC_ERR_NOMEM);
        TEST_ASSERT(b.data == block);
        TEST_ASSERT_EQ(ld_bytes_count(&b), (size_t)60);
        TEST_ASSERT(lc_bytes_compare(ld_bytes_data(&b), expect, 60) == 0);
        /* A reserve the block holds, once the front is given back. */
        TEST_REQUIRE_OK(ld_bytes_consume(&b, 30));
        size_t room = 0;
        lc_result_ptr p = ld_bytes_reserve(&b, 20, &room);
        TEST_ASSERT(lc_ptr_is_ok(p) && p.value == block + 30 && room == 33);
        ld_bytes_commit(&b, 0);
        ld_bytes_check(&b);
        ld_bytes_destroy(&b);
    }
}

/* A buffer of the caller's, and an arena, each empty again for each use. */
static _Alignas(16) uint8_t refused_memory[4096];
static lc_allocator_buffer refused_buffer;
static lc_allocator buffer_fresh(void) {
    return lc_allocator_from_buffer(&refused_buffer, refused_memory, sizeof refused_memory);
}
static size_t buffer_rest(void) { return refused_buffer.capacity - refused_buffer.used; }
static lc_arena refused_arena;
static lc_allocator arena_fresh(void) {
    lc_arena_reset(&refused_arena);
    return lc_allocator_from_arena(&refused_arena);
}
static size_t arena_rest(void) { return refused_arena.capacity - refused_arena.used; }

static void test_bytes_refused_growth_gives_back_the_front(void) {
    test_allocator_reset(0);
    bytes_refused_but_room(buffer_fresh, buffer_rest);
    refused_arena = lc_arena_create(4096);
    TEST_REQUIRE_NOT_NULL(refused_arena.base);
    bytes_refused_but_room(arena_fresh, arena_rest);
    lc_arena_destroy(&refused_arena);
    TEST_ASSERT_EQ(test_allocator.allocations, (size_t)0);   /* no heap call */
}

/* Over an arena the buffer makes no heap call; over a buffer that runs
 * out it fails as with no memory, LC_ERR_NOMEM and the buffer as it was,
 * its reserve too; and the plain make function's heap is kept through
 * destroy. */
static void test_bytes_over_an_arena_and_a_buffer(void) {
    lc_arena arena = lc_arena_create((size_t)1 << 20);
    TEST_REQUIRE_NOT_NULL(arena.base);
    uintptr_t low = (uintptr_t)arena.base, high = low + arena.capacity;
    test_allocator_reset(0);
    ld_bytes b = ld_bytes_create_with(lc_allocator_from_arena(&arena), LD_LIMITS_NONE);
    uint8_t piece[100];
    lc_bytes_fill(piece, 'a', sizeof piece);
    for (int i = 0; i < 1000; i++) TEST_REQUIRE_OK(ld_bytes_append(&b, piece, sizeof piece));
    TEST_ASSERT((uintptr_t)b.data >= low && (uintptr_t)b.data < high);
    TEST_ASSERT_EQ((uintptr_t)b.data % 16, (uintptr_t)0);
    TEST_ASSERT_EQ(ld_bytes_count(&b), (size_t)100000);
    ld_bytes_check(&b);
    ld_bytes_destroy(&b);
    TEST_ASSERT_EQ(b.allocator.kind, (uint32_t)LC_ALLOCATOR_ARENA);
    TEST_ASSERT(b.allocator.context == &arena);
    lc_arena_reset(&arena);
    TEST_REQUIRE_OK(ld_bytes_append(&b, piece, 10));
    ld_bytes_destroy(&b);
    lc_arena_destroy(&arena);

    /* The buffer grows in place, its block the one allocated last, to the
     * whole memory, then fails; the readable bytes stay. */
    static _Alignas(16) uint8_t memory[8192];
    lc_allocator_buffer buffer;
    ld_bytes over = ld_bytes_create_with(lc_allocator_from_buffer(&buffer, memory, sizeof memory), LD_LIMITS_NONE);
    size_t n = 0;
    lc_result added;
    while (!lc_is_err(added = ld_bytes_append(&over, piece, 1))) n++;
    TEST_ASSERT_EQ(added.error, (int32_t)LC_ERR_NOMEM);
    TEST_ASSERT_EQ(n, (size_t)8191);   /* the whole 8192 bytes, one of them the NUL */
    TEST_ASSERT(over.data == memory);
    ld_bytes_check(&over);
    /* A shrink with bytes consumed needs a new block, which the full
     * memory cannot give: LC_ERR_NOMEM, and the buffer as it was. */
    TEST_ASSERT_OK(ld_bytes_consume(&over, 8000));
    TEST_ASSERT_EQ(ld_bytes_shrink(&over).error, (int32_t)LC_ERR_NOMEM);
    TEST_ASSERT(over.data == memory);
    TEST_ASSERT_EQ(over.capacity, (size_t)8192);
    TEST_ASSERT_EQ(ld_bytes_count(&over), (size_t)191);
    ld_bytes_check(&over);
    /* A reserve the back has no room for, but the front has: the readable
     * bytes move there, with no allocation; then one that needs a larger
     * block fails, and keeps the reserve before it. */
    size_t room = 0;
    lc_result_ptr r = ld_bytes_reserve(&over, 5, &room);
    TEST_REQUIRE_PTR_OK(r);
    TEST_ASSERT(r.value == memory + 191);
    TEST_ASSERT_EQ(room, (size_t)(8192 - 192));
    TEST_ASSERT_EQ(ld_bytes_reserve(&over, 8192, NULL).error, (int32_t)LC_ERR_NOMEM);
    TEST_ASSERT_EQ(over.reserved, room);
    ld_bytes_commit(&over, 0);
    TEST_ASSERT_EQ(ld_bytes_count(&over), (size_t)191);
    /* A shrink of the block allocated last, which starts at its front, in
     * place. */
    TEST_ASSERT_OK(ld_bytes_shrink(&over));
    TEST_ASSERT(over.data == memory);
    TEST_ASSERT_EQ(over.capacity, (size_t)192);
    TEST_ASSERT_EQ(buffer.used, (size_t)192);
    ld_bytes_check(&over);
    ld_bytes_destroy(&over);
    TEST_ASSERT_EQ(test_allocator.allocations, (size_t)0);   /* no heap call */

    ld_bytes heap = ld_bytes_create();
    TEST_ASSERT_EQ(heap.allocator.kind, (uint32_t)LC_ALLOCATOR_HEAP);
    TEST_REQUIRE_OK(ld_bytes_append(&heap, piece, 1));
    ld_bytes_destroy(&heap);
    TEST_ASSERT_EQ(heap.allocator.kind, (uint32_t)LC_ALLOCATOR_HEAP);
}

/* A buffer made with an allocator that is none of lightc's stops the
 * program at its first allocation, in lightc. */
static void test_bytes_with_a_zeroed_allocator_traps_at_the_first_allocation(void) {
    ld_bytes b = ld_bytes_create_with((lc_allocator){ .kind = 0, .context = NULL }, LD_LIMITS_NONE);
    TEST_EXPECT_SIGNAL(TRAP_SIGNAL);
    (void)ld_bytes_append(&b, "a", 1);
}

/* ========================================================================
 * Each free and reallocate gives the block's size
 * ======================================================================== */

/* Each container's frees and reallocates of the heap give the size the
 * block has, which the test allocator checks against its record: arrays
 * of odd element sizes through their growths, byte buffers grown by odd
 * sizes and shrunk with bytes consumed, a map whose keys have every
 * length from 0 to 40, and rings of odd sizes. */
static void test_every_free_gives_the_size_of_its_block(void) {
    size_t live = test_allocator.live;
    test_allocator_reset(0);
    static const size_t sizes[] = { 1, 3, 7, 24, 72, 129 };
    uint8_t element[129] = { 0 };
    for (size_t s = 0; s < sizeof sizes / sizeof sizes[0]; s++) {
        ld_array arr = ld_array_create(sizes[s]);
        for (size_t i = 0; i < 70; i++) TEST_REQUIRE_PTR_OK(ld_array_push(&arr, element));
        TEST_ASSERT_OK(ld_array_reserve(&arr, 1000));
        ld_array_destroy(&arr);

        ld_bytes bytes = ld_bytes_create();
        for (size_t i = 0; i < 70; i++) TEST_REQUIRE_OK(ld_bytes_append(&bytes, element, sizes[s]));
        TEST_REQUIRE_OK(ld_bytes_consume(&bytes, sizes[s]));
        TEST_REQUIRE_OK(ld_bytes_shrink(&bytes));
        TEST_REQUIRE_OK(ld_bytes_append(&bytes, element, 129));
        ld_bytes_destroy(&bytes);

        ld_ringbuf ring;
        TEST_REQUIRE_OK(ld_ringbuf_init(&ring, sizes[s], 33));
        ld_ringbuf_destroy(&ring);
    }
    char key[41];
    ld_hashmap map = ld_hashmap_create_keyed(map_key);
    for (size_t length = 0; length <= 40; length++) {
        for (size_t i = 0; i < length; i++) key[i] = (char)('a' + (length + i) % 26);
        key[length] = '\0';
        TEST_REQUIRE_OK(ld_hashmap_set(&map, key, NULL));
    }
    TEST_ASSERT(ld_hashmap_remove(&map, "", NULL));                /* a key of 0 bytes: its NUL */
    ld_hashmap_clear(&map, NULL);
    TEST_REQUIRE_OK(ld_hashmap_set(&map, "abc", NULL));
    ld_hashmap_destroy(&map);
    TEST_ASSERT(test_allocator.frees > 0);
    TEST_ASSERT_EQ(test_allocator.mismatches, (size_t)0);
    TEST_ASSERT_EQ(test_allocator.live, live);
}

/* ========================================================================
 * An arena, and a buffer the caller gives
 * ======================================================================== */

/* Each container over an arena: it makes no heap call, its blocks are in
 * the arena, and a reset of the arena after the containers are destroyed
 * frees them all at once. */
static void test_containers_over_an_arena(void) {
    lc_arena arena = lc_arena_create((size_t)1 << 20);
    TEST_REQUIRE_NOT_NULL(arena.base);
    lc_allocator allocator = lc_allocator_from_arena(&arena);
    uintptr_t low = (uintptr_t)arena.base, high = low + arena.capacity;
    test_allocator_reset(0);
    size_t live = test_allocator.live;

    ld_array arr = ld_array_create_with(sizeof(uint64_t), allocator, LD_LIMITS_NONE);
    for (uint64_t i = 0; i < 1000; i++) TEST_REQUIRE_PTR_OK(ld_array_push(&arr, &i));
    TEST_ASSERT((uintptr_t)ld_array_data(&arr) >= low && (uintptr_t)ld_array_data(&arr) < high);
    TEST_ASSERT_EQ((uintptr_t)ld_array_data(&arr) % 16, (uintptr_t)0);
    for (uint64_t i = 0; i < 1000; i++) TEST_ASSERT_EQ(*(uint64_t *)ld_array_get(&arr, i), i);
    ld_array_check(&arr);

    ld_hashmap map = ld_hashmap_create_keyed_with(map_key, allocator, LD_LIMITS_NONE);
    char buf[16];
    for (uintptr_t i = 0; i < 500; i++) TEST_REQUIRE_OK(ld_hashmap_set(&map, numbered_key(buf, sizeof buf, i), (void *)i));
    TEST_ASSERT((uintptr_t)map.entries >= low && (uintptr_t)map.entries < high);
    for (uintptr_t i = 0; i < 500; i += 2) TEST_ASSERT(ld_hashmap_remove(&map, numbered_key(buf, sizeof buf, i), NULL));
    ld_hashmap_check(&map);
    TEST_ASSERT_EQ(ld_hashmap_count(&map), (size_t)250);

    ld_ringbuf ring;
    TEST_REQUIRE_OK(ld_ringbuf_init_with(&ring, sizeof(uint32_t), 64, allocator, LD_LIMITS_NONE));
    TEST_ASSERT((uintptr_t)ring.data >= low && (uintptr_t)ring.data < high);
    uint32_t v = 9;
    TEST_ASSERT_OK(ld_ringbuf_push(&ring, &v));
    ld_ringbuf_check(&ring);

    TEST_ASSERT_EQ(test_allocator.allocations, (size_t)0);   /* no heap call */
    TEST_ASSERT_EQ(test_allocator.live, live);
    ld_ringbuf_destroy(&ring);
    ld_hashmap_destroy(&map);
    ld_array_destroy(&arr);
    TEST_ASSERT_EQ(map.allocator.kind, (uint32_t)LC_ALLOCATOR_ARENA);   /* kept through destroy */
    TEST_ASSERT(map.allocator.context == &arena);
    lc_arena_reset(&arena);

    /* Used again after the reset, and after its destroy. */
    for (uint64_t i = 0; i < 10; i++) TEST_REQUIRE_PTR_OK(ld_array_push(&arr, &i));
    ld_array_check(&arr);
    ld_array_destroy(&arr);
    lc_arena_destroy(&arena);
}

/* Over a buffer that runs out, each container fails as with no memory:
 * LC_ERR_NOMEM, with the container as it was. Then, with the buffer's
 * room given back by setting its use to 0 once each is destroyed, each
 * works again. */
static void test_containers_over_a_buffer_that_runs_out(void) {
    static _Alignas(16) uint8_t memory[8192];
    lc_allocator_buffer buffer;
    lc_allocator allocator = lc_allocator_from_buffer(&buffer, memory, sizeof memory);
    test_allocator_reset(0);

    /* The array grows in place, as its buffer is the block allocated
     * last, until the memory is full. */
    ld_array arr = ld_array_create_with(sizeof(uint64_t), allocator, LD_LIMITS_NONE);
    uint64_t n = 0;
    lc_result_ptr pushed;
    while (!lc_ptr_is_err(pushed = ld_array_push(&arr, &n))) n++;
    TEST_ASSERT_EQ(pushed.error, (int32_t)LC_ERR_NOMEM);
    TEST_ASSERT_EQ(ld_array_count(&arr), (size_t)n);
    TEST_ASSERT_EQ(n, (uint64_t)1024);   /* the whole 8192 bytes; 16384 cannot be had */
    for (uint64_t i = 0; i < n; i++) TEST_ASSERT_EQ(*(uint64_t *)ld_array_get(&arr, i), i);
    ld_array_check(&arr);

    /* A shrink of the block allocated last gives its room back, in place;
     * of any other, it needs a new block, which a full buffer cannot give:
     * LC_ERR_NOMEM, and the array as it was. */
    TEST_ASSERT_OK(ld_array_remove_range(&arr, 24, 1000));
    const void *data = ld_array_data(&arr);
    TEST_ASSERT_OK(ld_array_shrink(&arr));
    TEST_ASSERT(ld_array_data(&arr) == data);
    TEST_ASSERT_EQ(arr.capacity, (size_t)24);
    TEST_ASSERT_EQ(buffer.used, (size_t)(24 * 8));
    lc_result_ptr rest = lc_allocator_allocate(allocator, sizeof memory - buffer.used, 1);
    TEST_REQUIRE_PTR_OK(rest);
    TEST_ASSERT_OK(ld_array_remove_range(&arr, 4, 20));
    TEST_ASSERT_EQ(ld_array_shrink(&arr).error, (int32_t)LC_ERR_NOMEM);
    TEST_ASSERT(ld_array_data(&arr) == data);
    TEST_ASSERT_EQ(arr.capacity, (size_t)24);
    for (uint64_t i = 0; i < 4; i++) TEST_ASSERT_EQ(*(uint64_t *)ld_array_get(&arr, i), i);
    ld_array_check(&arr);
    ld_array_destroy(&arr);
    buffer.used = 0;

    /* The map: a set that cannot have its key's copy or its table. */
    ld_hashmap map = ld_hashmap_create_keyed_with(map_key, allocator, LD_LIMITS_NONE);
    char buf[16];
    uintptr_t keys = 0;
    lc_result set;
    while (!lc_is_err(set = ld_hashmap_set(&map, numbered_key(buf, sizeof buf, keys), (void *)(keys + 1)))) keys++;
    TEST_ASSERT_EQ(set.error, (int32_t)LC_ERR_NOMEM);
    TEST_ASSERT_EQ(ld_hashmap_count(&map), (size_t)keys);
    TEST_ASSERT(keys > 16);
    for (uintptr_t i = 0; i < keys; i++) {
        void *value;
        TEST_ASSERT(ld_hashmap_find(&map, numbered_key(buf, sizeof buf, i), &value));
        TEST_ASSERT(value == (void *)(i + 1));
    }
    ld_hashmap_check(&map);

    /* A shrink needs a table of its own, which the full buffer cannot
     * give: LC_ERR_NOMEM, and the map as it was. */
    for (uintptr_t i = 4; i < keys; i++) TEST_ASSERT(ld_hashmap_remove(&map, numbered_key(buf, sizeof buf, i), NULL));
    (void)lc_allocator_allocate(allocator, sizeof memory - buffer.used, 1);
    const ld_hashmap_entry *table = map.entries;
    size_t slots = map.capacity;
    TEST_ASSERT(slots > 16);
    TEST_ASSERT_EQ(ld_hashmap_shrink(&map).error, (int32_t)LC_ERR_NOMEM);
    TEST_ASSERT(map.entries == table);
    TEST_ASSERT_EQ(map.capacity, slots);
    TEST_ASSERT_EQ(ld_hashmap_count(&map), (size_t)4);
    ld_hashmap_check(&map);
    ld_hashmap_destroy(&map);
    buffer.used = 0;

    /* The ring: a buffer larger than the memory. */
    ld_ringbuf ring;
    TEST_ASSERT_EQ(ld_ringbuf_init_with(&ring, 16, 1024, allocator, LD_LIMITS_NONE).error, (int32_t)LC_ERR_NOMEM);
    TEST_ASSERT_NULL(ring.data);
    ld_ringbuf_check(&ring);
    TEST_REQUIRE_OK(ld_ringbuf_init_with(&ring, 16, 256, allocator, LD_LIMITS_NONE));
    ld_ringbuf_check(&ring);
    ld_ringbuf_destroy(&ring);

    TEST_ASSERT_EQ(test_allocator.allocations, (size_t)0);   /* no heap call */
}

/* ========================================================================
 * The allocator a container keeps
 * ======================================================================== */

/* The plain make functions use the heap, and every container keeps its
 * allocator through destroy; a ring's is all zero with no buffer. */
static void test_each_keeps_its_allocator(void) {
    ld_array arr = ld_array_create(4);
    TEST_ASSERT_EQ(arr.allocator.kind, (uint32_t)LC_ALLOCATOR_HEAP);
    uint32_t v = 1;
    TEST_REQUIRE_PTR_OK(ld_array_push(&arr, &v));
    ld_array_destroy(&arr);
    TEST_ASSERT_EQ(arr.allocator.kind, (uint32_t)LC_ALLOCATOR_HEAP);

    ld_hashmap map = ld_hashmap_create();
    TEST_ASSERT_EQ(map.allocator.kind, (uint32_t)LC_ALLOCATOR_HEAP);
    ld_hashmap keyed = ld_hashmap_create_keyed_with(map_key, lc_allocator_pages(), LD_LIMITS_NONE);
    TEST_ASSERT_EQ(keyed.allocator.kind, (uint32_t)LC_ALLOCATOR_PAGES);
    TEST_REQUIRE_OK(ld_hashmap_set(&keyed, "a", NULL));
    ld_hashmap_destroy(&keyed);
    TEST_ASSERT_EQ(keyed.allocator.kind, (uint32_t)LC_ALLOCATOR_PAGES);

    ld_ringbuf ring;
    TEST_REQUIRE_OK(ld_ringbuf_init_with(&ring, 4, 4, lc_allocator_pages(), LD_LIMITS_NONE));
    TEST_ASSERT_EQ(ring.allocator.kind, (uint32_t)LC_ALLOCATOR_PAGES);
    ld_ringbuf_destroy(&ring);
    TEST_ASSERT_EQ(ring.allocator.kind, (uint32_t)0);
    TEST_ASSERT_NULL(ring.allocator.context);
}

/* A container made with an allocator that is none of lightc's, as a
 * zeroed one, stops the program at its first allocation, in lightc. */
static void test_a_zeroed_allocator_traps_at_the_first_allocation(void) {
    ld_array arr = ld_array_create_with(4, (lc_allocator){ .kind = 0, .context = NULL }, LD_LIMITS_NONE);
    uint32_t v = 1;
    TEST_EXPECT_SIGNAL(TRAP_SIGNAL);
    (void)ld_array_push(&arr, &v);
}


/* ========================================================================
 * The limits
 * ======================================================================== */

/* The bytes of the live blocks of the heap: of a container's, less those
 * live before it was made. */
static size_t live_bytes(void) {
    size_t bytes = 0;
    for (size_t i = 0; i < test_allocator.live; i++) bytes += test_allocator_blocks[i].size;
    return bytes;
}

/* Each container, refused by a limit: LC_ERR_NOSPC, with no allocation
 * asked of the heap, no block freed, and the container as it was; then,
 * once one element or entry is removed, the call succeeds, here without
 * an allocation for the array and with one, the key's copy, for the map. */
static void test_a_limit_refuses_before_it_allocates_and_a_removal_makes_room(void) {
    size_t before = live_bytes(), blocks = test_allocator.live;

    /* The array: 100 bytes hold 12 elements of 8. */
    ld_array arr = ld_array_create_with(sizeof(uint64_t), lc_allocator_heap(),
                                        (ld_limits){ .max_count = LD_NO_LIMIT, .max_bytes = 100 });
    uint64_t n = 0;
    lc_result_ptr pushed;
    while (!lc_ptr_is_err(pushed = ld_array_push(&arr, &n))) n++;
    TEST_ASSERT_EQ(pushed.error, (int32_t)LC_ERR_NOSPC);
    TEST_ASSERT_EQ(n, (uint64_t)12);
    TEST_ASSERT_EQ(live_bytes() - before, (size_t)(12 * 8));
    const void *data = ld_array_data(&arr);
    test_allocator_reset(0);
    TEST_ASSERT_EQ(ld_array_append(&arr, &n, 1).error, (int32_t)LC_ERR_NOSPC);
    TEST_ASSERT_EQ(ld_array_reserve(&arr, 13).error, (int32_t)LC_ERR_NOSPC);
    TEST_ASSERT_EQ(test_allocator.allocations, (size_t)0);
    TEST_ASSERT_EQ(test_allocator.frees, (size_t)0);
    TEST_ASSERT(ld_array_data(&arr) == data);
    for (uint64_t i = 0; i < 12; i++) TEST_ASSERT_EQ(*(uint64_t *)ld_array_get(&arr, i), i);
    TEST_ASSERT_OK(ld_array_swap_remove(&arr, 0));
    TEST_ASSERT_PTR_OK(ld_array_push(&arr, &n));
    TEST_ASSERT_EQ(test_allocator.allocations, (size_t)0);
    ld_array_check(&arr);
    ld_array_destroy(&arr);
    TEST_ASSERT_EQ(test_allocator.live, blocks);

    /* The map: its first table, 16 slots of 32 bytes, and 5 keys' copies
     * of 8 bytes. */
    size_t map_bytes = 16 * sizeof(ld_hashmap_entry) + 5 * 8;
    ld_hashmap map = ld_hashmap_create_keyed_with(map_key, lc_allocator_heap(),
                                                  (ld_limits){ .max_count = LD_NO_LIMIT, .max_bytes = map_bytes });
    char buf[16];
    uintptr_t keys = 0;
    lc_result set;
    while (!lc_is_err(set = ld_hashmap_set(&map, numbered_key(buf, sizeof buf, keys), (void *)(keys + 1)))) keys++;
    TEST_ASSERT_EQ(set.error, (int32_t)LC_ERR_NOSPC);
    TEST_ASSERT_EQ(keys, (uintptr_t)5);
    TEST_ASSERT_EQ(live_bytes() - before, map_bytes);
    const ld_hashmap_entry *table = map.entries;
    uint64_t generation = map.generation;
    test_allocator_reset(0);
    TEST_ASSERT_EQ(ld_hashmap_set(&map, numbered_key(buf, sizeof buf, 99), NULL).error, (int32_t)LC_ERR_NOSPC);
    TEST_ASSERT_EQ(test_allocator.allocations, (size_t)0);
    TEST_ASSERT_EQ(test_allocator.frees, (size_t)0);
    TEST_ASSERT(map.entries == table);
    TEST_ASSERT_EQ(map.generation, generation);
    TEST_ASSERT_EQ(ld_hashmap_count(&map), (size_t)5);
    TEST_ASSERT(ld_hashmap_remove(&map, numbered_key(buf, sizeof buf, 0), NULL));
    TEST_ASSERT_EQ(test_allocator.frees, (size_t)1);
    TEST_ASSERT_OK(ld_hashmap_set(&map, numbered_key(buf, sizeof buf, 99), NULL));
    TEST_ASSERT_EQ(test_allocator.allocations, (size_t)1);   /* the key's copy */
    TEST_ASSERT_EQ(live_bytes() - before, map_bytes);
    ld_hashmap_check(&map);
    ld_hashmap_destroy(&map);
    TEST_ASSERT_EQ(test_allocator.live, blocks);

    /* The ring: a buffer of 64 bytes past a limit of 63, refused before it
     * is allocated; a limit on the count allocates the whole capacity. */
    ld_ringbuf ring;
    test_allocator_reset(0);
    TEST_ASSERT_EQ(ld_ringbuf_init_with(&ring, 4, 16, lc_allocator_heap(),
                                        (ld_limits){ .max_count = LD_NO_LIMIT, .max_bytes = 63 }).error,
                   (int32_t)LC_ERR_NOSPC);
    TEST_ASSERT_EQ(test_allocator.allocations, (size_t)0);
    TEST_ASSERT_NULL(ring.data);
    TEST_REQUIRE_OK(ld_ringbuf_init_with(&ring, 4, 16, lc_allocator_heap(),
                                         (ld_limits){ .max_count = 3, .max_bytes = 64 }));
    TEST_ASSERT_EQ(live_bytes() - before, (size_t)64);
    uint32_t v = 7;
    for (int i = 0; i < 3; i++) TEST_REQUIRE_OK(ld_ringbuf_push(&ring, &v));
    TEST_ASSERT_EQ(ld_ringbuf_push(&ring, &v).error, (int32_t)LC_ERR_NOSPC);
    TEST_ASSERT(ld_ringbuf_pop(&ring, &v));
    TEST_ASSERT_OK(ld_ringbuf_push(&ring, &v));
    TEST_ASSERT_EQ(test_allocator.allocations, (size_t)1);
    ld_ringbuf_destroy(&ring);
    TEST_ASSERT_EQ(test_allocator.live, blocks);
}

/* A run of growths and removals, each step drawn from a small generator:
 * after each, the bytes the container holds of the heap, counted here
 * from its blocks, are what max_bytes counts, the array's buffer, or the
 * map's table and its keys' copies, and never more than the limit; and
 * the count is never past max_count. */
static uint64_t limit_draw_state = 0x9e3779b97f4a7c15u;

static uint64_t limit_draw(void) {
    limit_draw_state ^= limit_draw_state << 13;
    limit_draw_state ^= limit_draw_state >> 7;
    limit_draw_state ^= limit_draw_state << 17;
    return limit_draw_state;
}

static void test_the_bytes_held_are_what_max_bytes_counts(void) {
    size_t before = live_bytes(), blocks = test_allocator.live;
    const ld_limits limits = { .max_count = 300, .max_bytes = 3000 };

    ld_array arr = ld_array_create_with(sizeof(uint64_t), lc_allocator_heap(), limits);
    uint64_t chunk[40] = {0};
    for (int step = 0; step < 4000; step++) {
        uint64_t r = limit_draw();
        size_t n = (size_t)(r >> 8) % 40;
        lc_result result = lc_ok(0);
        switch (r % 6) {
        case 0: result = ld_array_append(&arr, chunk, n); break;
        case 1: result = ld_array_insert_range(&arr, ld_array_count(&arr) / 2, chunk, n); break;
        case 2: result = ld_array_reserve(&arr, (size_t)(r >> 16) % 400); break;
        case 3: if (lc_ptr_is_err(ld_array_push(&arr, chunk))) result = lc_err(LC_ERR_NOSPC); break;
        case 4: {
            size_t count = ld_array_count(&arr), cut = n < count ? n : count;
            TEST_REQUIRE_OK(ld_array_remove_range(&arr, count - cut, cut));
            break;
        }
        default: TEST_REQUIRE_OK(ld_array_shrink(&arr)); break;
        }
        TEST_REQUIRE(!lc_is_err(result) || result.error == (int32_t)LC_ERR_NOSPC);
        TEST_REQUIRE_EQ(live_bytes() - before, arr.capacity * sizeof(uint64_t));
        TEST_REQUIRE(arr.capacity <= limits.max_count);
        TEST_REQUIRE(arr.capacity * sizeof(uint64_t) <= limits.max_bytes);
    }
    ld_array_check(&arr);
    ld_array_destroy(&arr);
    TEST_ASSERT_EQ(test_allocator.live, blocks);

    const ld_limits map_limits = { .max_count = 60, .max_bytes = 3000 };
    ld_hashmap map = ld_hashmap_create_keyed_with(map_key, lc_allocator_heap(), map_limits);
    char key[40];
    size_t refused = 0;
    for (int step = 0; step < 4000; step++) {
        uint64_t r = limit_draw();
        /* Keys of 1 to 32 bytes, of 64 names, so sets of keys held come
         * often, and removals find what they look for. */
        size_t length = 1 + (size_t)(r >> 8) % 32;
        for (size_t i = 0; i < length; i++) key[i] = (char)('a' + (r >> 20) % 64 % 26);
        key[0] = (char)('A' + (r >> 26) % 64 % 26);
        key[length] = '\0';
        switch (r % 8) {
        case 0: case 1: case 2: case 3: {
            lc_result result = ld_hashmap_set(&map, key, NULL);
            TEST_REQUIRE(!lc_is_err(result) || result.error == (int32_t)LC_ERR_NOSPC);
            refused += lc_is_err(result);
            break;
        }
        case 4: case 5: (void)ld_hashmap_remove(&map, key, NULL); break;
        case 6: TEST_REQUIRE_OK(ld_hashmap_shrink(&map)); break;
        default: if (r % 64 == 7) ld_hashmap_clear(&map, NULL); break;
        }
        TEST_REQUIRE_EQ(live_bytes() - before, map.capacity * sizeof(ld_hashmap_entry) + map.key_bytes);
        TEST_REQUIRE(live_bytes() - before <= map_limits.max_bytes);
        TEST_REQUIRE(ld_hashmap_count(&map) <= map_limits.max_count);
    }
    TEST_ASSERT(refused > 0);
    ld_hashmap_check(&map);
    ld_hashmap_destroy(&map);
    TEST_ASSERT_EQ(test_allocator.live, blocks);
}

/* The byte buffer, refused by each limit: LC_ERR_NOSPC, with no
 * allocation asked of the heap, no block freed, and the buffer as it was;
 * then, once bytes are consumed, the append succeeds without an
 * allocation, as the room consumed at the front is given back. */
static void test_bytes_limits_refuse_before_they_allocate(void) {
    size_t before = live_bytes(), blocks = test_allocator.live;
    uint8_t piece[64];
    lc_bytes_fill(piece, 'p', sizeof piece);

    /* max_bytes: 100 bytes hold 99 readable bytes and the NUL. */
    ld_bytes b = ld_bytes_create_with(lc_allocator_heap(), (ld_limits){ .max_count = LD_NO_LIMIT, .max_bytes = 100 });
    size_t n = 0;
    lc_result added;
    while (!lc_is_err(added = ld_bytes_append(&b, piece, 1))) n++;
    TEST_ASSERT_EQ(added.error, (int32_t)LC_ERR_NOSPC);
    TEST_ASSERT_EQ(n, (size_t)99);
    TEST_ASSERT_EQ(live_bytes() - before, (size_t)100);
    const uint8_t *data = b.data;
    test_allocator_reset(0);
    TEST_ASSERT_EQ(ld_bytes_reserve(&b, 1, NULL).error, (int32_t)LC_ERR_NOSPC);
    TEST_ASSERT_EQ(ld_bytes_append(&b, piece, 64).error, (int32_t)LC_ERR_NOSPC);
    TEST_ASSERT_EQ(test_allocator.allocations, (size_t)0);
    TEST_ASSERT_EQ(test_allocator.frees, (size_t)0);
    TEST_ASSERT(b.data == data);
    TEST_ASSERT_EQ(ld_bytes_count(&b), (size_t)99);
    TEST_ASSERT_OK(ld_bytes_consume(&b, 30));
    TEST_ASSERT_OK(ld_bytes_append(&b, piece, 30));   /* at max_bytes: the front given back */
    TEST_ASSERT_EQ(test_allocator.allocations, (size_t)0);
    TEST_ASSERT(b.data == data);
    ld_bytes_check(&b);
    ld_bytes_destroy(&b);
    TEST_ASSERT_EQ(test_allocator.live, blocks);

    /* max_count: the readable bytes, and a reserve's room with them. */
    ld_bytes c = ld_bytes_create_with(lc_allocator_heap(), (ld_limits){ .max_count = 40, .max_bytes = LD_NO_LIMIT });
    test_allocator_reset(0);
    TEST_ASSERT_EQ(ld_bytes_reserve(&c, 41, NULL).error, (int32_t)LC_ERR_NOSPC);
    TEST_ASSERT_EQ(test_allocator.allocations, (size_t)0);
    TEST_ASSERT_NULL(c.data);
    size_t room = 0;
    lc_result_ptr r = ld_bytes_reserve(&c, 40, &room);
    TEST_REQUIRE_PTR_OK(r);
    TEST_ASSERT_EQ(room, (size_t)40);   /* the block holds 63, the limit 40 */
    lc_bytes_copy(r.value, piece, 40);
    ld_bytes_commit(&c, 40);
    TEST_ASSERT_EQ(ld_bytes_append(&c, piece, 1).error, (int32_t)LC_ERR_NOSPC);
    TEST_ASSERT_EQ(test_allocator.allocations, (size_t)1);
    ld_bytes_check(&c);
    ld_bytes_destroy(&c);
    TEST_ASSERT_EQ(test_allocator.live, blocks);
}

/* A run of appends, reserves, commits, consumes and shrinks, each drawn
 * from the small generator: after each, the bytes the buffer holds of the
 * heap, counted here from its blocks, are its capacity, which max_bytes
 * counts, and never more than the limit; and the readable bytes are never
 * more than max_count. */
static void test_bytes_held_are_what_max_bytes_counts(void) {
    size_t before = live_bytes(), blocks = test_allocator.live;
    const ld_limits limits = { .max_count = 2000, .max_bytes = 3000 };
    ld_bytes b = ld_bytes_create_with(lc_allocator_heap(), limits);
    uint8_t chunk[400] = { 0 };
    size_t refused = 0;
    for (int step = 0; step < 6000; step++) {
        uint64_t r = limit_draw();
        size_t n = (size_t)(r >> 8) % 400;
        lc_result result = lc_ok(0);
        switch (r % 6) {
        case 0: case 1: result = ld_bytes_append(&b, chunk, n); break;
        case 2: {
            size_t room = 0;
            lc_result_ptr p = ld_bytes_reserve(&b, n, &room);
            result = (lc_result){ .value = 0, .error = p.error };
            if (lc_ptr_is_ok(p)) ld_bytes_commit(&b, room < n ? room : n);
            break;
        }
        case 3: case 4: {
            size_t count = ld_bytes_count(&b);
            TEST_REQUIRE_OK(ld_bytes_consume(&b, n < count ? n : count));
            break;
        }
        default: TEST_REQUIRE_OK(ld_bytes_shrink(&b)); break;
        }
        TEST_REQUIRE(!lc_is_err(result) || result.error == (int32_t)LC_ERR_NOSPC);
        refused += lc_is_err(result);
        TEST_REQUIRE_EQ(live_bytes() - before, b.capacity);
        TEST_REQUIRE(b.capacity <= limits.max_bytes);
        TEST_REQUIRE(ld_bytes_count(&b) <= limits.max_count);
    }
    TEST_ASSERT(refused > 0);
    ld_bytes_check(&b);
    ld_bytes_destroy(&b);
    TEST_ASSERT_EQ(test_allocator.live, blocks);
}

int main(int argc, char **argv, char **envp) {
    (void)envp;
    test_init(argc, argv);

    TEST_RUN(test_array_survives_each_failure_in_turn);
    TEST_RUN(test_hashmap_survives_each_failure_in_turn);
    TEST_RUN(test_bytemap_survives_each_failure_in_turn);
    TEST_RUN(test_bytemap_reserve_then_no_rehash_which_the_allocator_counts);
    TEST_RUN(test_ringbuf_survives_each_failure_in_turn);
    TEST_RUN(test_bytes_survives_each_failure_in_turn);
    TEST_RUN(test_bytes_refused_growth_gives_back_the_front);
    TEST_RUN(test_bytes_over_an_arena_and_a_buffer);
    TEST_RUN(test_bytes_with_a_zeroed_allocator_traps_at_the_first_allocation);
    TEST_RUN(test_every_free_gives_the_size_of_its_block);
    TEST_RUN(test_containers_over_an_arena);
    TEST_RUN(test_containers_over_a_buffer_that_runs_out);
    TEST_RUN(test_each_keeps_its_allocator);
    TEST_RUN(test_a_zeroed_allocator_traps_at_the_first_allocation);
    TEST_RUN(test_a_limit_refuses_before_it_allocates_and_a_removal_makes_room);
    TEST_RUN(test_the_bytes_held_are_what_max_bytes_counts);
    TEST_RUN(test_bytes_limits_refuse_before_they_allocate);
    TEST_RUN(test_bytes_held_are_what_max_bytes_counts);

    return test_main();
}
