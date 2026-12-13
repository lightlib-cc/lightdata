/*
 * test_containers.c — tests for lightdata's containers (array, hashmap, ringbuf, list).
 */

#include "test.h"
#include "../src/internal.h"
#include <lightc/string.h>
#include <lightc/format.h>
#include <lightc/random.h>
#include <lightdata/array.h>
#include <lightdata/hashmap.h>
#include <lightdata/ringbuf.h>
#include <lightdata/list.h>
#include <lightc/thread.h>
#include <lightc/time.h>
#include <stdatomic.h>

/* ========================================================================
 * ld_array tests
 * ======================================================================== */

static void test_array_create(void) {
    ld_array arr = ld_array_create(sizeof(int32_t));
    TEST_ASSERT_EQ(ld_array_count(&arr), 0);
    TEST_ASSERT(ld_array_is_empty(&arr));
    ld_array_destroy(&arr);
}

static void test_array_push_and_get(void) {
    ld_array arr = ld_array_create(sizeof(int32_t));
    int32_t val = 42;
    lc_result_ptr pr = ld_array_push(&arr, &val);
    TEST_ASSERT_PTR_OK(pr);
    TEST_ASSERT_EQ(ld_array_count(&arr), 1);
    TEST_ASSERT(!ld_array_is_empty(&arr));

    int32_t *got = ld_array_get(&arr, 0);
    TEST_ASSERT_EQ(*got, 42);
    ld_array_destroy(&arr);
}

static void test_array_push_multiple(void) {
    ld_array arr = ld_array_create(sizeof(int32_t));
    for (int32_t i = 0; i < 100; i++) {
        (void)ld_array_push(&arr, &i);
    }
    TEST_ASSERT_EQ(ld_array_count(&arr), 100);

    for (int32_t i = 0; i < 100; i++) {
        int32_t *got = ld_array_get(&arr, (size_t)i);
        TEST_ASSERT_EQ(*got, i);
    }
    ld_array_destroy(&arr);
}

static void test_array_pop(void) {
    ld_array arr = ld_array_create(sizeof(int32_t));
    int32_t val = 99;
    (void)ld_array_push(&arr, &val);

    int32_t out = 0;
    bool ok = ld_array_pop(&arr, &out);
    TEST_ASSERT(ok);
    TEST_ASSERT_EQ(out, 99);
    TEST_ASSERT_EQ(ld_array_count(&arr), 0);
    ld_array_destroy(&arr);
}

static void test_array_pop_empty(void) {
    ld_array arr = ld_array_create(sizeof(int32_t));
    int32_t out = 0;
    bool ok = ld_array_pop(&arr, &out);
    TEST_ASSERT(!ok);
    ld_array_destroy(&arr);
}

static void test_array_clear(void) {
    ld_array arr = ld_array_create(sizeof(int32_t));
    int32_t val = 1;
    (void)ld_array_push(&arr, &val);
    (void)ld_array_push(&arr, &val);
    (void)ld_array_push(&arr, &val);
    TEST_ASSERT_EQ(ld_array_count(&arr), 3);

    ld_array_clear(&arr);
    TEST_ASSERT_EQ(ld_array_count(&arr), 0);
    TEST_ASSERT(ld_array_is_empty(&arr));
    ld_array_destroy(&arr);
}

static void test_array_insert(void) {
    ld_array arr = ld_array_create(sizeof(int32_t));
    int32_t vals[] = {10, 20, 30};
    (void)ld_array_push(&arr, &vals[0]);
    (void)ld_array_push(&arr, &vals[2]);

    /* Insert 20 at index 1 */
    lc_result_ptr pr = ld_array_insert(&arr, 1, &vals[1]);
    TEST_ASSERT_PTR_OK(pr);
    TEST_ASSERT_EQ(ld_array_count(&arr), 3);

    TEST_ASSERT_EQ(*(int32_t *)ld_array_get(&arr, 0), 10);
    TEST_ASSERT_EQ(*(int32_t *)ld_array_get(&arr, 1), 20);
    TEST_ASSERT_EQ(*(int32_t *)ld_array_get(&arr, 2), 30);
    ld_array_destroy(&arr);
}

static void test_array_remove(void) {
    ld_array arr = ld_array_create(sizeof(int32_t));
    int32_t vals[] = {10, 20, 30};
    for (int i = 0; i < 3; i++) (void)ld_array_push(&arr, &vals[i]);

    ld_array_remove(&arr, 1); /* remove 20 */
    TEST_ASSERT_EQ(ld_array_count(&arr), 2);
    TEST_ASSERT_EQ(*(int32_t *)ld_array_get(&arr, 0), 10);
    TEST_ASSERT_EQ(*(int32_t *)ld_array_get(&arr, 1), 30);
    ld_array_destroy(&arr);
}

static void test_array_reserve(void) {
    ld_array arr = ld_array_create(sizeof(int32_t));
    TEST_ASSERT_OK(ld_array_reserve(&arr, 1024));
    /* Should be able to push without reallocation */
    for (int32_t i = 0; i < 1024; i++) {
        (void)ld_array_push(&arr, &i);
    }
    TEST_ASSERT_EQ(ld_array_count(&arr), 1024);
    ld_array_destroy(&arr);
}

/* Integer-overflow hardening (H3): oversized reserves must fail cleanly —
 * neither wrap new_cap * element_size into an under-allocation (making every
 * later push an OOB write) nor let the capacity-doubling loop wrap to 0 and
 * spin forever. The array must stay fully usable after the failed reserve. */
static void test_array_reserve_overflow(void) {
    ld_array arr = ld_array_create(sizeof(uint64_t));
    uint64_t v = 42;
    TEST_ASSERT_PTR_OK(ld_array_push(&arr, &v));

    /* new_cap * 8 overflows size_t → must report NOMEM, not under-allocate. */
    TEST_ASSERT_ERR(ld_array_reserve(&arr, SIZE_MAX / 4));

    /* min_capacity beyond SIZE_MAX/2: unchecked doubling wraps to 0 and loops
     * forever. With the clamp this must terminate and fail (alloc rejects). */
    TEST_ASSERT_ERR(ld_array_reserve(&arr, SIZE_MAX - 1));

    /* Array is intact and still functional after the failed reserves. */
    TEST_ASSERT_EQ(ld_array_count(&arr), 1);
    TEST_ASSERT_EQ(*(uint64_t *)ld_array_get(&arr, 0), (uint64_t)42);
    v = 43;
    TEST_ASSERT_PTR_OK(ld_array_push(&arr, &v));
    TEST_ASSERT_EQ(*(uint64_t *)ld_array_get(&arr, 1), (uint64_t)43);

    ld_array_destroy(&arr);
}

static void test_array_destroy(void) {
    ld_array arr = ld_array_create(sizeof(int32_t));
    int32_t val = 1;
    (void)ld_array_push(&arr, &val);
    ld_array_destroy(&arr);
    TEST_ASSERT_EQ(ld_array_count(&arr), 0);
    TEST_ASSERT_NULL(ld_array_data(&arr));
}

/* ========================================================================
 * ld_hashmap tests
 * ======================================================================== */

static void test_hashmap_create(void) {
    ld_hashmap map = ld_hashmap_create();
    TEST_ASSERT_EQ(ld_hashmap_count(&map), 0);
    ld_hashmap_destroy(&map);
}

static void test_hashmap_set_and_get(void) {
    ld_hashmap map = ld_hashmap_create();
    TEST_ASSERT_OK(ld_hashmap_set(&map, "key1", (void *)100));
    TEST_ASSERT_EQ(ld_hashmap_count(&map), 1);

    void *val = ld_hashmap_get(&map, "key1");
    TEST_ASSERT_EQ((uintptr_t)val, 100);
    ld_hashmap_destroy(&map);
}

static void test_hashmap_get_missing(void) {
    ld_hashmap map = ld_hashmap_create();
    void *val = ld_hashmap_get(&map, "nonexistent");
    TEST_ASSERT_NULL(val);
    ld_hashmap_destroy(&map);
}

static void test_hashmap_overwrite(void) {
    ld_hashmap map = ld_hashmap_create();
    (void)ld_hashmap_set(&map, "key", (void *)1);
    (void)ld_hashmap_set(&map, "key", (void *)2);
    TEST_ASSERT_EQ(ld_hashmap_count(&map), 1);
    TEST_ASSERT_EQ((uintptr_t)ld_hashmap_get(&map, "key"), 2);
    ld_hashmap_destroy(&map);
}

