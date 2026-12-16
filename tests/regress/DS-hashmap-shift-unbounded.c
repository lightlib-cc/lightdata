/*
 * DS-hashmap-shift-unbounded — the entries one ld_hashmap_set or one
 * ld_hashmap_remove moves must be bounded as a probe is, whatever keys it
 * is given, keys chosen with the map's key in hand among them: up to a
 * bound, and past it the map takes a new key, once a table, which a map of
 * ld_hashmap_create_keyed only notes.
 *
 * A set of a new key moves each entry from where its probe stops on a
 * slot, up to the next empty slot, and a removal moves each entry after
 * its slot back a slot, up to an empty slot or one in its home slot. The
 * map bounded only how far an entry lay past its home slot, so a set or a
 * removal could move up to the whole table's entries, again and again,
 * while every entry lay in its home slot or one past it, and the map took
 * no new key. It now also bounds the stretches, runs of entries in
 * consecutive slots each past its home slot, which are what a set moves
 * entries into and a removal moves entries of, at 1,152 entries
 * (<lightdata/hashmap.h>, "The probe bound, and the shift bound"): a set
 * that leaves a longer one takes a new key, as one that passes the probe
 * bound does.
 *
 * The program knows the map's key: lc_random_bytes, which a map of
 * ld_hashmap_create takes its key from, is wrapped (the program's
 * .ldflags), so the map's first key is the program's. With SipHash-1-3
 * under that key, the program finds keys of the home slots it needs in a
 * table of 2,048 slots, and sets them in the order of those slots, so each
 * table on the way holds them in their home slots too. It counts the
 * entries a set or a removal moves from the table before and after it,
 * slot by slot: the slots it changed, less the one the new key went into,
 * or the one a removal left empty.
 */

#include "test.h"
#include "../../src/internal.h"   /* ld_siphash13 */
#include <lightc/format.h>
#include <lightc/print.h>
#include <lightc/random.h>
#include <lightc/string.h>
#include <lightdata/hashmap.h>

/* The shift bound, as <lightdata/hashmap.h> states it. */
#define SHIFT_BOUND 1152

#define SLOTS 2048             /* the table the keys are found for */
#define RUN   1400             /* keys in a run from slot 0: above the bound, below 3/4 of SLOTS */

/* --- The map's key --- */

lc_result __real_lc_random_bytes(void *buf, size_t len);
lc_result __wrap_lc_random_bytes(void *buf, size_t len);

static const uint8_t known_key[16] = {
    0x5b, 0x13, 0xe2, 0x7c, 0x90, 0x4d, 0xa8, 0x31, 0xc6, 0x0f, 0x77, 0xd4, 0x29, 0xbe, 0x63, 0x8a,
};

/* The next draw of 16 bytes gives known_key, while give_known is set;
 * every other draw is the kernel's. */
static bool give_known;

lc_result __wrap_lc_random_bytes(void *buf, size_t len) {
    if (give_known && len == sizeof known_key) {
        give_known = false;
        lc_bytes_copy(buf, known_key, len);
        return lc_ok(0);
    }
    return __real_lc_random_bytes(buf, len);
}

/* --- Keys of chosen home slots --- */

/* keys[h] is a key whose home slot is h in a table of SLOTS slots under
 * known_key, for h below RUN, and second_of_0 another of home slot 0. */
static char keys[RUN][12];
static char second_of_0[12];

static size_t home_of(const char *key) {
    return (size_t)ld_siphash13(known_key, key, lc_string_length(key)) & (SLOTS - 1);
}

/* Fill keys and second_of_0 from the keys "a<n>", n = 0, 1, ..., once:
 * false when a million of them did not cover every slot, which a hash
 * that spreads them does in some 16,000. */
static bool find_keys(void) {
    static bool have[RUN], done;
    static size_t found;
    static bool second;
    char buf[12];
    if (done) return true;
    for (uint64_t n = 0; n < 1000000 && (found < RUN || !second); n++) {
        lc_format fmt = lc_format_start(buf, sizeof buf);
        lc_format_add_text(&fmt, "a");
        lc_format_add_unsigned(&fmt, n);
        lc_format_finish(&fmt);
        size_t home = home_of(buf);
        if (home >= RUN) continue;
        if (!have[home]) {
            lc_bytes_copy(keys[home], buf, sizeof buf);
            have[home] = true;
            found++;
        } else if (home == 0 && !second) {
            lc_bytes_copy(second_of_0, buf, sizeof buf);
            second = true;
        }
    }
    done = found == RUN && second;
    return done;
}

/* --- What a call moves --- */

static ld_hashmap_entry before[SLOTS];
static const ld_hashmap_entry *table_before;

static void snapshot(const ld_hashmap *map) {
    table_before = map->entries;
    lc_bytes_copy(before, map->entries, map->capacity * sizeof(ld_hashmap_entry));
}

/* The entries the call since snapshot moved in the same table: the slots
 * it changed, less the one it wrote the new key into or emptied. */
static size_t moved_since(const ld_hashmap *map) {
    size_t changed = 0;
    for (size_t i = 0; i < map->capacity; i++)
        changed += lc_bytes_compare(&before[i], &map->entries[i], sizeof(ld_hashmap_entry)) != 0;
    return changed == 0 ? 0 : changed - 1;
}

/* Say, beside the failed assertion that follows, how many entries the
 * call moved. */
static void say_moved(const char *call, size_t moved) {
    if (moved <= SHIFT_BOUND) return;
    lc_print_string(TEST_FD, "    ", 4);
    lc_print_string(TEST_FD, call, lc_string_length(call));
    lc_print_string(TEST_FD, " moved ", 7);
    lc_print_unsigned(TEST_FD, moved);
    lc_print_string(TEST_FD, " entries\n", 9);
}

