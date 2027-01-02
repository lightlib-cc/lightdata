/*
 * test_bytemap.c — tests for ld_bytemap, the byte-keyed map
 * (<lightdata/bytemap.h>), and for ld_hashmap as a layer over it.
 *
 * test_bytemap_pages runs them again with lc_allocator_heap wrapped to give
 * lightc's pages (tests/over_pages.c), so every map here made with a plain
 * make function, or with lc_allocator_heap(), is over pages there.
 * tests/test_check.c breaks each invariant ld_bytemap_check adds to the
 * hash map's; tests/test_allocator.c counts the allocations of a set after
 * a reserve, and has each allocation refused in turn; tests/test_pages_only.c
 * uses a map of borrowed keys over pages in a program with no heap.o; and
 * tests/test_probe_bound.c has a map that a reserve sized rekey.
 */

#include "test.h"
#include "regress/misuse.h"   /* misuse_expect_panic, for the misuse lightdata stops */
#include <lightc/format.h>
#include <lightc/string.h>
#include <lightdata/bytemap.h>
#include <lightdata/hashmap.h>

static const uint8_t test_key[16] = { 0x10, 0x32, 0x54, 0x76, 0x98, 0xba, 0xdc, 0xfe,
                                      0x01, 0x23, 0x45, 0x67, 0x89, 0xab, 0xcd, 0xef };

/* The slot of the map's table that holds the length bytes at key, or
 * SIZE_MAX. */
static size_t slot_of(const ld_bytemap *map, const void *key, size_t length) {
    for (size_t i = 0; i < map->capacity; i++) {
        const ld_bytemap_entry *e = &map->entries[i];
        if (e->key != NULL && e->length == length && lc_bytes_compare(e->key, key, length) == 0) return i;
    }
    return SIZE_MAX;
}

/* The key "<n>" in 8 bytes, little-endian, so keys with NUL bytes. */
static void number_key(uint8_t out[8], uint64_t n) {
    for (int i = 0; i < 8; i++) out[i] = (uint8_t)(n >> (8 * i));
}

/* ========================================================================
 * Keys
 * ======================================================================== */

static void test_bytemap_create(void) {
    ld_bytemap map = ld_bytemap_create(0);
    ld_bytemap_check(&map);
    TEST_ASSERT_EQ(ld_bytemap_count(&map), (size_t)0);
    TEST_ASSERT(!map.borrowed);
    TEST_ASSERT_EQ(map.max_count, LD_NO_LIMIT);
    TEST_ASSERT_EQ(map.max_bytes, LD_NO_LIMIT);
    void *value = (void *)1;
    TEST_ASSERT(!ld_bytemap_find(&map, "a", 1, &value));
    TEST_ASSERT_NULL(value);
    TEST_ASSERT(!ld_bytemap_contains(&map, "", 0));
    TEST_ASSERT(!ld_bytemap_remove(&map, "a", 1, &value));
    ld_bytemap_destroy(&map);
    ld_bytemap_check(&map);

    ld_bytemap borrowed = ld_bytemap_create(LD_KEYS_BORROWED);
    TEST_ASSERT(borrowed.borrowed);
    ld_bytemap_destroy(&borrowed);
    TEST_ASSERT(borrowed.borrowed);   /* destroy keeps the flag */
}

/* Keys that differ only by a NUL, by a trailing NUL, or by their length,
 * are each a key of their own; a key of 0 bytes is one too. */
static const struct {
    const char *bytes;
    size_t length;
} nul_keys[] = {
    { "", 0 },       { "\0", 1 },     { "\0\0", 2 },  { "a", 1 },     { "a\0", 2 },
    { "a\0\0", 3 },  { "\0a", 2 },    { "a\0b", 3 },  { "a\0c", 3 },  { "ab", 2 },
    { "ab\0", 3 },   { "b\0a", 3 },
};
#define NUL_KEYS (sizeof nul_keys / sizeof nul_keys[0])

static void test_bytemap_keys_with_nul_bytes_are_keys(void) {
    for (int kind = 0; kind < 2; kind++) {
        ld_bytemap map = kind == 0 ? ld_bytemap_create(0) : ld_bytemap_create(LD_KEYS_BORROWED);
        for (size_t i = 0; i < NUL_KEYS; i++)
            TEST_REQUIRE_OK(ld_bytemap_set(&map, nul_keys[i].bytes, nul_keys[i].length, (void *)(i + 1)));
        ld_bytemap_check(&map);
        TEST_ASSERT_EQ(ld_bytemap_count(&map), NUL_KEYS);
        for (size_t i = 0; i < NUL_KEYS; i++) {
            void *value = NULL;
            TEST_ASSERT(ld_bytemap_find(&map, nul_keys[i].bytes, nul_keys[i].length, &value));
            TEST_ASSERT_EQ((uintptr_t)value, (uintptr_t)(i + 1));
        }
        /* The same bytes at another address, NULs and all, find the key. */
        char other[4] = { 'a', 0, 'b', 0 };
        void *value = NULL;
        TEST_ASSERT(ld_bytemap_find(&map, other, 3, &value));
        TEST_ASSERT_EQ((uintptr_t)value, (uintptr_t)8);
        TEST_ASSERT(ld_bytemap_find(&map, other, 1, &value));
        TEST_ASSERT_EQ((uintptr_t)value, (uintptr_t)4);
        TEST_ASSERT(!ld_bytemap_contains(&map, "a\0b\0", 4));
        TEST_ASSERT(!ld_bytemap_contains(&map, "\0\0\0", 3));
        /* Removing one leaves the others. */
        TEST_ASSERT(ld_bytemap_remove(&map, "a\0", 2, &value));
        TEST_ASSERT_EQ((uintptr_t)value, (uintptr_t)5);
        TEST_ASSERT(ld_bytemap_contains(&map, "a", 1));
        TEST_ASSERT(ld_bytemap_contains(&map, "a\0\0", 3));
        TEST_ASSERT(!ld_bytemap_contains(&map, "a\0", 2));
        ld_bytemap_check(&map);
        ld_bytemap_destroy(&map);
    }
}