static void test_hashmap_remove(void) {
    ld_hashmap map = ld_hashmap_create();
    (void)ld_hashmap_set(&map, "key", (void *)42);
    void *removed = ld_hashmap_remove(&map, "key");
    TEST_ASSERT_EQ((uintptr_t)removed, 42);
    TEST_ASSERT_EQ(ld_hashmap_count(&map), 0);
    TEST_ASSERT_NULL(ld_hashmap_get(&map, "key"));
    ld_hashmap_destroy(&map);
}

static void test_hashmap_remove_missing(void) {
    ld_hashmap map = ld_hashmap_create();
    void *removed = ld_hashmap_remove(&map, "nope");
    TEST_ASSERT_NULL(removed);
    ld_hashmap_destroy(&map);
}

static void test_hashmap_contains(void) {
    ld_hashmap map = ld_hashmap_create();
    (void)ld_hashmap_set(&map, "present", (void *)1);
    TEST_ASSERT(ld_hashmap_contains(&map, "present"));
    TEST_ASSERT(!ld_hashmap_contains(&map, "absent"));
    ld_hashmap_destroy(&map);
}

static void test_hashmap_count(void) {
    ld_hashmap map = ld_hashmap_create();
    TEST_ASSERT_EQ(ld_hashmap_count(&map), 0);
    (void)ld_hashmap_set(&map, "a", (void *)1);
    TEST_ASSERT_EQ(ld_hashmap_count(&map), 1);
    (void)ld_hashmap_set(&map, "b", (void *)2);
    TEST_ASSERT_EQ(ld_hashmap_count(&map), 2);
    ld_hashmap_remove(&map, "a");
    TEST_ASSERT_EQ(ld_hashmap_count(&map), 1);
    ld_hashmap_destroy(&map);
}

/* Callback for iterate test */
static bool _iterate_sum_cb(const char *key, void *value, void *user_data) {
    (void)key;
    uintptr_t *sum = user_data;
    *sum += (uintptr_t)value;
    return true;
}

static void test_hashmap_iterate(void) {
    ld_hashmap map = ld_hashmap_create();
    (void)ld_hashmap_set(&map, "a", (void *)10);
    (void)ld_hashmap_set(&map, "b", (void *)20);
    (void)ld_hashmap_set(&map, "c", (void *)30);

    uintptr_t sum = 0;
    ld_hashmap_iterate(&map, _iterate_sum_cb, &sum);
    TEST_ASSERT_EQ(sum, 60);
    ld_hashmap_destroy(&map);
}

static void test_hashmap_many_keys(void) {
    /*
     * Insert many keys to force hash collisions and table growth.
     * We generate keys like "key_000" .. "key_199" using the format builder.
     */
    ld_hashmap map = ld_hashmap_create();
    char keybuf[16];

    for (uintptr_t i = 0; i < 200; i++) {
        lc_format fmt = lc_format_start(keybuf, sizeof(keybuf));
        lc_format_add_text(&fmt, "key_");
        lc_format_add_unsigned_padded(&fmt, i, 3, '0');
        lc_format_finish(&fmt);

        TEST_ASSERT_OK(ld_hashmap_set(&map, keybuf, (void *)i));
    }
    TEST_ASSERT_EQ(ld_hashmap_count(&map), 200);

    /* Verify all keys are retrievable */
    for (uintptr_t i = 0; i < 200; i++) {
        lc_format fmt = lc_format_start(keybuf, sizeof(keybuf));
        lc_format_add_text(&fmt, "key_");
        lc_format_add_unsigned_padded(&fmt, i, 3, '0');
        lc_format_finish(&fmt);

        void *val = ld_hashmap_get(&map, keybuf);
        TEST_ASSERT_EQ((uintptr_t)val, i);
    }

    ld_hashmap_destroy(&map);
}

static void test_hashmap_destroy(void) {
    ld_hashmap map = ld_hashmap_create();
    (void)ld_hashmap_set(&map, "x", (void *)1);
    (void)ld_hashmap_set(&map, "y", (void *)2);
    ld_hashmap_destroy(&map);
    TEST_ASSERT_EQ(ld_hashmap_count(&map), 0);
}

/* ===== The map's key =====
 *
 * Each map hashes with SipHash-1-3 under a key of its own: from the
 * kernel's random pool, taken by the first ld_hashmap_set that allocates,
 * or the caller's, of ld_hashmap_create_keyed. These check that a map of
 * either kind holds its key as <lightdata/hashmap.h> says, that its
 * entries are placed by SipHash-1-3 of their strings under that key, and
 * what keying each map buys: two maps place the same keys differently,
 * keys chosen to collide under the map's earlier hash, FNV-1a, cost what
 * random keys do, and copying a map by iterating it costs what inserting
 * its keys in random order does. The costs are counted in probes, from
 * the entries' distances, so a slow machine does not change them.
 */

/* The SipHash reference's key, 00 01 .. 0f, and SipHash-1-3 of the empty
 * message under it, the first vector of tests/siphash_vectors.h, from
 * Rust's SipHasher13. */
static const uint8_t reference_key_bytes[16] = {
    0x00, 0x01, 0x02, 0x03, 0x04, 0x05, 0x06, 0x07, 0x08, 0x09, 0x0a, 0x0b, 0x0c, 0x0d, 0x0e, 0x0f,
};
#define HASH_OF_EMPTY_UNDER_REFERENCE_KEY 0xabac0158050fc4dcu

static const uint8_t *reference_key(void) {
    return reference_key_bytes;
}

static bool all_zero(const uint8_t *bytes, size_t length) {
    uint8_t any = 0;
    for (size_t i = 0; i < length; i++) any |= bytes[i];
    return any == 0;
}

static bool same_bytes(const uint8_t *a, const uint8_t *b, size_t length) {
    for (size_t i = 0; i < length; i++)
        if (a[i] != b[i]) return false;
    return true;
}

/* The key "<prefix><n>", padded to 6 digits, in buf. */
static const char *numbered_key(char *buf, size_t size, const char *prefix, uintptr_t n) {
    lc_format fmt = lc_format_start(buf, size);
    lc_format_add_text(&fmt, prefix);
    lc_format_add_unsigned_padded(&fmt, n, 6, '0');
    lc_format_finish(&fmt);
    return buf;
}

/* Every entry of map holds SipHash-1-3 of its string under the map's
 * key, and its distance from the slot that hash picks: the placement is
 * a function of the key and the strings alone. */
static size_t entries_not_placed_by_their_hash(const ld_hashmap *map) {
    size_t wrong = 0, mask = map->capacity - 1;
    for (size_t i = 0; i < map->capacity; i++) {
        const ld_hashmap_entry *e = &map->entries[i];
        if (e->key == NULL) continue;
        uint64_t hash = ld_siphash13(map->hash_key, e->key, lc_string_length(e->key));
        if (e->hash != hash || e->distance != ((i - (size_t)(hash & mask)) & mask)) wrong++;
    }
    return wrong;
}

/* --- The probes of a map's inserts, from its entries' distances --- */

/* The sum of the distances of the map's entries from their home slots. */
static size_t distance_sum(const ld_hashmap *map) {
    size_t sum = 0;
    for (size_t i = 0; i < map->capacity; i++)
        if (map->entries[i].key != NULL) sum += map->entries[i].distance;
    return sum;
}

/*
 * An insert walks from its key's home slot to the first empty slot, and
 * every entry from there back to where the key goes moves one slot on, as
 * Robin Hood moves them: so it adds to the sum of the distances the slots
 * it walked past, and its probes are one more than that. A growth
 * rehashes the table, so the sum is read before each set that grows it,
 * and again after; the set that grows it counts one probe.
 */
typedef struct {
    size_t probes;   /* of the sets so far, but those since the last growth */
    size_t since;    /* the sum of distances after the last growth */
} probe_meter;

/* Set a new key, counting its probes: false when the set failed, or when
 * the map grew where the meter did not expect it to, which a change of
 * the map's rule of growth would make, and the meter must follow. */
static bool metered_set(ld_hashmap *map, probe_meter *m, const char *key, void *value) {
    /* The map grows before one more entry would fill more than 3/4 of
     * its slots. */
    bool grows = map->capacity == 0 || map->count + 1 > map->capacity - map->capacity / 4;
    size_t capacity = map->capacity;
    if (grows) m->probes += distance_sum(map) - m->since;
    if (lc_is_err(ld_hashmap_set(map, key, value))) return false;
    if ((map->capacity != capacity) != grows) return false;
    if (grows) m->since = distance_sum(map);
    m->probes++;
    return true;
}

