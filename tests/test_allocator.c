/*
 * test_allocator.c — the containers over lightc's allocator
 * (<lightc/allocator.h>), and their failures of memory.
 *
 * Each container that allocates, the array, the hash map and the ring
 * buffer, keeps the allocator it was made with and passes the size of each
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
 *     and never more than it, through a run of growths and removals.
 *
 * test_pages_only runs each over pages, in a program that links no
 * heap.o, and test_containers_pages and test_check_pages run the suites
 * again with every container over pages.
 */

#include "test.h"
#include "test_allocator.h"
#include <lightc/allocator.h>
#include <lightc/format.h>
#include <lightc/memory.h>
#include <lightc/signal.h>
#include <lightdata/array.h>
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
 * Each free and reallocate gives the block's size
 * ======================================================================== */

/* Each container's frees and reallocates of the heap give the size the
 * block has, which the test allocator checks against its record: arrays
 * of odd element sizes through their growths, a map whose keys have
 * every length from 0 to 40, and rings of odd sizes. */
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

int main(int argc, char **argv, char **envp) {
    (void)envp;
    test_init(argc, argv);

    TEST_RUN(test_array_survives_each_failure_in_turn);
    TEST_RUN(test_hashmap_survives_each_failure_in_turn);
    TEST_RUN(test_ringbuf_survives_each_failure_in_turn);
    TEST_RUN(test_every_free_gives_the_size_of_its_block);
    TEST_RUN(test_containers_over_an_arena);
    TEST_RUN(test_containers_over_a_buffer_that_runs_out);
    TEST_RUN(test_each_keeps_its_allocator);
    TEST_RUN(test_a_zeroed_allocator_traps_at_the_first_allocation);
    TEST_RUN(test_a_limit_refuses_before_it_allocates_and_a_removal_makes_room);
    TEST_RUN(test_the_bytes_held_are_what_max_bytes_counts);

    return test_main();
}