/* A copied key's copy is its bytes, then a NUL that is no part of it. */
static void test_bytemap_copies_each_key_with_a_nul_after(void) {
    ld_bytemap map = ld_bytemap_create_keyed(test_key, 0);
    char buf[6] = { 'k', 0, 'e', 'y', 'X', 'X' };
    TEST_REQUIRE_OK(ld_bytemap_set(&map, buf, 4, (void *)1));
    size_t slot = slot_of(&map, "k\0ey", 4);
    TEST_REQUIRE(slot != SIZE_MAX);
    TEST_ASSERT(map.entries[slot].key != buf);
    TEST_ASSERT_EQ(map.entries[slot].key[4], '\0');
    TEST_ASSERT_EQ(map.key_bytes, (size_t)5);
    buf[0] = 'z';   /* the caller's bytes change: the map's copy does not */
    TEST_ASSERT(ld_bytemap_contains(&map, "k\0ey", 4));
    TEST_ASSERT(!ld_bytemap_contains(&map, buf, 4));
    ld_bytemap_check(&map);
    ld_bytemap_destroy(&map);
}

/* Long keys, and keys that agree up to their last byte. */
static void test_bytemap_long_keys_equal_up_to_the_last_byte(void) {
    static uint8_t keys[40][4096];
    ld_bytemap map = ld_bytemap_create(0);
    for (size_t k = 0; k < 40; k++) {
        lc_bytes_fill(keys[k], 0x5a, sizeof keys[k]);
        keys[k][sizeof keys[k] - 1] = (uint8_t)k;
        TEST_REQUIRE_OK(ld_bytemap_set(&map, keys[k], sizeof keys[k], (void *)(k + 1)));
    }
    /* And the same bytes one shorter, a prefix of every one of them. */
    TEST_REQUIRE_OK(ld_bytemap_set(&map, keys[0], sizeof keys[0] - 1, (void *)100));
    TEST_ASSERT_EQ(ld_bytemap_count(&map), (size_t)41);
    for (size_t k = 0; k < 40; k++) {
        void *value;
        TEST_ASSERT(ld_bytemap_find(&map, keys[k], sizeof keys[k], &value));
        TEST_ASSERT_EQ((uintptr_t)value, (uintptr_t)(k + 1));
    }
    void *value;
    TEST_ASSERT(ld_bytemap_find(&map, keys[7], sizeof keys[7] - 1, &value));
    TEST_ASSERT_EQ((uintptr_t)value, (uintptr_t)100);
    TEST_ASSERT_EQ(map.key_bytes, 40 * (sizeof keys[0] + 1) + sizeof keys[0]);
    ld_bytemap_check(&map);
    ld_bytemap_destroy(&map);
}

/* A key longer than LD_BYTEMAP_KEY_MAX, or whose bytes would run past the
 * end of the address space, is refused with no byte read: the pointers
 * below lead to a byte or none, which a read of more would fault on. */
static void test_bytemap_key_too_long_is_inval_and_not_read(void) {
    ld_bytemap map = ld_bytemap_create(0);
    static const char one = 'x';
    TEST_ASSERT_EQ(ld_bytemap_set(&map, &one, LD_BYTEMAP_KEY_MAX + 1, NULL).error, (int32_t)LC_ERR_INVAL);
    TEST_ASSERT_EQ(ld_bytemap_set(&map, &one, SIZE_MAX, NULL).error, (int32_t)LC_ERR_INVAL);
    const void *high = (const void *)(UINTPTR_MAX - 3);
    TEST_ASSERT_EQ(ld_bytemap_set(&map, high, 8, NULL).error, (int32_t)LC_ERR_INVAL);
    bool added = true;
    lc_result_ptr r = ld_bytemap_insert(&map, &one, LD_BYTEMAP_KEY_MAX + 1, &added);
    TEST_ASSERT_EQ(r.error, (int32_t)LC_ERR_INVAL);
    TEST_ASSERT(!added);
    TEST_ASSERT_EQ(map.capacity, (size_t)0);    /* nothing allocated */
    TEST_REQUIRE_OK(ld_bytemap_set(&map, &one, 1, NULL));
    void *value = (void *)1;
    TEST_ASSERT(!ld_bytemap_find(&map, &one, LD_BYTEMAP_KEY_MAX + 1, &value));
    TEST_ASSERT_NULL(value);
    TEST_ASSERT(!ld_bytemap_contains(&map, high, 8));
    TEST_ASSERT(!ld_bytemap_remove(&map, &one, SIZE_MAX, NULL));
    TEST_ASSERT_EQ(ld_bytemap_count(&map), (size_t)1);
    ld_bytemap_check(&map);
    ld_bytemap_destroy(&map);
}

/* ========================================================================
 * Borrowed keys
 * ======================================================================== */