/* The probes of every set so far. */
static size_t meter_total(const ld_hashmap *map, const probe_meter *m) {
    return m->probes + distance_sum(map) - m->since;
}

static void print_probes(const char *what, size_t probes, size_t keys) {
    _test_print_text("  ");
    _test_print_text(what);
    _test_print_text(": ");
    lc_print_unsigned(TEST_FD, probes);
    _test_print_text(" probes for ");
    lc_print_unsigned(TEST_FD, keys);
    _test_print_text(" keys\n");
}

/* --- The two kinds of map --- */

/* ld_hashmap_create allocates nothing and has no key yet; its first set
 * takes one, and a later set keeps it. */
static void test_hashmap_create_takes_its_key_at_its_first_set(void) {
    ld_hashmap map = ld_hashmap_create();
    TEST_ASSERT_NULL(map.entries);
    TEST_ASSERT_EQ(map.capacity, (size_t)0);
    TEST_ASSERT(!map.keyed);
    TEST_ASSERT(all_zero(map.hash_key, sizeof map.hash_key));
    TEST_ASSERT_NULL(ld_hashmap_get(&map, "a"));
    TEST_ASSERT(!ld_hashmap_contains(&map, "a"));
    TEST_ASSERT_NULL(ld_hashmap_remove(&map, "a"));
    TEST_ASSERT(!map.keyed);

    TEST_REQUIRE_OK(ld_hashmap_set(&map, "a", (void *)1));
    TEST_ASSERT(map.keyed);
    TEST_ASSERT(!all_zero(map.hash_key, sizeof map.hash_key));   /* once in 2^128 runs */
    uint8_t first[16];
    lc_bytes_copy(first, map.hash_key, sizeof first);

    char buf[16];
    for (uintptr_t i = 0; i < 100; i++)
        TEST_REQUIRE_OK(ld_hashmap_set(&map, numbered_key(buf, sizeof buf, "k", i), (void *)(i + 2)));
    TEST_ASSERT(same_bytes(first, map.hash_key, sizeof first));
    TEST_ASSERT_EQ(entries_not_placed_by_their_hash(&map), (size_t)0);
    ld_hashmap_destroy(&map);
}

/* ld_hashmap_create_keyed copies the caller's key, allocates nothing, and
 * hashes with that key from its first set on. */
static void test_hashmap_create_keyed_copies_the_callers_key(void) {
    uint8_t key[16];
    lc_bytes_copy(key, reference_key(), sizeof key);
    ld_hashmap map = ld_hashmap_create_keyed(key);
    TEST_ASSERT_NULL(map.entries);
    TEST_ASSERT_EQ(map.capacity, (size_t)0);
    TEST_ASSERT(map.keyed);
    TEST_ASSERT(same_bytes(map.hash_key, reference_key(), 16));

    lc_bytes_fill(key, 0xee, sizeof key);   /* the map has its own copy */
    TEST_REQUIRE_OK(ld_hashmap_set(&map, "a", (void *)1));
    TEST_ASSERT(same_bytes(map.hash_key, reference_key(), 16));
    TEST_ASSERT_EQ(entries_not_placed_by_their_hash(&map), (size_t)0);
    ld_hashmap_destroy(&map);
}

/* A caller's key places keys the same way on every run: the empty string
 * lands where SipHash-1-3's known answer for it under the reference's key
 * says, every entry where its hash under that key says, and two maps of
 * the one key hold the same keys in the same slots. */
static void test_hashmap_callers_key_places_keys_alike_on_every_run(void) {
    uint64_t want = HASH_OF_EMPTY_UNDER_REFERENCE_KEY;
    ld_hashmap map = ld_hashmap_create_keyed(reference_key());
    TEST_REQUIRE_OK(ld_hashmap_set(&map, "", (void *)7));
    TEST_REQUIRE_EQ(map.capacity, (size_t)16);
    size_t slot = (size_t)(want & 15);
    TEST_REQUIRE_NOT_NULL(map.entries[slot].key);
    TEST_ASSERT_EQ(map.entries[slot].key[0], '\0');
    TEST_ASSERT_EQ(map.entries[slot].hash, want);
    TEST_ASSERT_EQ((uintptr_t)map.entries[slot].value, (uintptr_t)7);

    ld_hashmap other = ld_hashmap_create_keyed(reference_key());
    TEST_REQUIRE_OK(ld_hashmap_set(&other, "", (void *)7));
    char buf[16];
    for (uintptr_t i = 0; i < 1000; i++) {
        TEST_REQUIRE_OK(ld_hashmap_set(&map, numbered_key(buf, sizeof buf, "k", i), (void *)i));
        TEST_REQUIRE_OK(ld_hashmap_set(&other, buf, (void *)i));
    }
    TEST_ASSERT_EQ(entries_not_placed_by_their_hash(&map), (size_t)0);
    TEST_REQUIRE_EQ(map.capacity, other.capacity);
    size_t differ = 0;
    for (size_t i = 0; i < map.capacity; i++) {
        const char *a = map.entries[i].key, *b = other.entries[i].key;
        if ((a == NULL) != (b == NULL) ||
            (a != NULL && !lc_string_equal(a, lc_string_length(a), b, lc_string_length(b)))) differ++;
    }
    TEST_ASSERT_EQ(differ, (size_t)0);
    ld_hashmap_destroy(&other);
    ld_hashmap_destroy(&map);
}

/* The keys of both maps that are in the same slot in each. */
static size_t keys_in_the_same_slot(const ld_hashmap *a, const ld_hashmap *b) {
    size_t same = 0;
    for (size_t i = 0; i < a->capacity && i < b->capacity; i++) {
        const char *x = a->entries[i].key, *y = b->entries[i].key;
        if (x != NULL && y != NULL && lc_string_equal(x, lc_string_length(x), y, lc_string_length(y))) same++;
    }
    return same;
}

/* Two maps given the same 1,000 keys place them differently, whether each
 * took its key from the kernel or two callers gave them two: for random
 * placements, about one key of the 1,000 shares its slot in the two
 * tables of 2,048. */
static void test_hashmap_two_maps_place_the_same_keys_differently(void) {
    uint8_t second_key[16];
    lc_bytes_copy(second_key, reference_key(), sizeof second_key);
    second_key[15] ^= 1;
    ld_hashmap maps[4] = {
        ld_hashmap_create(), ld_hashmap_create(),
        ld_hashmap_create_keyed(reference_key()), ld_hashmap_create_keyed(second_key),
    };
    char buf[16];
    for (uintptr_t i = 0; i < 1000; i++)
        for (size_t m = 0; m < 4; m++)
            TEST_REQUIRE_OK(ld_hashmap_set(&maps[m], numbered_key(buf, sizeof buf, "k", i), (void *)i));

    TEST_ASSERT(!same_bytes(maps[0].hash_key, maps[1].hash_key, 16));   /* once in 2^128 runs */
    for (size_t m = 0; m < 4; m += 2) {
        TEST_REQUIRE_EQ(maps[m].capacity, (size_t)2048);
        TEST_ASSERT(keys_in_the_same_slot(&maps[m], &maps[m + 1]) <= 1000 / 8);
    }
    for (size_t m = 0; m < 4; m++) ld_hashmap_destroy(&maps[m]);
}

/* ld_hashmap_destroy wipes the key, of either kind, and leaves the map as
 * ld_hashmap_create makes it: its next set takes a new key. */
static void test_hashmap_destroy_wipes_the_key(void) {
    ld_hashmap map = ld_hashmap_create_keyed(reference_key());
    TEST_REQUIRE_OK(ld_hashmap_set(&map, "a", (void *)1));
    ld_hashmap_destroy(&map);
    TEST_ASSERT(!map.keyed);
    TEST_ASSERT(all_zero(map.hash_key, sizeof map.hash_key));
    TEST_ASSERT_NULL(map.entries);
    TEST_ASSERT_EQ(map.capacity, (size_t)0);
    TEST_ASSERT_EQ(ld_hashmap_count(&map), (size_t)0);

    TEST_REQUIRE_OK(ld_hashmap_set(&map, "a", (void *)2));
    TEST_ASSERT(map.keyed);
    TEST_ASSERT(!same_bytes(map.hash_key, reference_key(), 16));
    uint8_t taken[16];
    lc_bytes_copy(taken, map.hash_key, sizeof taken);
    ld_hashmap_destroy(&map);
    TEST_ASSERT(!map.keyed);
    TEST_ASSERT(all_zero(map.hash_key, sizeof map.hash_key));

    TEST_REQUIRE_OK(ld_hashmap_set(&map, "a", (void *)3));
    TEST_ASSERT(!same_bytes(map.hash_key, taken, 16));   /* once in 2^128 runs */
    TEST_ASSERT_EQ((uintptr_t)ld_hashmap_get(&map, "a"), (uintptr_t)3);
    ld_hashmap_destroy(&map);
}

