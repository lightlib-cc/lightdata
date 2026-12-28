/*
 * DS-hashmap-null-ambiguous — a program must be able to tell a key the
 * map holds with a NULL value from a key the map does not hold, both when
 * it looks the key up and when it removes it.
 *
 * A value may be NULL, and the map's lookup, get, and ld_hashmap_remove
 * gave NULL for a key the map did not hold too: a lookup could not say
 * which of the two it found, nor a removal whether it removed anything,
 * without a second lookup by ld_hashmap_contains. ld_hashmap_find(map,
 * key, &value) now says whether the map holds key, and gives its value
 * apart from that. ld_hashmap_remove(map, key, &value) says whether it
 * removed key, and gives the value it held the same way; value may be
 * NULL, when the caller wants none. get, whose NULL answered both, was
 * dropped before the first release for that reason, so that no lookup of
 * the map gives a value without saying whether the map holds the key: a
 * program reads a value with ld_hashmap_find, and asks whether the map
 * holds a key with ld_hashmap_contains, which this program checks agrees
 * with find.
 *
 * The program builds against a tree with no ld_hashmap_find, and with the
 * remove that returned the value. It declares find weak, so that the link
 * leaves its address 0 where no library defines it, and calls remove
 * through a pointer of the type that returns a bool, which _Generic makes
 * NULL where remove has another type. There each test fails by its first
 * assertion.
 */

#include "test.h"
#include <lightdata/hashmap.h>

typedef bool find_fn(const ld_hashmap *map, const char *key, void **value);
typedef bool remove_fn(ld_hashmap *map, const char *key, void **value);

[[gnu::weak]] bool ld_hashmap_find(const ld_hashmap *map, const char *key, void **value);

static find_fn *find_that_tells(void) {
    return &ld_hashmap_find;
}

static remove_fn *remove_that_tells(void) {
    return _Generic(&ld_hashmap_remove,
                    remove_fn *: &ld_hashmap_remove,
                    default: (remove_fn *)0);
}

static const uint8_t map_key[16] = { 0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15 };

/* A map of "null", held with a NULL value, and "one", with the value 1. */
static bool make_map(ld_hashmap *map) {
    *map = ld_hashmap_create_keyed(map_key);
    return !lc_is_err(ld_hashmap_set(map, "null", NULL)) &&
           !lc_is_err(ld_hashmap_set(map, "one", (void *)1)) &&
           ld_hashmap_count(map) == 2;
}

/* find says true, with NULL, for "null", and false, with NULL, for a key
 * the map does not hold, in a map with a table and in one with none; and
 * contains says what find says of each. */
static void test_find_tells_a_null_value_from_a_missing_key(void) {
    find_fn *find = find_that_tells();
    TEST_REQUIRE(find != NULL);
    ld_hashmap map;
    TEST_REQUIRE(make_map(&map));

    void *value = (void *)7;
    TEST_ASSERT(find(&map, "null", &value));
    TEST_ASSERT_NULL(value);
    TEST_ASSERT(ld_hashmap_contains(&map, "null"));
    TEST_ASSERT(find(&map, "one", &value));
    TEST_ASSERT_EQ((uintptr_t)value, (uintptr_t)1);
    TEST_ASSERT(ld_hashmap_contains(&map, "one"));
    value = (void *)7;
    TEST_ASSERT(!find(&map, "missing", &value));
    TEST_ASSERT_NULL(value);
    TEST_ASSERT(!ld_hashmap_contains(&map, "missing"));
    ld_hashmap_destroy(&map);

    value = (void *)7;
    TEST_ASSERT(!find(&map, "null", &value));
    TEST_ASSERT_NULL(value);
    TEST_ASSERT(!ld_hashmap_contains(&map, "null"));
}

/* remove says true, with NULL, when it removes "null", and false, with
 * NULL, when the map does not hold the key, the second time among them;
 * and it takes NULL for the value, when the caller wants none. */
static void test_remove_tells_a_null_value_from_a_missing_key(void) {
    remove_fn *remove = remove_that_tells();
    TEST_REQUIRE(remove != NULL);
    ld_hashmap map;
    TEST_REQUIRE(make_map(&map));

    void *value = (void *)7;
    TEST_ASSERT(remove(&map, "null", &value));
    TEST_ASSERT_NULL(value);
    TEST_ASSERT_EQ(ld_hashmap_count(&map), (size_t)1);
    value = (void *)7;
    TEST_ASSERT(!remove(&map, "null", &value));
    TEST_ASSERT_NULL(value);
    TEST_ASSERT(!remove(&map, "missing", NULL));
    TEST_ASSERT_EQ(ld_hashmap_count(&map), (size_t)1);
    TEST_ASSERT(remove(&map, "one", NULL));
    TEST_ASSERT_EQ(ld_hashmap_count(&map), (size_t)0);
    ld_hashmap_destroy(&map);
}

int main(int argc, char **argv, char **envp) {
    (void)envp;
    test_init(argc, argv);
    TEST_RUN(test_find_tells_a_null_value_from_a_missing_key);
    TEST_RUN(test_remove_tells_a_null_value_from_a_missing_key);
    return test_main();
}