/* A key of length 0 is the empty key whatever its pointer, NULL included,
 * in a map of copied keys and in one of borrowed keys, which holds a
 * pointer of the library's for it, never NULL nor the caller's; a NULL key
 * of a length above 0 is refused, with nothing read. */
static void test_bytemap_null_key_of_length_0_is_the_empty_key(void) {
    static const char x[] = "x";
    int v1 = 1, v2 = 2, v3 = 3;
    for (int kind = 0; kind < 2; kind++) {
        ld_bytemap map = kind == 0 ? ld_bytemap_create(0) : ld_bytemap_create(LD_KEYS_BORROWED);
        void *value = NULL;
        bool added = false;

        TEST_REQUIRE_OK(ld_bytemap_set(&map, NULL, 0, &v1));
        ld_bytemap_check(&map);
        TEST_ASSERT_EQ(ld_bytemap_count(&map), (size_t)1);
        size_t slot = slot_of(&map, "", 0);
        TEST_ASSERT(slot != SIZE_MAX);
        TEST_ASSERT(map.entries[slot].key != NULL);
        TEST_ASSERT(map.entries[slot].key != x);
        TEST_ASSERT(ld_bytemap_find(&map, NULL, 0, &value));
        TEST_ASSERT(value == &v1);
        TEST_ASSERT(ld_bytemap_find(&map, x, 0, &value));
        TEST_ASSERT(value == &v1);
        TEST_ASSERT(ld_bytemap_contains(&map, NULL, 0));
        TEST_ASSERT(ld_bytemap_contains(&map, x, 0));

        /* Insert finds it, by either pointer. */
        lc_result_ptr place = ld_bytemap_insert(&map, NULL, 0, &added);
        TEST_REQUIRE_PTR_OK(place);
        TEST_ASSERT(!added);
        TEST_ASSERT(*(void **)place.value == &v1);
        place = ld_bytemap_insert(&map, x, 0, &added);
        TEST_REQUIRE_PTR_OK(place);
        TEST_ASSERT(!added);
        ld_bytemap_check(&map);

        /* ("x", 0) is the same key: a set replaces the value, and a map of
         * borrowed keys keeps the library's pointer, not x. */
        TEST_REQUIRE_OK(ld_bytemap_set(&map, x, 0, &v2));
        ld_bytemap_check(&map);
        TEST_ASSERT_EQ(ld_bytemap_count(&map), (size_t)1);
        TEST_ASSERT(map.entries[slot].key != NULL);
        TEST_ASSERT(map.entries[slot].key != x);
        TEST_ASSERT(ld_bytemap_find(&map, NULL, 0, &value));
        TEST_ASSERT(value == &v2);

        /* The cursor gives it, with length 0 and a pointer that is not NULL. */
        ld_bytemap_cursor cursor = {};
        const void *key = NULL;
        size_t length = 99;
        TEST_ASSERT(ld_bytemap_next(&map, &cursor, &key, &length, &value));
        TEST_ASSERT(key != NULL);
        TEST_ASSERT(key != x);
        TEST_ASSERT_EQ(length, (size_t)0);
        TEST_ASSERT(value == &v2);
        TEST_ASSERT(!ld_bytemap_next(&map, &cursor, &key, &length, &value));
        ld_bytemap_check(&map);

        TEST_ASSERT(ld_bytemap_remove(&map, NULL, 0, &value));
        TEST_ASSERT(value == &v2);
        TEST_ASSERT_EQ(ld_bytemap_count(&map), (size_t)0);
        TEST_ASSERT(!ld_bytemap_contains(&map, x, 0));
        ld_bytemap_check(&map);

        /* Insert adds it. */
        place = ld_bytemap_insert(&map, NULL, 0, &added);
        TEST_REQUIRE_PTR_OK(place);
        TEST_ASSERT(added);
        TEST_ASSERT_NULL(*(void **)place.value);
        *(void **)place.value = &v3;
        ld_bytemap_check(&map);
        TEST_ASSERT(ld_bytemap_find(&map, x, 0, &value));
        TEST_ASSERT(value == &v3);

        /* A NULL key of a length above 0, with the map empty of it and not
         * empty: refused, reading nothing, the map as it was. */
        TEST_REQUIRE_OK(ld_bytemap_set(&map, "abc", 3, &v1));
        size_t capacity = map.capacity;
        TEST_ASSERT_EQ(ld_bytemap_set(&map, NULL, 3, &v2).error, (int32_t)LC_ERR_INVAL);
        added = true;
        place = ld_bytemap_insert(&map, NULL, 3, &added);
        TEST_ASSERT_EQ(place.error, (int32_t)LC_ERR_INVAL);
        TEST_ASSERT(!added);
        value = &v1;
        TEST_ASSERT(!ld_bytemap_find(&map, NULL, 3, &value));
        TEST_ASSERT_NULL(value);
        TEST_ASSERT(!ld_bytemap_contains(&map, NULL, 3));
        value = &v1;
        TEST_ASSERT(!ld_bytemap_remove(&map, NULL, 3, &value));
        TEST_ASSERT_NULL(value);
        TEST_ASSERT(!ld_bytemap_remove(&map, NULL, 1, NULL));
        TEST_ASSERT_EQ(ld_bytemap_count(&map), (size_t)2);
        TEST_ASSERT_EQ(map.capacity, capacity);
        ld_bytemap_check(&map);

        ld_bytemap_clear(&map, NULL);
        TEST_ASSERT_EQ(ld_bytemap_count(&map), (size_t)0);
        ld_bytemap_check(&map);
        ld_bytemap_destroy(&map);

        /* Refused on a map with no table too, which then allocates none. */
        ld_bytemap fresh = kind == 0 ? ld_bytemap_create(0) : ld_bytemap_create(LD_KEYS_BORROWED);
        TEST_ASSERT_EQ(ld_bytemap_set(&fresh, NULL, 1, NULL).error, (int32_t)LC_ERR_INVAL);
        TEST_ASSERT_EQ(fresh.capacity, (size_t)0);
        ld_bytemap_destroy(&fresh);
    }
}