/* ld_wipe zeroes exactly the bytes it is given, at any length and offset,
 * and takes NULL with length 0. */
static void test_wipe_zeroes_the_bytes_it_is_given(void) {
    uint8_t buf[64];
    for (size_t offset = 0; offset < 8; offset++) {
        for (size_t length = 0; length <= 40; length++) {
            lc_bytes_fill(buf, 0xa5, sizeof buf);
            ld_wipe(buf + offset, length);
            size_t wrong = 0;
            for (size_t i = 0; i < sizeof buf; i++) {
                bool inside = i >= offset && i < offset + length;
                wrong += buf[i] != (inside ? 0 : 0xa5);
            }
            TEST_ASSERT_EQ(wrong, (size_t)0);
        }
    }
    ld_wipe(NULL, 0);
}

/* --- Without getrandom: a filter that refuses it --- */

#define SECCOMP_RET_KILL_PROCESS 0x80000000u
#define SECCOMP_RET_ERRNO        0x00050000u
#define SECCOMP_RET_ALLOW        0x7fff0000u
#define BPF_LD_W_ABS             0x20    /* BPF_LD | BPF_W | BPF_ABS */
#define BPF_JEQ_K                0x15    /* BPF_JMP | BPF_JEQ | BPF_K */
#define BPF_RET_K                0x06    /* BPF_RET | BPF_K */
#if defined(__x86_64__)
#define AUDIT_ARCH_THIS 0xc000003eu      /* AUDIT_ARCH_X86_64 */
#elif defined(__aarch64__)
#define AUDIT_ARCH_THIS 0xc00000b7u      /* AUDIT_ARCH_AARCH64 */
#endif

typedef struct {
    uint16_t code;
    uint8_t  jt;
    uint8_t  jf;
    uint32_t k;
} bpf_insn;

typedef struct {
    uint16_t        length;
    const bpf_insn *filter;
} bpf_program;

static bool enter_filter(const bpf_insn *filter, uint16_t length) {
    bpf_program program = { length, filter };
    if (lc_kernel_prctl(PR_SET_NO_NEW_PRIVS, 1, 0, 0, 0) != 0) return false;
    return lc_kernel_prctl(PR_SET_SECCOMP, SECCOMP_MODE_FILTER, (uint64_t)(uintptr_t)&program, 0, 0) == 0;
}

/* Does a seccomp filter work here? A child installs one that allows every
 * call of this arch and kills the process on any other: qemu-user, which
 * refuses it or hands it to its own process, makes the child exit 1 or
 * die. */
static bool seccomp_works(void) {
    static const bpf_insn allow_all[] = {
        { BPF_LD_W_ABS, 0, 0, 4 },                        /* arch */
        { BPF_JEQ_K, 1, 0, AUDIT_ARCH_THIS },
        { BPF_RET_K, 0, 0, SECCOMP_RET_KILL_PROCESS },
        { BPF_RET_K, 0, 0, SECCOMP_RET_ALLOW },
    };
    lc_sysret pid = lc_kernel_fork();
    if (pid == 0) lc_kernel_exit(enter_filter(allow_all, 4) ? 0 : 1);
    int32_t status = 1;
    if (pid > 0) (void)lc_kernel_wait_for_child((int32_t)pid, &status, 0);
    return status == 0;
}

/* Under a filter that answers getrandom with EPERM, as a sandbox may, a
 * map of ld_hashmap_create cannot take its key: its set fails with that
 * error and leaves it with no key and no table, as it was. A map of
 * ld_hashmap_create_keyed makes no call for its key, and works. Each test
 * runs in a process of its own, so the filter ends with this one. */
static void test_hashmap_set_without_getrandom(void) {
    if (!seccomp_works()) TEST_SKIP("seccomp filters do not work here, as under qemu-user");
    const bpf_insn refuse_getrandom[] = {
        { BPF_LD_W_ABS, 0, 0, 4 },                        /* arch */
        { BPF_JEQ_K, 0, 2, AUDIT_ARCH_THIS },
        { BPF_LD_W_ABS, 0, 0, 0 },                        /* nr */
        { BPF_JEQ_K, 1, 0, SYS_getrandom },
        { BPF_RET_K, 0, 0, SECCOMP_RET_ALLOW },
        { BPF_RET_K, 0, 0, SECCOMP_RET_ERRNO | LC_ERR_PERM },
    };
    TEST_REQUIRE(enter_filter(refuse_getrandom, 6));

    ld_hashmap map = ld_hashmap_create();
    lc_result r = ld_hashmap_set(&map, "a", (void *)1);
    TEST_ASSERT_EQ(r.error, (int32_t)LC_ERR_PERM);
    TEST_ASSERT(!map.keyed);
    TEST_ASSERT(all_zero(map.hash_key, sizeof map.hash_key));
    TEST_ASSERT_NULL(map.entries);
    TEST_ASSERT_EQ(ld_hashmap_count(&map), (size_t)0);
    ld_hashmap_destroy(&map);

    ld_hashmap keyed = ld_hashmap_create_keyed(reference_key());
    char buf[16];
    for (uintptr_t i = 0; i < 100; i++)
        TEST_REQUIRE_OK(ld_hashmap_set(&keyed, numbered_key(buf, sizeof buf, "k", i), (void *)(i + 1)));
    TEST_ASSERT_EQ(ld_hashmap_count(&keyed), (size_t)100);
    TEST_ASSERT_EQ((uintptr_t)ld_hashmap_get(&keyed, numbered_key(buf, sizeof buf, "k", 42)), (uintptr_t)43);
    ld_hashmap_destroy(&keyed);
}

/* --- Checked arithmetic --- */

/* A table whose doubled size in slots, or in bytes, does not fit in a
 * size_t is not grown: the set fails with LC_ERR_NOMEM before it touches
 * the table, and the map is as it was. The map here is made by hand, its
 * capacity a lie the set must not act on; its 16 slots are never read. */
static void test_hashmap_growth_that_does_not_fit_fails(void) {
    static ld_hashmap_entry slots[16];
    const size_t capacities[] = {
        ((size_t)1 << 59),          /* 2^60 slots fit, 2^60 * 32 bytes do not */
        ((size_t)1 << 63),          /* 2^64 slots do not */
    };
    for (size_t c = 0; c < sizeof capacities / sizeof capacities[0]; c++) {
        ld_hashmap map = ld_hashmap_create_keyed(reference_key());
        map.entries  = slots;
        map.capacity = capacities[c];
        map.count    = capacities[c] - capacities[c] / 4;   /* full: the next set grows */
        lc_result r = ld_hashmap_set(&map, "a", (void *)1);
        TEST_ASSERT_EQ(r.error, (int32_t)LC_ERR_NOMEM);
        TEST_ASSERT(map.entries == slots);
        TEST_ASSERT_EQ(map.capacity, capacities[c]);
        TEST_ASSERT_EQ(map.count, capacities[c] - capacities[c] / 4);
    }
    for (size_t i = 0; i < 16; i++) TEST_ASSERT_NULL(slots[i].key);
}

/* --- What a key per map buys, in probes --- */

#define FNV_KEYS     65536
#define FNV_LOW_BITS 12        /* the home slot is the same in tables of up to 4,096 slots */
#define FNV_DIGITS   6         /* a key found: "u" and 6 digits */
#define RANDOM_HEX   14        /* a random key: "r" and 14 hex digits */
#define FNV_KEY_SIZE 16        /* the longer, with its NUL */

static char fnv_keys[FNV_KEYS][FNV_KEY_SIZE];
static char random_keys[FNV_KEYS][FNV_KEY_SIZE];

/* FNV-1a, 32 bits, as src/containers.c hashed keys before each map had a
 * key of its own. */
#define FNV1A_BASIS 2166136261u
static uint32_t fnv1a_byte(uint32_t hash, char byte) {
    return (hash ^ (uint8_t)byte) * 16777619u;
}

static const char digit_chars[64] = "0123456789ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz-_";

