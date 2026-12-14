/*
 * DS-hashmap-iter-remove — ld_hashmap_iterate gives each entry the map
 * holds when the pass starts exactly once, whether or not its function
 * removes the key it is given.
 *
 * The pass went from the table's first slot to its last. A removal moves
 * the entries of the run after the slot removed back a slot each, as
 * Robin Hood keeps them, so the function's removal of the key it was
 * given moved the next entry into the slot the pass had just left, and
 * the pass skipped it. And a run that wraps from the table's last slot to
 * its first was given from both ends: an entry the pass gave in slot 0
 * could be moved back, by a removal near the table's end, into the last
 * slot, which the pass had still to reach, and was given again. The pass
 * now starts after an empty slot, which no run crosses and no removal
 * fills, and looks at the slot of an entry removed again.
 *
 * The program places keys in tables of 16 slots under a fixed map key,
 * having found keys of the home slots it needs: two in one run, whose
 * first is removed (the skip); three in a run that wraps, whose first,
 * near the table's end, is removed (the skip and the repeat). Then it
 * checks every layout of a few hundred, removing all of the keys or some.
 */

#include "test.h"
#include <lightc/format.h>
#include <lightc/print.h>
#include <lightc/string.h>
#include <lightdata/hashmap.h>

#define SLOTS     16           /* the first table's, which 12 keys fit in */
#define MAX_KEYS  96           /* of a pass: 3/4 of a table of 128 slots */
#define KEY_SIZE  16

static const uint8_t map_key[16] = { 0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15 };

/* --- Keys by their home slot --- */

/* The key "<prefix><n>" in buf. */
static const char *numbered_key(char *buf, const char *prefix, uint32_t n) {
    lc_format f = lc_format_start(buf, KEY_SIZE);
    lc_format_add_text(&f, prefix);
    lc_format_add_unsigned(&f, n);
    lc_format_finish(&f);
    return buf;
}

/* The home slot of key in a table of 16 slots under map_key: the slot that
 * a map of that key holding key alone puts it in. SIZE_MAX when the set
 * fails. */
static size_t home_slot(const char *key) {
    ld_hashmap probe = ld_hashmap_create_keyed(map_key);
    size_t slot = SIZE_MAX;
    if (lc_is_ok(ld_hashmap_set(&probe, key, NULL)) && probe.capacity == SLOTS) {
        for (size_t i = 0; i < SLOTS; i++)
            if (probe.entries[i].key != NULL) slot = i;
    }
    ld_hashmap_destroy(&probe);
    return slot;
}

/* Fill keys[0..n) with keys "w0", "w1" and on whose home slot is slot:
 * one key in 16 is, so 4,096 tries find a few. */
static bool find_keys(size_t slot, size_t n, char (*keys)[KEY_SIZE]) {
    size_t found = 0;
    for (uint32_t i = 0; i < 4096 && found < n; i++)
        if (home_slot(numbered_key(keys[found], "w", i)) == slot) found++;
    return found == n;
}

/* The slot of key in map, or SIZE_MAX. */
static size_t slot_of(const ld_hashmap *map, const char *key) {
    for (size_t i = 0; i < map->capacity; i++) {
        const char *k = map->entries[i].key;
        if (k != NULL && lc_string_equal(k, lc_string_length(k), key, lc_string_length(key))) return i;
    }
    return SIZE_MAX;
}

/* --- A pass that counts what it is given, and removes some keys --- */

typedef struct {
    ld_hashmap *map;
    char      (*keys)[KEY_SIZE];
    size_t      count;
    bool        remove[MAX_KEYS];   /* remove key k when it is given */
    uint32_t    given[MAX_KEYS];    /* the times key k was given */
    uint32_t    strangers;          /* keys given that are none of keys */
    uint32_t    wrong;              /* removals that gave a wrong value */
} pass;

static bool count_and_remove(const char *key, void *value, void *user_data) {
    pass *p = user_data;
    size_t length = lc_string_length(key);
    for (size_t k = 0; k < p->count; k++) {
        if (!lc_string_equal(key, length, p->keys[k], lc_string_length(p->keys[k]))) continue;
        if (value != (void *)(uintptr_t)(k + 1)) p->wrong++;
        if (++p->given[k] == 1 && p->remove[k]) {
            /* By the program's copy of the key: the map frees its own. */
            void *removed = NULL;
            if (!ld_hashmap_remove(p->map, p->keys[k], &removed) || removed != (void *)(uintptr_t)(k + 1))
                p->wrong++;
        }
        return true;
    }
    p->strangers++;
    return true;
}

/* Set keys[0..count) in map, in order, key k with the value k + 1. */
static bool set_keys(ld_hashmap *map, char (*keys)[KEY_SIZE], size_t count) {
    for (size_t k = 0; k < count; k++)
        if (lc_is_err(ld_hashmap_set(map, keys[k], (void *)(uintptr_t)(k + 1)))) return false;
    return ld_hashmap_count(map) == count;
}

/* Run a pass over map, which holds p's keys, and say whether it gave each
 * once, and removed those it was to remove, and only those. */