static void test_bytemap_borrowed_keeps_the_callers_pointer(void) {
    ld_bytemap map = ld_bytemap_create_keyed(test_key, LD_KEYS_BORROWED);
    static const char text[] = "alpha beta gamma";   /* names in a source text */
    TEST_REQUIRE_OK(ld_bytemap_set(&map, text, 5, (void *)1));
    TEST_REQUIRE_OK(ld_bytemap_set(&map, text + 6, 4, (void *)2));
    TEST_REQUIRE_OK(ld_bytemap_set(&map, text + 11, 5, (void *)3));
    TEST_ASSERT_EQ(map.key_bytes, (size_t)0);
    size_t slot = slot_of(&map, "beta", 4);
    TEST_REQUIRE(slot != SIZE_MAX);
    TEST_ASSERT(map.entries[slot].key == text + 6);   /* the caller's pointer */
    void *value;
    TEST_ASSERT(ld_bytemap_find(&map, "gamma", 5, &value));
    TEST_ASSERT_EQ((uintptr_t)value, (uintptr_t)3);

    /* The cursor gives back the pointer the map holds. */
    ld_bytemap_cursor cursor = {};
    const void *key;
    size_t length, seen = 0;
    while (ld_bytemap_next(&map, &cursor, &key, &length, &value)) {
        TEST_ASSERT((const char *)key >= text && (const char *)key + length <= text + sizeof text);
        seen++;
    }
    TEST_ASSERT_EQ(seen, (size_t)3);
    ld_bytemap_check(&map);
    ld_bytemap_destroy(&map);
}

/* The same bytes at two addresses: set takes the pointer given with the
 * newest value; insert keeps the one the map holds. */
static void test_bytemap_borrowed_same_bytes_at_two_addresses(void) {
    ld_bytemap map = ld_bytemap_create(LD_KEYS_BORROWED);
    char first[3] = { 'i', 0, 'd' }, second[3] = { 'i', 0, 'd' };
    TEST_REQUIRE_OK(ld_bytemap_set(&map, first, 3, (void *)1));
    size_t slot = slot_of(&map, first, 3);
    TEST_ASSERT(map.entries[slot].key == first);
    bool added = true;
    lc_result_ptr r = ld_bytemap_insert(&map, second, 3, &added);
    TEST_REQUIRE_PTR_OK(r);
    TEST_ASSERT(!added);
    TEST_ASSERT(map.entries[slot].key == first);       /* insert keeps it */
    TEST_ASSERT_EQ((uintptr_t)*(void **)r.value, (uintptr_t)1);
    TEST_REQUIRE_OK(ld_bytemap_set(&map, second, 3, (void *)2));
    TEST_ASSERT(map.entries[slot].key == second);      /* set takes the new one */
    TEST_ASSERT_EQ(ld_bytemap_count(&map), (size_t)1);
    first[0] = 'X';   /* the caller lets the first bytes go */
    void *value;
    TEST_ASSERT(ld_bytemap_find(&map, "i\0d", 3, &value));
    TEST_ASSERT_EQ((uintptr_t)value, (uintptr_t)2);
    ld_bytemap_check(&map);
    TEST_ASSERT(ld_bytemap_remove(&map, "i\0d", 3, &value));
    TEST_ASSERT_EQ((uintptr_t)value, (uintptr_t)2);
    TEST_ASSERT_EQ(second[0], 'i');   /* never written */
    ld_bytemap_destroy(&map);
}

/* ========================================================================
 * Insert if absent
 * ======================================================================== */

static void test_bytemap_insert_finds_or_adds(void) {
    ld_bytemap map = ld_bytemap_create_keyed(test_key, 0);
    uint8_t key[8];
    for (uint64_t n = 0; n < 300; n++) {
        number_key(key, n);
        bool added = false;
        lc_result_ptr r = ld_bytemap_insert(&map, key, sizeof key, &added);
        TEST_REQUIRE_PTR_OK(r);
        TEST_ASSERT(added);
        void **value = r.value;
        TEST_ASSERT_NULL(*value);                   /* a new key's value is NULL */
        TEST_ASSERT(value == &map.entries[slot_of(&map, key, sizeof key)].value);
        *value = (void *)(uintptr_t)(n + 1);
    }
    TEST_ASSERT_EQ(ld_bytemap_count(&map), (size_t)300);
    for (uint64_t n = 0; n < 300; n++) {
        number_key(key, n);
        bool added = true;
        uint64_t generation = map.generation;
        lc_result_ptr r = ld_bytemap_insert(&map, key, sizeof key, &added);
        TEST_REQUIRE_PTR_OK(r);
        TEST_ASSERT(!added);
        TEST_ASSERT_EQ((uintptr_t)*(void **)r.value, (uintptr_t)(n + 1));
        TEST_ASSERT_EQ(map.generation, generation);  /* found: no change */
    }
    ld_bytemap_check(&map);
    ld_bytemap_destroy(&map);
}