/* Fill fnv_keys with keys "u" and 6 digits whose FNV-1a hashes have their
 * low FNV_LOW_BITS bits 0: every key in turn, counting in base 64, with
 * the hash of each prefix kept, so a key costs one step of the hash. Some
 * 2^12 keys are tried for each one found. False when they ran out. */
static bool find_fnv_keys(void) {
    const uint32_t mask = ((uint32_t)1 << FNV_LOW_BITS) - 1;
    uint8_t digit[FNV_DIGITS] = {0};
    uint32_t prefix[FNV_DIGITS];   /* prefix[i]: the hash of "u" and the digits before i */
    prefix[0] = fnv1a_byte(FNV1A_BASIS, 'u');
    for (int i = 1; i < FNV_DIGITS; i++) prefix[i] = fnv1a_byte(prefix[i - 1], digit_chars[0]);

    size_t count = 0;
    while (count < FNV_KEYS) {
        for (int last = 0; last < 64 && count < FNV_KEYS; last++) {
            if ((fnv1a_byte(prefix[FNV_DIGITS - 1], digit_chars[last]) & mask) != 0) continue;
            char *key = fnv_keys[count++];
            key[0] = 'u';
            for (int i = 0; i < FNV_DIGITS - 1; i++) key[1 + i] = digit_chars[digit[i]];
            key[FNV_DIGITS] = digit_chars[last];
            key[FNV_DIGITS + 1] = '\0';
        }
        int i = FNV_DIGITS - 2;
        while (i >= 0 && ++digit[i] == 64) digit[i--] = 0;
        if (i < 0) return false;
        for (int j = i; j < FNV_DIGITS - 1; j++) prefix[j + 1] = fnv1a_byte(prefix[j], digit_chars[digit[j]]);
    }
    return true;
}

/* Fill random_keys with "r" and 14 random hex digits each: 56 bits, so two
 * of the 65,536 are the same once in some 10^7 runs, which then fails the
 * count of insert_probes. */
static bool make_random_keys(void) {
    for (size_t n = 0; n < FNV_KEYS; n++) {
        char *key = random_keys[n];
        key[0] = 'r';
        if (lc_is_err(lc_random_hex(key + 1, RANDOM_HEX))) return false;
        key[1 + RANDOM_HEX] = '\0';
    }
    return true;
}

/* The probes of setting keys[0..FNV_KEYS) in map, in order, or 0 when a
 * set failed, or the map does not hold them all after. */
static size_t insert_probes(ld_hashmap *map, char (*keys)[FNV_KEY_SIZE]) {
    probe_meter m = {0, 0};
    for (size_t i = 0; i < FNV_KEYS; i++)
        if (!metered_set(map, &m, keys[i], NULL)) return 0;
    return ld_hashmap_count(map) == FNV_KEYS ? meter_total(map, &m) : 0;
}

/* 2^16 keys chosen to share their home slots under FNV-1a insert as fast
 * as 2^16 random keys, within a quarter, in a map of either kind: about
 * 3.3 probes each. Under FNV-1a they would share their home slot in every
 * table up to 4,096 slots, and fall in 32 slots of the 131,072 the map
 * ends with. */
static void test_hashmap_keys_colliding_under_fnv1a_insert_as_fast_as_random_keys(void) {
    TEST_REQUIRE(find_fnv_keys());
    TEST_REQUIRE(make_random_keys());
    for (int kind = 0; kind < 2; kind++) {
        ld_hashmap colliding_map = kind == 0 ? ld_hashmap_create() : ld_hashmap_create_keyed(reference_key());
        ld_hashmap random_map = ld_hashmap_create();
        size_t colliding = insert_probes(&colliding_map, fnv_keys);
        size_t random = insert_probes(&random_map, random_keys);
        TEST_REQUIRE(colliding != 0 && random != 0);
        TEST_ASSERT_EQ(colliding_map.capacity, (size_t)131072);
        if (4 * colliding > 5 * random) {
            print_probes(kind == 0 ? "keys of FNV-1a's home slots, kernel's key" : "keys of FNV-1a's home slots, caller's key",
                         colliding, FNV_KEYS);
            print_probes("random keys", random, FNV_KEYS);
        }
        TEST_ASSERT(4 * colliding <= 5 * random);
        ld_hashmap_destroy(&random_map);
        ld_hashmap_destroy(&colliding_map);
    }
}

/* --- Copying a map by iterating it --- */

#define COPY_KEYS 80000        /* 0.61 of the 131,072 slots they end in */

typedef struct {
    ld_hashmap *map;
    probe_meter meter;
    bool        failed;
} map_copy;

static bool copy_one(const char *key, void *value, void *user_data) {
    map_copy *c = user_data;
    if (!metered_set(c->map, &c->meter, key, value)) {
        c->failed = true;
        return false;
    }
    return true;
}

/* Set keys "c000000" up to n in first, in that order, which its key makes
 * a random order of its slots, then copy first into second by iterating
 * it; give the probes of each, or false when a set failed. */
static bool copy_probes(ld_hashmap *first, ld_hashmap *second, uintptr_t n,
                        size_t *random_order, size_t *copied) {
    probe_meter m = {0, 0};
    char buf[16];
    for (uintptr_t i = 0; i < n; i++)
        if (!metered_set(first, &m, numbered_key(buf, sizeof buf, "c", i), (void *)(i + 1))) return false;
    *random_order = meter_total(first, &m);
    map_copy c = { second, {0, 0}, false };
    ld_hashmap_iterate(first, copy_one, &c);
    *copied = meter_total(second, &c.meter);
    return !c.failed && ld_hashmap_count(first) == n && ld_hashmap_count(second) == n;
}

/* Copying a map of 80,000 keys into another by iterating it takes no more
 * than twice the probes of inserting them in random order: about 3.3 an
 * insert, each way. */
static void test_hashmap_copy_by_iterating_costs_what_random_order_does(void) {
    ld_hashmap first = ld_hashmap_create(), second = ld_hashmap_create();
    size_t random_order = 0, copied = 0;
    TEST_REQUIRE(copy_probes(&first, &second, COPY_KEYS, &random_order, &copied));
    TEST_ASSERT_EQ(first.capacity, (size_t)131072);
    if (copied > 2 * random_order) {
        print_probes("the first map, in random order", random_order, COPY_KEYS);
        print_probes("its copy, by iterating it", copied, COPY_KEYS);
    }
    TEST_ASSERT(copied <= 2 * random_order);
    char buf[16];
    size_t right = 0;
    for (uintptr_t i = 0; i < COPY_KEYS; i++)
        right += (uintptr_t)ld_hashmap_get(&second, numbered_key(buf, sizeof buf, "c", i)) == i + 1;
    TEST_ASSERT_EQ(right, (size_t)COPY_KEYS);
    ld_hashmap_destroy(&second);
    ld_hashmap_destroy(&first);
}

/* Why ld_hashmap_create_keyed asks for a key per map, and a check that the
 * meter above sees what it measures: two maps given the same key place
 * keys alike, and a copy from one to the other piles up, here at 20,000
 * keys, at a load of 0.61, far past twice the probes of random order. */
static void test_hashmap_copy_between_maps_of_one_key_piles_up(void) {
    ld_hashmap first = ld_hashmap_create_keyed(reference_key());
    ld_hashmap second = ld_hashmap_create_keyed(reference_key());
    size_t random_order = 0, copied = 0;
    TEST_REQUIRE(copy_probes(&first, &second, 20000, &random_order, &copied));
    TEST_ASSERT_EQ(first.capacity, (size_t)32768);
    if (copied <= 10 * random_order) {
        print_probes("the first map, in random order", random_order, 20000);
        print_probes("its copy into a map of the same key", copied, 20000);
    }
    TEST_ASSERT(copied > 10 * random_order);
    ld_hashmap_destroy(&second);
    ld_hashmap_destroy(&first);
}

/* ========================================================================
 * ld_ringbuf tests
 * ======================================================================== */

static void test_ringbuf_create(void) {
    ld_ringbuf ring = ld_ringbuf_create(sizeof(int32_t), 8);
    TEST_ASSERT(ld_ringbuf_is_empty(&ring));
    TEST_ASSERT(!ld_ringbuf_is_full(&ring));
    TEST_ASSERT_EQ(ld_ringbuf_count(&ring), 0);
    ld_ringbuf_destroy(&ring);
}