static size_t rekeys_of(const ld_hashmap *map) {
    size_t skipped;
    return ld_hashmap_rekeys(map, &skipped);
}

static size_t skipped_of(const ld_hashmap *map) {
    size_t skipped;
    (void)ld_hashmap_rekeys(map, &skipped);
    return skipped;
}

/* Set key, and check what the set moved: at most the bound's entries, in
 * the same table, or a new key and a table it placed every entry in. */
static void bounded_set(ld_hashmap *map, const char *key) {
    bool grows = map->count + 1 > map->capacity - map->capacity / 4;
    size_t rekeys = rekeys_of(map);
    if (!grows) snapshot(map);
    TEST_REQUIRE_OK(ld_hashmap_set(map, key, NULL));
    if (grows) return;           /* a growth moves every entry, as it must */
    bool rekeyed = rekeys_of(map) == rekeys + 1 && map->entries != table_before;
    size_t moved = rekeyed ? 0 : moved_since(map);
    say_moved("a set", moved);
    TEST_ASSERT(moved <= SHIFT_BOUND);
}

/* Remove key, which the map holds, and check that the removal moved at
 * most the bound's entries. */
static void bounded_remove(ld_hashmap *map, const char *key) {
    snapshot(map);
    TEST_REQUIRE(ld_hashmap_remove(map, key, NULL));
    size_t moved = moved_since(map);
    say_moved("a removal", moved);
    TEST_ASSERT(moved <= SHIFT_BOUND);
}

/* A map of ld_hashmap_create of the known key, with the keys of home
 * slots 0 up to RUN in their home slots, in a table of SLOTS slots. */
static bool make_run(ld_hashmap *map) {
    give_known = true;
    *map = ld_hashmap_create();
    for (size_t h = 0; h < RUN; h++)
        if (lc_is_err(ld_hashmap_set(map, keys[h], NULL))) return false;
    return map->capacity == SLOTS && lc_bytes_compare(map->hash_key, known_key, 16) == 0 && map->longest == 0;
}

/* ========================================================================
 * The tests
 * ======================================================================== */

/* A key of home slot 0 set before a run of entries each in its home slot
 * would move every one of them on a slot: the set moves at most the
 * bound's, or the map takes a new key. Then removing that key, and
 * setting and removing it again, each moves at most the bound's. */
static void test_a_set_before_a_run_moves_at_most_the_bound(void) {
    TEST_REQUIRE(find_keys());
    ld_hashmap map;
    TEST_REQUIRE(make_run(&map));
    bounded_set(&map, second_of_0);
    bounded_remove(&map, second_of_0);
    for (int round = 0; round < 8; round++) {
        bounded_set(&map, second_of_0);
        bounded_remove(&map, second_of_0);
    }
    TEST_ASSERT(rekeys_of(&map) <= 1);
    TEST_ASSERT_EQ(ld_hashmap_count(&map), (size_t)RUN);
    ld_hashmap_check(&map);
    ld_hashmap_destroy(&map);
}

/* Keys of home slots 0, 0, 1, 2, ... set in that order each lie a slot
 * past their home slots, but the first, and each set moves no entry: the
 * map must still not let their stretch grow so long that removing the
 * first key moves more than the bound's entries. */
static void test_a_remove_before_a_stretch_moves_at_most_the_bound(void) {
    TEST_REQUIRE(find_keys());
    give_known = true;
    ld_hashmap map = ld_hashmap_create();
    bounded_set(&map, keys[0]);
    bounded_set(&map, second_of_0);
    for (size_t h = 1; h < RUN - 1; h++) bounded_set(&map, keys[h]);
    TEST_REQUIRE_EQ(map.capacity, (size_t)SLOTS);
    bounded_remove(&map, keys[0]);
    bounded_remove(&map, second_of_0);
    TEST_ASSERT(rekeys_of(&map) <= 1);
    TEST_ASSERT_EQ(ld_hashmap_count(&map), (size_t)RUN - 2);
    ld_hashmap_check(&map);
    ld_hashmap_destroy(&map);
}

/* A map of the caller's key never takes a new one: where the set before
 * the run would make a map of ld_hashmap_create rekey, it notes the rekey
 * skipped, once for the table, and keeps the caller's key. */
static void test_a_map_of_the_callers_key_notes_the_bound_passed(void) {
    TEST_REQUIRE(find_keys());
    ld_hashmap map = ld_hashmap_create_keyed(known_key);
    for (size_t h = 0; h < RUN; h++) TEST_REQUIRE_OK(ld_hashmap_set(&map, keys[h], NULL));
    TEST_REQUIRE_EQ(map.capacity, (size_t)SLOTS);
    TEST_REQUIRE_EQ(skipped_of(&map), (size_t)0);
    TEST_ASSERT_OK(ld_hashmap_set(&map, second_of_0, NULL));
    TEST_ASSERT_EQ(skipped_of(&map), (size_t)1);
    TEST_ASSERT_EQ(rekeys_of(&map), (size_t)0);
    TEST_ASSERT(map.rekey_spent);
    TEST_ASSERT(lc_bytes_compare(map.hash_key, known_key, 16) == 0);
    ld_hashmap_check(&map);
    ld_hashmap_destroy(&map);
}

int main(int argc, char **argv, char **envp) {
    (void)envp;
    test_init(argc, argv);

    TEST_RUN(test_a_set_before_a_run_moves_at_most_the_bound);
    TEST_RUN(test_a_remove_before_a_stretch_moves_at_most_the_bound);
    TEST_RUN(test_a_map_of_the_callers_key_notes_the_bound_passed);

    return test_main();
}