/* ========================================================================
 * Reserve
 * ======================================================================== */

/* After reserve(n), n new keys grow nothing: the table stays, at the
 * smallest power of two whose 3/4 holds them. */
static void test_bytemap_reserve_then_no_growth(void) {
    static const size_t asks[] = { 1, 12, 13, 100, 768, 769, 5000 };
    for (size_t a = 0; a < sizeof asks / sizeof asks[0]; a++) {
        for (int kind = 0; kind < 2; kind++) {
            size_t n = asks[a];
            static uint8_t keys[5000][8];
            ld_bytemap map = ld_bytemap_create(kind == 0 ? 0 : LD_KEYS_BORROWED);
            TEST_REQUIRE_OK(ld_bytemap_reserve(&map, n));
            size_t want = 16;
            while (want - want / 4 < n) want *= 2;
            TEST_ASSERT_EQ(map.capacity, want);
            ld_bytemap_check(&map);
            const ld_bytemap_entry *table = map.entries;
            for (size_t i = 0; i < n; i++) {
                number_key(keys[i], i * 2654435761u);
                TEST_REQUIRE_OK(ld_bytemap_set(&map, keys[i], 8, NULL));
                TEST_ASSERT(map.entries == table);
            }
            TEST_ASSERT_EQ(map.capacity, want);
            /* Removals give room back: n more sets after n removals. */
            for (size_t i = 0; i < n; i++) TEST_ASSERT(ld_bytemap_remove(&map, keys[i], 8, NULL));
            for (size_t i = 0; i < n; i++) TEST_REQUIRE_OK(ld_bytemap_set(&map, keys[i], 8, NULL));
            TEST_ASSERT(map.entries == table);
            ld_bytemap_check(&map);
            ld_bytemap_destroy(&map);
        }
    }
}

static void test_bytemap_reserve_edges(void) {
    ld_bytemap map = ld_bytemap_create_keyed(test_key, 0);
    TEST_REQUIRE_OK(ld_bytemap_reserve(&map, 0));          /* nothing */
    TEST_ASSERT_EQ(map.capacity, (size_t)0);
    TEST_ASSERT_EQ(ld_bytemap_reserve(&map, SIZE_MAX).error, (int32_t)LC_ERR_NOMEM);
    TEST_ASSERT_EQ(ld_bytemap_reserve(&map, SIZE_MAX / 64).error, (int32_t)LC_ERR_NOMEM);
    TEST_ASSERT_EQ(map.capacity, (size_t)0);
    uint8_t key[8];
    for (uint64_t n = 0; n < 40; n++) {
        number_key(key, n);
        TEST_REQUIRE_OK(ld_bytemap_set(&map, key, sizeof key, NULL));
    }
    TEST_ASSERT_EQ(map.capacity, (size_t)64);
    uint64_t generation = map.generation;
    TEST_REQUIRE_OK(ld_bytemap_reserve(&map, 8));          /* 48 fit in 64 already */
    TEST_ASSERT_EQ(map.capacity, (size_t)64);
    TEST_ASSERT_EQ(map.generation, generation);
    TEST_REQUIRE_OK(ld_bytemap_reserve(&map, 9));          /* 49 do not */
    TEST_ASSERT_EQ(map.capacity, (size_t)128);
    TEST_ASSERT(map.generation != generation);
    for (uint64_t n = 0; n < 40; n++) {
        number_key(key, n);
        TEST_ASSERT(ld_bytemap_contains(&map, key, sizeof key));
    }
    ld_bytemap_check(&map);
    /* A shrink gives back what a reserve took and nothing holds. */
    TEST_REQUIRE_OK(ld_bytemap_shrink(&map));
    TEST_ASSERT_EQ(map.capacity, (size_t)64);
    ld_bytemap_destroy(&map);

    /* The limits: count + n against max_count, the table against max_bytes. */
    ld_bytemap limited = ld_bytemap_create_with(lc_allocator_heap(),
                                                (ld_limits){ .max_count = 100, .max_bytes = 64 * 32 }, 0);
    TEST_ASSERT_EQ(ld_bytemap_reserve(&limited, 101).error, (int32_t)LC_ERR_NOSPC);
    TEST_ASSERT_EQ(ld_bytemap_reserve(&limited, 49).error, (int32_t)LC_ERR_NOSPC);   /* 128 slots */
    TEST_ASSERT_EQ(limited.capacity, (size_t)0);
    TEST_REQUIRE_OK(ld_bytemap_reserve(&limited, 48));                              /* 64 slots */
    TEST_ASSERT_EQ(limited.capacity, (size_t)64);
    /* The table fills max_bytes: no key's copy fits beside it. */
    TEST_ASSERT_EQ(ld_bytemap_set(&limited, "a", 1, NULL).error, (int32_t)LC_ERR_NOSPC);
    ld_bytemap_destroy(&limited);
    ld_bytemap zero = ld_bytemap_create_with(lc_allocator_heap(), (ld_limits){ .max_count = 0, .max_bytes = 0 },
                                             LD_KEYS_BORROWED);
    TEST_ASSERT_EQ(ld_bytemap_reserve(&zero, 1).error, (int32_t)LC_ERR_INVAL);
    TEST_REQUIRE_OK(ld_bytemap_reserve(&zero, 0));
    ld_bytemap_destroy(&zero);
}