static void test_ringbuf_push_pop(void) {
    ld_ringbuf ring = ld_ringbuf_create(sizeof(int32_t), 8);
    int32_t val = 42;
    TEST_ASSERT_OK(ld_ringbuf_push(&ring, &val));
    TEST_ASSERT_EQ(ld_ringbuf_count(&ring), 1);

    int32_t out = 0;
    bool ok = ld_ringbuf_pop(&ring, &out);
    TEST_ASSERT(ok);
    TEST_ASSERT_EQ(out, 42);
    TEST_ASSERT_EQ(ld_ringbuf_count(&ring), 0);
    ld_ringbuf_destroy(&ring);
}

static void test_ringbuf_peek(void) {
    ld_ringbuf ring = ld_ringbuf_create(sizeof(int32_t), 8);
    int32_t val = 77;
    (void)ld_ringbuf_push(&ring, &val);

    int32_t *peeked = ld_ringbuf_peek(&ring);
    TEST_ASSERT_NOT_NULL(peeked);
    TEST_ASSERT_EQ(*peeked, 77);
    /* Count should not change */
    TEST_ASSERT_EQ(ld_ringbuf_count(&ring), 1);
    ld_ringbuf_destroy(&ring);
}

static void test_ringbuf_peek_empty(void) {
    ld_ringbuf ring = ld_ringbuf_create(sizeof(int32_t), 8);
    TEST_ASSERT_NULL(ld_ringbuf_peek(&ring));
    ld_ringbuf_destroy(&ring);
}

static void test_ringbuf_pop_empty(void) {
    ld_ringbuf ring = ld_ringbuf_create(sizeof(int32_t), 8);
    int32_t out = 0;
    bool ok = ld_ringbuf_pop(&ring, &out);
    TEST_ASSERT(!ok);
    ld_ringbuf_destroy(&ring);
}

static void test_ringbuf_full(void) {
    ld_ringbuf ring = ld_ringbuf_create(sizeof(int32_t), 4);
    /* Capacity is next power of 2, so 4 */
    for (int32_t i = 0; i < 4; i++) {
        TEST_ASSERT_OK(ld_ringbuf_push(&ring, &i));
    }
    TEST_ASSERT(ld_ringbuf_is_full(&ring));

    /* Push should fail when full */
    int32_t extra = 99;
    TEST_ASSERT_ERR(ld_ringbuf_push(&ring, &extra));
    ld_ringbuf_destroy(&ring);
}

static void test_ringbuf_wraparound(void) {
    /*
     * Fill, drain half, fill again to exercise wrap-around.
     * Capacity = 4 (power of 2).
     */
    ld_ringbuf ring = ld_ringbuf_create(sizeof(int32_t), 4);

    /* Push 4 elements: 0, 1, 2, 3 */
    for (int32_t i = 0; i < 4; i++) {
        (void)ld_ringbuf_push(&ring, &i);
    }

    /* Pop 2 elements: should get 0, 1 */
    int32_t out;
    ld_ringbuf_pop(&ring, &out);
    TEST_ASSERT_EQ(out, 0);
    ld_ringbuf_pop(&ring, &out);
    TEST_ASSERT_EQ(out, 1);

    /* Now count=2, push 2 more: 10, 11 (these wrap around) */
    int32_t v10 = 10, v11 = 11;
    TEST_ASSERT_OK(ld_ringbuf_push(&ring, &v10));
    TEST_ASSERT_OK(ld_ringbuf_push(&ring, &v11));
    TEST_ASSERT_EQ(ld_ringbuf_count(&ring), 4);

    /* Pop all: should get 2, 3, 10, 11 */
    ld_ringbuf_pop(&ring, &out);
    TEST_ASSERT_EQ(out, 2);
    ld_ringbuf_pop(&ring, &out);
    TEST_ASSERT_EQ(out, 3);
    ld_ringbuf_pop(&ring, &out);
    TEST_ASSERT_EQ(out, 10);
    ld_ringbuf_pop(&ring, &out);
    TEST_ASSERT_EQ(out, 11);

    TEST_ASSERT(ld_ringbuf_is_empty(&ring));
    ld_ringbuf_destroy(&ring);
}

static void test_ringbuf_clear(void) {
    ld_ringbuf ring = ld_ringbuf_create(sizeof(int32_t), 8);
    int32_t val = 1;
    (void)ld_ringbuf_push(&ring, &val);
    (void)ld_ringbuf_push(&ring, &val);
    ld_ringbuf_clear(&ring);
    TEST_ASSERT(ld_ringbuf_is_empty(&ring));
    TEST_ASSERT_EQ(ld_ringbuf_count(&ring), 0);
    ld_ringbuf_destroy(&ring);
}

static void test_ringbuf_destroy(void) {
    ld_ringbuf ring = ld_ringbuf_create(sizeof(int32_t), 8);
    int32_t val = 5;
    (void)ld_ringbuf_push(&ring, &val);
    ld_ringbuf_destroy(&ring);
    TEST_ASSERT_NULL(ring.data);
}

/* ===== M5: single-producer / single-consumer across threads =====
 *
 * A producer thread pushes 0..N-1 through a small ring while the consumer (this
 * thread) pops them. A missing release on `tail` (or acquire on the reader)
 * would let the consumer observe a bumped index before the slot write, reading
 * torn/garbage data; a lost or duplicated slot would break the strict 0,1,2,...
 * sequence. The small ring forces thousands of wrap-arounds so the SPSC
 * hand-off is exercised heavily. (On strongly-ordered x86 a missing barrier may
 * not surface at runtime, but the fix is required by the C memory model — a
 * data race on plain size_t indices is UB the compiler may reorder at -O2.)
 */
#define SPSC_N 100000
static ld_ringbuf spsc_ring;

static int32_t spsc_producer(void *arg) {
    (void)arg;
    for (int32_t i = 0; i < SPSC_N; i++) {
        while (lc_is_err(ld_ringbuf_push(&spsc_ring, &i))) {
            /* ring full — spin until the consumer frees a slot */
        }
    }
    return 0;
}

static void test_ringbuf_spsc_concurrent(void) {
    spsc_ring = ld_ringbuf_create(sizeof(int32_t), 64);  /* small => many wraps */
    TEST_ASSERT_NOT_NULL(spsc_ring.data);

    lc_thread prod;
    TEST_ASSERT_OK(lc_thread_create(&prod, spsc_producer, NULL));

    int32_t expected = 0;
    while (expected < SPSC_N) {
        int32_t v;
        if (ld_ringbuf_pop(&spsc_ring, &v)) {
            TEST_ASSERT_EQ(v, expected);  /* in order, no gaps, no garbage */
            expected++;
        }
    }

    lc_thread_join(&prod);
    TEST_ASSERT_EQ(expected, SPSC_N);
    TEST_ASSERT(ld_ringbuf_is_empty(&spsc_ring));
    ld_ringbuf_destroy(&spsc_ring);
}

static void test_ringbuf_fifo_order(void) {
    ld_ringbuf ring = ld_ringbuf_create(sizeof(int32_t), 16);
    for (int32_t i = 0; i < 10; i++) {
        (void)ld_ringbuf_push(&ring, &i);
    }
    for (int32_t i = 0; i < 10; i++) {
        int32_t out;
        ld_ringbuf_pop(&ring, &out);
        TEST_ASSERT_EQ(out, i);
    }
    ld_ringbuf_destroy(&ring);
}

/* ===== Observers: a third thread reads the ring while both sides run =====
 *
 * A producer thread and a consumer thread keep at least `floor` elements in
 * a ring of capacity 8, the consumer popping only what its count says lies
 * above the floor, while the test's own thread, a third one, calls count
 * and is_empty in a loop. ringbuf.h promises that thread a count no greater
 * than the capacity and no less than a floor the two sides keep, and so,
 * with a floor of 1 or more, never empty. That is all it checks there: a
 * third thread's is_full may be true of a ring that was never full, and its
 * count may be one the ring never held, as when pushes and pops both land
 * between its two reads.
 *
 * With a floor of 1 the ring passes close to empty, where reading tail
 * before head can say empty of a ring that never was; with a floor of
 * capacity - 1 it stays close to full, where a head read long before tail
 * puts the difference above the capacity, and any reordering of the two
 * reads gives a count off the two values the ring can hold. On aarch64 a
 * missing acquire lets the machine make that reordering; on x86_64 only
 * the compiler can. There each run makes millions of observations, and
 * when tried, the run by empty failed every time with is_empty reading
 * tail first, and both runs did with count reading tail first or with no
 * clamp.
 *
 * The two sides check what the header promises them: the producer's count
 * says how many of its pushes succeed, and its false is_full that the next
 * one does; the consumer's count says how many of its pops succeed, and its
 * is_empty is never true, as the floor is at least 1. Each run ends after
 * RB_OBS_PUSHES pushes or RB_OBS_MS milliseconds, whichever comes first.
 * The checks run in the test's thread, after the joins, from counts the
 * three threads keep.
 */