static bool pass_is_right(ld_hashmap *map, pass *p) {
    p->map = map;
    size_t kept = 0;
    for (size_t k = 0; k < p->count; k++) {
        p->given[k] = 0;
        kept += !p->remove[k];
    }
    p->strangers = 0;
    p->wrong = 0;

    ld_hashmap_iterate(map, count_and_remove, p);

    bool right = p->strangers == 0 && p->wrong == 0 && ld_hashmap_count(map) == kept;
    for (size_t k = 0; k < p->count; k++)
        right = right && p->given[k] == 1 && ld_hashmap_contains(map, p->keys[k]) == !p->remove[k];
    return right;
}

static char keys[MAX_KEYS][KEY_SIZE];

/* Two keys of home slot 5, in slots 5 and 6. Removing the first moves the
 * second back into slot 5, which the pass must look at again. */
static void test_removing_the_key_given_skips_no_entry(void) {
    TEST_REQUIRE(find_keys(5, 2, keys));
    ld_hashmap map = ld_hashmap_create_keyed(map_key);
    TEST_REQUIRE(set_keys(&map, keys, 2));
    TEST_REQUIRE(map.capacity == SLOTS);
    TEST_REQUIRE(slot_of(&map, keys[0]) == 5 && slot_of(&map, keys[1]) == 6);

    pass p = { .keys = keys, .count = 2, .remove = { true, true } };
    TEST_ASSERT(pass_is_right(&map, &p));
    TEST_ASSERT_EQ(p.given[0], (uint32_t)1);
    TEST_ASSERT_EQ(p.given[1], (uint32_t)1);      /* moved back into slot 5 */
    TEST_ASSERT_EQ(ld_hashmap_count(&map), (size_t)0);
    ld_hashmap_destroy(&map);
}

/* Three keys of home slot 14, in slots 14, 15 and 0: a run that wraps.
 * Removing the first, in slot 14, moves the second back into slot 14 and
 * the third from slot 0 into slot 15. A pass from slot 0 gave the third
 * in slot 0, then again in slot 15, and skipped the second. */
static void test_removing_the_key_given_repeats_no_entry_across_the_wrap(void) {
    TEST_REQUIRE(find_keys(14, 3, keys));
    ld_hashmap map = ld_hashmap_create_keyed(map_key);
    TEST_REQUIRE(set_keys(&map, keys, 3));
    TEST_REQUIRE(map.capacity == SLOTS);
    TEST_REQUIRE(slot_of(&map, keys[0]) == 14 && slot_of(&map, keys[1]) == 15 &&
                 slot_of(&map, keys[2]) == 0);

    pass p = { .keys = keys, .count = 3, .remove = { true, false, false } };
    TEST_ASSERT(pass_is_right(&map, &p));
    TEST_ASSERT_EQ(p.given[0], (uint32_t)1);
    TEST_ASSERT_EQ(p.given[1], (uint32_t)1);      /* moved back into slot 14 */
    TEST_ASSERT_EQ(p.given[2], (uint32_t)1);      /* moved back across the wrap, into slot 15 */
    TEST_ASSERT_EQ(ld_hashmap_count(&map), (size_t)2);
    ld_hashmap_destroy(&map);
}

/* The layouts of 12 keys in 16 slots and of 96 in 128, under 128 map keys
 * each, where a pass removes every key, every other one, or every third:
 * each key is given once, and the map holds the others after. */
static void test_removing_keys_in_many_layouts_gives_each_once(void) {
    static const size_t counts[] = { 12, 96 };
    size_t passes = 0, wrong = 0;
    for (size_t c = 0; c < 2; c++) {
        size_t count = counts[c];
        for (uint32_t k = 0; k < count; k++) (void)numbered_key(keys[k], "k", k);
        for (uint32_t variant = 0; variant < 128; variant++) {
            uint8_t key[16];
            for (size_t i = 0; i < 16; i++) key[i] = map_key[i];
            key[0] = (uint8_t)variant;
            for (size_t every = 1; every <= 3; every++) {
                ld_hashmap map = ld_hashmap_create_keyed(key);
                TEST_REQUIRE(set_keys(&map, keys, count));
                pass p = { .keys = keys, .count = count };
                for (size_t i = 0; i < count; i++) p.remove[i] = i % every == 0;
                passes++;
                wrong += !pass_is_right(&map, &p);
                ld_hashmap_destroy(&map);
            }
        }
    }
    if (wrong != 0) {
        _test_print_text("  ");
        lc_print_unsigned(TEST_FD, wrong);
        _test_print_text(" passes of ");
        lc_print_unsigned(TEST_FD, passes);
        _test_print_text(" skipped or repeated an entry, or removed a wrong one\n");
    }
    TEST_ASSERT_EQ(wrong, (size_t)0);
}

int main(int argc, char **argv, char **envp) {
    (void)envp;
    test_init(argc, argv);
    TEST_RUN(test_removing_the_key_given_skips_no_entry);
    TEST_RUN(test_removing_the_key_given_repeats_no_entry_across_the_wrap);
    TEST_RUN(test_removing_keys_in_many_layouts_gives_each_once);
    return test_main();
}