/* ========================================================================
 * Passes, cursors, bulk removals
 * ======================================================================== */

typedef struct {
    ld_bytemap *map;
    size_t given, bytes;
} pass_state;

static bool count_and_insert(const void *key, size_t length, void *value, void *user_data) {
    pass_state *p = user_data;
    (void)value;
    p->given++;
    p->bytes += length;
    bool added = true;
    lc_result_ptr r = ld_bytemap_insert(p->map, key, length, &added);   /* finds it: allowed */
    TEST_ASSERT(lc_ptr_is_ok(r) && !added);
    TEST_ASSERT_OK(ld_bytemap_set(p->map, key, length, (void *)7));   /* a new value: allowed */
    return true;
}

static bool odd_length(const void *key, size_t length, void *value, void *context) {
    (void)key, (void)value;
    *(size_t *)context += 1;
    return length % 2 == 1;
}

static size_t values_freed;
static void free_value(void *value) {
    (void)value;
    values_freed++;
}

static void test_bytemap_passes_give_keys_and_lengths(void) {
    ld_bytemap map = ld_bytemap_create(0);
    for (size_t i = 0; i < NUL_KEYS; i++)
        TEST_REQUIRE_OK(ld_bytemap_set(&map, nul_keys[i].bytes, nul_keys[i].length, NULL));
    size_t total = 0;
    for (size_t i = 0; i < NUL_KEYS; i++) total += nul_keys[i].length;

    pass_state p = { .map = &map };
    ld_bytemap_iterate(&map, count_and_insert, &p);
    TEST_ASSERT_EQ(p.given, NUL_KEYS);
    TEST_ASSERT_EQ(p.bytes, total);
    void *value;
    TEST_ASSERT(ld_bytemap_find(&map, "a\0b", 3, &value));
    TEST_ASSERT_EQ((uintptr_t)value, (uintptr_t)7);

    /* A cursor that removes each key it is given. */
    ld_bytemap_cursor cursor = {};
    const void *key;
    size_t length, given = 0;
    while (ld_bytemap_next(&map, &cursor, &key, &length, NULL)) {
        uint8_t copy[8];
        lc_bytes_copy(copy, key, length);
        if (given % 3 == 0) TEST_ASSERT(ld_bytemap_remove(&map, copy, length, NULL));
        given++;
    }
    TEST_ASSERT_EQ(given, NUL_KEYS);
    TEST_ASSERT_NULL(key);
    TEST_ASSERT_EQ(length, (size_t)0);
    TEST_ASSERT_EQ(ld_bytemap_count(&map), NUL_KEYS - (NUL_KEYS + 2) / 3);
    ld_bytemap_check(&map);

    size_t asked = 0, count = ld_bytemap_count(&map), odd = 0;
    ld_bytemap_cursor all = {};
    while (ld_bytemap_next(&map, &all, &key, &length, NULL)) odd += length % 2;
    TEST_ASSERT_EQ(ld_bytemap_remove_if(&map, odd_length, &asked), odd);
    TEST_ASSERT_EQ(asked, count);
    TEST_ASSERT_EQ(ld_bytemap_count(&map), count - odd);

    values_freed = 0;
    count = ld_bytemap_count(&map);
    const ld_bytemap_entry *table = map.entries;
    ld_bytemap_clear(&map, free_value);
    TEST_ASSERT_EQ(values_freed, count);
    TEST_ASSERT_EQ(ld_bytemap_count(&map), (size_t)0);
    TEST_ASSERT(map.entries == table);
    TEST_ASSERT_EQ(map.key_bytes, (size_t)0);
    ld_bytemap_check(&map);
    ld_bytemap_destroy(&map);
}

/* ========================================================================
 * One table: ld_hashmap is this map
 * ======================================================================== */

/* A C string set through ld_hashmap is the byte map's key of its bytes,
 * placed where ld_bytemap_set places them, under the same key; and a key
 * with its NUL counted is another key. */