#define RB_OBS_CAPACITY 8
#define RB_OBS_PUSHES   2000000
#define RB_OBS_MS       3000

typedef struct {
    ld_ringbuf       ring;
    size_t           floor;
    _Atomic(bool)    stop;           /* the observer's deadline passed */
    _Atomic(bool)    producer_done;
    _Atomic(bool)    consumer_done;
    _Atomic(size_t)  push_broken;    /* pushes the producer was promised that failed */
    _Atomic(size_t)  pop_broken;     /* pops the consumer was promised that failed or came out of order */
    _Atomic(size_t)  empty_to_consumer;
    uint64_t         pushed;         /* each written by its thread before it ends */
    uint64_t         popped;
} rb_obs;

static int32_t rb_obs_producer(void *arg) {
    rb_obs *o = arg;
    uint64_t next = o->floor;   /* 0 .. floor - 1 went in before the threads started */
    for (uint64_t round = 0;
         next < RB_OBS_PUSHES && !atomic_load_explicit(&o->stop, memory_order_relaxed); round++) {
        size_t room;
        if (round & 1) {
            room = ld_ringbuf_is_full(&o->ring) ? 0 : 1;               /* false: the next push succeeds */
        } else {
            room = o->ring.capacity - ld_ringbuf_count(&o->ring);       /* that many pushes succeed */
        }
        for (; room > 0 && next < RB_OBS_PUSHES; room--) {
            if (lc_is_err(ld_ringbuf_push(&o->ring, &next))) {
                atomic_fetch_add(&o->push_broken, 1);
                break;
            }
            next++;
        }
    }
    o->pushed = next;
    atomic_store_explicit(&o->producer_done, true, memory_order_release);
    return 0;
}

static int32_t rb_obs_consumer(void *arg) {
    rb_obs *o = arg;
    uint64_t expected = 0;
    for (;;) {
        /* Done first: once it is seen, no push is still to come, and the
         * count read after it is the last. */
        bool done = atomic_load_explicit(&o->producer_done, memory_order_acquire);
        size_t n = ld_ringbuf_count(&o->ring);                          /* that many pops succeed */
        if (ld_ringbuf_is_empty(&o->ring)) atomic_fetch_add(&o->empty_to_consumer, 1);
        if (n <= o->floor) {
            if (done) break;
            continue;
        }
        for (size_t k = o->floor; k < n; k++) {
            uint64_t v;
            if (!ld_ringbuf_pop(&o->ring, &v)) {
                atomic_fetch_add(&o->pop_broken, 1);
                break;
            }
            if (v != expected) atomic_fetch_add(&o->pop_broken, 1);
            expected = v + 1;
        }
    }
    o->popped = expected;
    atomic_store_explicit(&o->consumer_done, true, memory_order_release);
    return 0;
}

static void rb_obs_run(size_t floor) {
    TEST_REQUIRE(floor >= 1 && floor < RB_OBS_CAPACITY);
    /* Static, so that a TEST_REQUIRE that returns while a thread runs
     * leaves that thread with memory that is still there. */
    static rb_obs o;
    o = (rb_obs){ .ring = ld_ringbuf_create(sizeof(uint64_t), RB_OBS_CAPACITY), .floor = floor };
    TEST_REQUIRE_NOT_NULL(o.ring.data);
    TEST_REQUIRE_EQ(o.ring.capacity, (size_t)RB_OBS_CAPACITY);
    for (uint64_t v = 0; v < floor; v++) TEST_REQUIRE_OK(ld_ringbuf_push(&o.ring, &v));

    lc_thread producer, consumer;
    TEST_REQUIRE_OK(lc_thread_create(&producer, rb_obs_producer, &o));
    TEST_REQUIRE_OK(lc_thread_create(&consumer, rb_obs_consumer, &o));

    int64_t deadline = lc_time_monotonic_ms() + RB_OBS_MS;
    uint64_t looks = 0, below_floor = 0, above_capacity = 0, empty = 0;
    do {
        for (int i = 0; i < 256; i++, looks++) {
            size_t n = ld_ringbuf_count(&o.ring);
            if (n < floor) below_floor++;
            if (n > RB_OBS_CAPACITY) above_capacity++;
            if (ld_ringbuf_is_empty(&o.ring)) empty++;
        }
        if (lc_time_monotonic_ms() >= deadline) atomic_store_explicit(&o.stop, true, memory_order_relaxed);
    } while (!atomic_load_explicit(&o.consumer_done, memory_order_acquire));

    lc_thread_join(&producer);
    lc_thread_join(&consumer);

    TEST_ASSERT_EQ(above_capacity, (uint64_t)0);
    TEST_ASSERT_EQ(below_floor, (uint64_t)0);
    TEST_ASSERT_EQ(empty, (uint64_t)0);
    TEST_ASSERT_EQ(atomic_load(&o.push_broken), (size_t)0);
    TEST_ASSERT_EQ(atomic_load(&o.pop_broken), (size_t)0);
    TEST_ASSERT_EQ(atomic_load(&o.empty_to_consumer), (size_t)0);
    TEST_ASSERT(o.pushed > floor);
    TEST_ASSERT_EQ(o.popped, o.pushed - floor);
    TEST_ASSERT_EQ(ld_ringbuf_count(&o.ring), floor);
    TEST_ASSERT(looks >= 256);
    ld_ringbuf_destroy(&o.ring);
}

static void test_ringbuf_observer_by_empty(void) {
    rb_obs_run(1);
}

static void test_ringbuf_observer_by_full(void) {
    rb_obs_run(RB_OBS_CAPACITY - 1);
}

/* ========================================================================
 * ld_list tests
 * ======================================================================== */

typedef struct {
    int value;
    ld_list_node node;
} test_item;

static void test_list_init(void) {
    ld_list list;
    ld_list_init(&list);
    TEST_ASSERT(ld_list_is_empty(&list));
    TEST_ASSERT_EQ(ld_list_count(&list), 0);
    TEST_ASSERT_NULL(ld_list_front(&list));
    TEST_ASSERT_NULL(ld_list_back(&list));
}

static void test_list_push_front(void) {
    ld_list list;
    ld_list_init(&list);

    test_item a = { .value = 10 };
    test_item b = { .value = 20 };

    ld_list_push_front(&list, &a.node);
    ld_list_push_front(&list, &b.node);

    TEST_ASSERT_EQ(ld_list_count(&list), 2);
    TEST_ASSERT(!ld_list_is_empty(&list));

    /* Front should be b (pushed last to front) */
    ld_list_node *front = ld_list_front(&list);
    test_item *front_item = ld_list_entry(front, test_item, node);
    TEST_ASSERT_EQ(front_item->value, 20);

    /* Back should be a */
    ld_list_node *back = ld_list_back(&list);
    test_item *back_item = ld_list_entry(back, test_item, node);
    TEST_ASSERT_EQ(back_item->value, 10);
}

static void test_list_push_back(void) {
    ld_list list;
    ld_list_init(&list);

    test_item a = { .value = 10 };
    test_item b = { .value = 20 };

    ld_list_push_back(&list, &a.node);
    ld_list_push_back(&list, &b.node);

    TEST_ASSERT_EQ(ld_list_count(&list), 2);

    /* Front should be a (pushed first) */
    ld_list_node *front = ld_list_front(&list);
    test_item *front_item = ld_list_entry(front, test_item, node);
    TEST_ASSERT_EQ(front_item->value, 10);

    /* Back should be b */
    ld_list_node *back = ld_list_back(&list);
    test_item *back_item = ld_list_entry(back, test_item, node);
    TEST_ASSERT_EQ(back_item->value, 20);
}

static void test_list_pop_front(void) {
    ld_list list;
    ld_list_init(&list);

    test_item a = { .value = 10 };
    test_item b = { .value = 20 };

    ld_list_push_back(&list, &a.node);
    ld_list_push_back(&list, &b.node);

    ld_list_node *popped = ld_list_pop_front(&list);
    test_item *item = ld_list_entry(popped, test_item, node);
    TEST_ASSERT_EQ(item->value, 10);
    TEST_ASSERT_EQ(ld_list_count(&list), 1);
}