static void test_hashmap_is_the_bytemap(void) {
    _Static_assert(sizeof(ld_hashmap) == sizeof(ld_bytemap), "one type");
    _Static_assert(sizeof(ld_hashmap) == 120, "the layout of 0.1.0");
    _Static_assert(sizeof(ld_hashmap_entry) == 32, "the entry of 0.1.0");
    _Static_assert(sizeof(ld_hashmap_cursor) == 40, "the cursor of 0.1.0");
    ld_hashmap strings = ld_hashmap_create_keyed(test_key);
    ld_bytemap bytes = ld_bytemap_create_keyed(test_key, 0);
    char name[16];
    for (uintptr_t n = 0; n < 200; n++) {
        lc_format fmt = lc_format_start(name, sizeof name);
        lc_format_add_text(&fmt, "key");
        lc_format_add_unsigned(&fmt, n);
        lc_format_finish(&fmt);
        TEST_REQUIRE_OK(ld_hashmap_set(&strings, name, (void *)n));
        TEST_REQUIRE_OK(ld_bytemap_set(&bytes, name, lc_string_length(name), (void *)n));
    }
    TEST_ASSERT_EQ(strings.capacity, bytes.capacity);
    for (size_t i = 0; i < strings.capacity; i++) {
        TEST_ASSERT_EQ(strings.entries[i].hash, bytes.entries[i].hash);
        TEST_ASSERT_EQ(strings.entries[i].length, bytes.entries[i].length);
    }
    TEST_ASSERT_EQ(strings.key_bytes, bytes.key_bytes);
    void *value;
    TEST_ASSERT(ld_bytemap_find(&strings, "key17", 5, &value));
    TEST_ASSERT_EQ((uintptr_t)value, (uintptr_t)17);
    TEST_ASSERT(!ld_bytemap_contains(&strings, "key17", 6));   /* its NUL is no part of it */
    TEST_ASSERT(ld_hashmap_find(&bytes, "key17", &value));
    TEST_ASSERT_EQ((uintptr_t)value, (uintptr_t)17);
    ld_hashmap_check(&bytes);
    ld_bytemap_check(&strings);
    ld_hashmap_destroy(&strings);
    ld_bytemap_destroy(&bytes);

    /* A map of borrowed keys of ld_bytemap_create, through ld_hashmap's
     * functions: C strings borrowed. */
    static const char *names[] = { "one", "two", "three" };
    ld_hashmap borrowed = ld_bytemap_create(LD_KEYS_BORROWED);
    for (size_t i = 0; i < 3; i++) TEST_REQUIRE_OK(ld_hashmap_set(&borrowed, names[i], (void *)(i + 1)));
    TEST_ASSERT_EQ(borrowed.key_bytes, (size_t)0);
    TEST_ASSERT(borrowed.entries[slot_of(&borrowed, "two", 3)].key == names[1]);
    ld_hashmap_check(&borrowed);
    ld_hashmap_destroy(&borrowed);
}

/* ========================================================================
 * Limits, shrink, destroy
 * ======================================================================== */

static void test_bytemap_limits_count_copies_not_borrowed_bytes(void) {
    ld_limits limits = { .max_count = 1000, .max_bytes = 16 * 32 + 10 };
    ld_bytemap copied = ld_bytemap_create_with(lc_allocator_heap(), limits, 0);
    TEST_REQUIRE_OK(ld_bytemap_set(&copied, "abcd", 4, NULL));      /* 5 bytes */
    TEST_REQUIRE_OK(ld_bytemap_set(&copied, "\0\0\0\0", 4, NULL));  /* 10 */
    TEST_ASSERT_EQ(ld_bytemap_set(&copied, "", 0, NULL).error, (int32_t)LC_ERR_NOSPC);  /* 11 */
    TEST_ASSERT_EQ(copied.key_bytes, (size_t)10);
    ld_bytemap_check(&copied);
    ld_bytemap_destroy(&copied);

    ld_bytemap borrowed = ld_bytemap_create_with(lc_allocator_heap(), limits, LD_KEYS_BORROWED);
    static uint8_t keys[12][100];
    for (size_t i = 0; i < 12; i++) {
        lc_bytes_fill(keys[i], (uint8_t)i, sizeof keys[i]);
        TEST_REQUIRE_OK(ld_bytemap_set(&borrowed, keys[i], sizeof keys[i], NULL));  /* no bytes counted */
    }
    /* The 13th would grow the table to 32 slots, past max_bytes. */
    TEST_ASSERT_EQ(ld_bytemap_set(&borrowed, "x", 1, NULL).error, (int32_t)LC_ERR_NOSPC);
    TEST_ASSERT_EQ(borrowed.key_bytes, (size_t)0);
    ld_bytemap_check(&borrowed);
    ld_bytemap_destroy(&borrowed);
}

static void test_bytemap_destroy_keeps_allocator_limits_and_flag(void) {
    ld_limits limits = { .max_count = 7, .max_bytes = 4096 };
    ld_bytemap map = ld_bytemap_create_keyed_with(test_key, lc_allocator_pages(), limits, LD_KEYS_BORROWED);
    TEST_REQUIRE_OK(ld_bytemap_set(&map, "k", 1, NULL));
    ld_bytemap_destroy(&map);
    TEST_ASSERT_EQ(map.allocator.kind, (uint32_t)LC_ALLOCATOR_PAGES);
    TEST_ASSERT_EQ(map.max_count, (size_t)7);
    TEST_ASSERT(map.borrowed);
    TEST_ASSERT(!map.keyed && !map.callers_key);
    ld_bytemap_check(&map);
    TEST_REQUIRE_OK(ld_bytemap_set(&map, "k", 1, NULL));
    TEST_ASSERT_EQ(map.key_bytes, (size_t)0);
    ld_bytemap_destroy(&map);
}

/* ========================================================================
 * Misuse
 * ======================================================================== */

static ld_bytemap misuse_map;

static int32_t create_with_unknown_flags(void) {
    misuse_map = ld_bytemap_create_with(lc_allocator_heap(), LD_LIMITS_NONE, 2);
    return MISUSE_WENT_ON;
}
static int32_t create_with_unknown_high_flag(void) {
    misuse_map = ld_bytemap_create(LD_KEYS_BORROWED | 0x80000000u);
    return MISUSE_WENT_ON;
}
static int32_t create_keyed_with_unknown_flags(void) {
    misuse_map = ld_bytemap_create_keyed(test_key, 4);
    return MISUSE_WENT_ON;
}
static int32_t create_keyed_with_with_unknown_flags(void) {
    misuse_map = ld_bytemap_create_keyed_with(test_key, lc_allocator_heap(), LD_LIMITS_NONE, 8);
    return MISUSE_WENT_ON;
}

static bool insert_new_inside(const void *key, size_t length, void *value, void *user_data) {
    (void)key, (void)length, (void)value, (void)user_data;
    bool added;
    (void)ld_bytemap_insert(&misuse_map, "new", 3, &added);
    return false;
}
static int32_t insert_of_a_new_key_in_a_pass(void) {
    misuse_map = ld_bytemap_create(0);
    if (lc_is_err(ld_bytemap_set(&misuse_map, "a", 1, NULL))) return MISUSE_STEP_SETUP;
    ld_bytemap_iterate(&misuse_map, insert_new_inside, NULL);
    return MISUSE_WENT_ON;
}

static void insert_held_in_clear(void *value) {
    (void)value;
    bool added;
    (void)ld_bytemap_insert(&misuse_map, "a", 1, &added);
}
static int32_t insert_of_a_held_key_in_clear(void) {
    misuse_map = ld_bytemap_create(0);
    if (lc_is_err(ld_bytemap_set(&misuse_map, "a", 1, NULL))) return MISUSE_STEP_SETUP;
    ld_bytemap_clear(&misuse_map, insert_held_in_clear);
    return MISUSE_WENT_ON;
}

static bool reserve_inside(const void *key, size_t length, void *value, void *user_data) {
    (void)key, (void)length, (void)value, (void)user_data;
    (void)ld_bytemap_reserve(&misuse_map, 1000);
    return false;
}
static int32_t reserve_in_a_pass(void) {
    misuse_map = ld_bytemap_create(0);
    if (lc_is_err(ld_bytemap_set(&misuse_map, "a", 1, NULL))) return MISUSE_STEP_SETUP;
    ld_bytemap_iterate(&misuse_map, reserve_inside, NULL);
    return MISUSE_WENT_ON;
}

static bool set_new_inside(const void *key, size_t length, void *value, void *user_data) {
    (void)key, (void)length, (void)value, (void)user_data;
    (void)ld_bytemap_set(&misuse_map, "new", 3, NULL);
    return false;
}
static int32_t set_of_a_new_key_in_a_pass(void) {
    misuse_map = ld_bytemap_create(0);
    if (lc_is_err(ld_bytemap_set(&misuse_map, "a", 1, NULL))) return MISUSE_STEP_SETUP;
    ld_bytemap_iterate(&misuse_map, set_new_inside, NULL);
    return MISUSE_WENT_ON;
}

static int32_t remove_of_another_key_by_a_cursor(void) {
    misuse_map = ld_bytemap_create(0);
    if (lc_is_err(ld_bytemap_set(&misuse_map, "a", 1, NULL)) || lc_is_err(ld_bytemap_set(&misuse_map, "b", 1, NULL)))
        return MISUSE_STEP_SETUP;
    ld_bytemap_cursor cursor = {};
    const void *key;
    size_t length;
    if (!ld_bytemap_next(&misuse_map, &cursor, &key, &length, NULL)) return MISUSE_STEP_SETUP;
    (void)ld_bytemap_remove(&misuse_map, *(const char *)key == 'a' ? "b" : "a", 1, NULL);
    return MISUSE_WENT_ON;
}

static void test_bytemap_misuse_traps_naming_the_call(void) {
    misuse_expect_panic(create_with_unknown_flags, "ld_bytemap_create_with");
    misuse_expect_panic(create_with_unknown_high_flag, "ld_bytemap_create");
    misuse_expect_panic(create_keyed_with_unknown_flags, "ld_bytemap_create_keyed");
    misuse_expect_panic(create_keyed_with_with_unknown_flags, "ld_bytemap_create_keyed_with");
    misuse_expect_panic(insert_of_a_new_key_in_a_pass, "ld_bytemap_insert");
    misuse_expect_panic(insert_of_a_held_key_in_clear, "ld_bytemap_insert");
    misuse_expect_panic(reserve_in_a_pass, "ld_bytemap_reserve");
    misuse_expect_panic(set_of_a_new_key_in_a_pass, "ld_bytemap_set");
    misuse_expect_panic(remove_of_another_key_by_a_cursor, "ld_bytemap_remove");
}

int main(int argc, char **argv, char **envp) {
    (void)envp;
    test_init(argc, argv);

    TEST_RUN(test_bytemap_create);
    TEST_RUN(test_bytemap_keys_with_nul_bytes_are_keys);
    TEST_RUN(test_bytemap_copies_each_key_with_a_nul_after);
    TEST_RUN(test_bytemap_long_keys_equal_up_to_the_last_byte);
    TEST_RUN(test_bytemap_key_too_long_is_inval_and_not_read);
    TEST_RUN(test_bytemap_null_key_of_length_0_is_the_empty_key);
    TEST_RUN(test_bytemap_borrowed_keeps_the_callers_pointer);
    TEST_RUN(test_bytemap_borrowed_same_bytes_at_two_addresses);
    TEST_RUN(test_bytemap_insert_finds_or_adds);
    TEST_RUN(test_bytemap_reserve_then_no_growth);
    TEST_RUN(test_bytemap_reserve_edges);
    TEST_RUN(test_bytemap_passes_give_keys_and_lengths);
    TEST_RUN(test_hashmap_is_the_bytemap);
    TEST_RUN(test_bytemap_limits_count_copies_not_borrowed_bytes);
    TEST_RUN(test_bytemap_destroy_keeps_allocator_limits_and_flag);
    TEST_RUN(test_bytemap_misuse_traps_naming_the_call);

    return test_main();
}