static void test_list_pop_back(void) {
    ld_list list;
    ld_list_init(&list);

    test_item a = { .value = 10 };
    test_item b = { .value = 20 };

    ld_list_push_back(&list, &a.node);
    ld_list_push_back(&list, &b.node);

    ld_list_node *popped = ld_list_pop_back(&list);
    test_item *item = ld_list_entry(popped, test_item, node);
    TEST_ASSERT_EQ(item->value, 20);
    TEST_ASSERT_EQ(ld_list_count(&list), 1);
}

static void test_list_pop_empty(void) {
    ld_list list;
    ld_list_init(&list);
    TEST_ASSERT_NULL(ld_list_pop_front(&list));
    TEST_ASSERT_NULL(ld_list_pop_back(&list));
}

static void test_list_remove(void) {
    ld_list list;
    ld_list_init(&list);

    test_item a = { .value = 10 };
    test_item b = { .value = 20 };
    test_item c = { .value = 30 };

    ld_list_push_back(&list, &a.node);
    ld_list_push_back(&list, &b.node);
    ld_list_push_back(&list, &c.node);

    /* Remove middle element */
    ld_list_remove(&list, &b.node);
    TEST_ASSERT_EQ(ld_list_count(&list), 2);

    ld_list_node *front = ld_list_front(&list);
    test_item *front_item = ld_list_entry(front, test_item, node);
    TEST_ASSERT_EQ(front_item->value, 10);

    ld_list_node *back = ld_list_back(&list);
    test_item *back_item = ld_list_entry(back, test_item, node);
    TEST_ASSERT_EQ(back_item->value, 30);
}

static void test_list_for_each(void) {
    ld_list list;
    ld_list_init(&list);

    test_item items[5];
    for (int i = 0; i < 5; i++) {
        items[i].value = (i + 1) * 10;
        ld_list_push_back(&list, &items[i].node);
    }

    /* Sum values by iterating */
    int sum = 0;
    ld_list_node *n;
    ld_list_for_each(n, &list) {
        test_item *it = ld_list_entry(n, test_item, node);
        sum += it->value;
    }
    /* 10 + 20 + 30 + 40 + 50 = 150 */
    TEST_ASSERT_EQ(sum, 150);
}

static void test_list_is_empty(void) {
    ld_list list;
    ld_list_init(&list);
    TEST_ASSERT(ld_list_is_empty(&list));

    test_item a = { .value = 1 };
    ld_list_push_back(&list, &a.node);
    TEST_ASSERT(!ld_list_is_empty(&list));

    ld_list_pop_front(&list);
    TEST_ASSERT(ld_list_is_empty(&list));
}

static void test_list_count(void) {
    ld_list list;
    ld_list_init(&list);
    TEST_ASSERT_EQ(ld_list_count(&list), 0);

    test_item a = { .value = 1 };
    test_item b = { .value = 2 };
    test_item c = { .value = 3 };

    ld_list_push_back(&list, &a.node);
    TEST_ASSERT_EQ(ld_list_count(&list), 1);
    ld_list_push_back(&list, &b.node);
    TEST_ASSERT_EQ(ld_list_count(&list), 2);
    ld_list_push_back(&list, &c.node);
    TEST_ASSERT_EQ(ld_list_count(&list), 3);

    ld_list_pop_front(&list);
    TEST_ASSERT_EQ(ld_list_count(&list), 2);
}

static void test_list_front_back(void) {
    ld_list list;
    ld_list_init(&list);

    test_item a = { .value = 100 };
    ld_list_push_back(&list, &a.node);

    /* Single element: front and back should be the same */
    ld_list_node *f = ld_list_front(&list);
    ld_list_node *b = ld_list_back(&list);
    TEST_ASSERT_EQ(f, b);

    test_item *fi = ld_list_entry(f, test_item, node);
    TEST_ASSERT_EQ(fi->value, 100);
}

/* ===== main ===== */

/* ld_list_remove must be a no-op on a node that is not linked (already removed,
 * or never pushed) — otherwise a double remove corrupts the count and pointers. */
static void test_list_remove_idempotent(void) {
    ld_list list;
    ld_list_init(&list);
    ld_list_node a = {0}, b = {0}, unlinked = {0};

    ld_list_push_back(&list, &a);
    ld_list_push_back(&list, &b);
    TEST_ASSERT_EQ(ld_list_count(&list), (size_t)2);

    ld_list_remove(&list, &a);
    TEST_ASSERT_EQ(ld_list_count(&list), (size_t)1);
    ld_list_remove(&list, &a);                         /* double remove: no-op */
    TEST_ASSERT_EQ(ld_list_count(&list), (size_t)1);
    ld_list_remove(&list, &unlinked);                  /* never pushed: no-op */
    TEST_ASSERT_EQ(ld_list_count(&list), (size_t)1);

    ld_list_remove(&list, &b);
    TEST_ASSERT_EQ(ld_list_count(&list), (size_t)0);
}

int main(int argc, char **argv, char **envp) {
    (void)envp;
    test_init(argc, argv);

    /* Array tests */
    TEST_RUN(test_array_create);
    TEST_RUN(test_array_push_and_get);
    TEST_RUN(test_array_push_multiple);
    TEST_RUN(test_array_pop);
    TEST_RUN(test_array_pop_empty);
    TEST_RUN(test_array_clear);
    TEST_RUN(test_array_insert);
    TEST_RUN(test_array_remove);
    TEST_RUN(test_array_reserve);
    TEST_RUN(test_array_reserve_overflow);
    TEST_RUN(test_array_destroy);

    /* HashMap tests */
    TEST_RUN(test_hashmap_create);
    TEST_RUN(test_hashmap_set_and_get);
    TEST_RUN(test_hashmap_get_missing);
    TEST_RUN(test_hashmap_overwrite);
    TEST_RUN(test_hashmap_remove);
    TEST_RUN(test_hashmap_remove_missing);
    TEST_RUN(test_hashmap_contains);
    TEST_RUN(test_hashmap_count);
    TEST_RUN(test_hashmap_iterate);
    TEST_RUN(test_hashmap_many_keys);
    TEST_RUN(test_hashmap_destroy);
    TEST_RUN(test_hashmap_create_takes_its_key_at_its_first_set);
    TEST_RUN(test_hashmap_create_keyed_copies_the_callers_key);
    TEST_RUN(test_hashmap_callers_key_places_keys_alike_on_every_run);
    TEST_RUN(test_hashmap_two_maps_place_the_same_keys_differently);
    TEST_RUN(test_hashmap_destroy_wipes_the_key);
    TEST_RUN(test_wipe_zeroes_the_bytes_it_is_given);
    TEST_RUN(test_hashmap_set_without_getrandom);
    TEST_RUN(test_hashmap_growth_that_does_not_fit_fails);
    TEST_RUN(test_hashmap_keys_colliding_under_fnv1a_insert_as_fast_as_random_keys);
    TEST_RUN(test_hashmap_copy_by_iterating_costs_what_random_order_does);
    TEST_RUN(test_hashmap_copy_between_maps_of_one_key_piles_up);

    /* RingBuffer tests */
    TEST_RUN(test_ringbuf_create);
    TEST_RUN(test_ringbuf_push_pop);
    TEST_RUN(test_ringbuf_peek);
    TEST_RUN(test_ringbuf_peek_empty);
    TEST_RUN(test_ringbuf_pop_empty);
    TEST_RUN(test_ringbuf_full);
    TEST_RUN(test_ringbuf_wraparound);
    TEST_RUN(test_ringbuf_clear);
    TEST_RUN(test_ringbuf_destroy);
    TEST_RUN(test_ringbuf_fifo_order);
    TEST_RUN(test_ringbuf_spsc_concurrent);
    TEST_RUN(test_ringbuf_observer_by_empty);
    TEST_RUN(test_ringbuf_observer_by_full);

    /* List tests */
    TEST_RUN(test_list_init);
    TEST_RUN(test_list_push_front);
    TEST_RUN(test_list_push_back);
    TEST_RUN(test_list_pop_front);
    TEST_RUN(test_list_pop_back);
    TEST_RUN(test_list_pop_empty);
    TEST_RUN(test_list_remove);
    TEST_RUN(test_list_for_each);
    TEST_RUN(test_list_is_empty);
    TEST_RUN(test_list_count);
    TEST_RUN(test_list_front_back);
    TEST_RUN(test_list_remove_idempotent);

    return test_main();
}
