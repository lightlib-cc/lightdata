/*
 * test_check.c — the checkers, ld_array_check, ld_hashmap_check,
 * ld_bytemap_check, ld_list_check, ld_ringbuf_check and ld_bytes_check, and
 * the build with LD_PARANOID.
 *
 * Each checker returns on a structure that is whole all through its life:
 * made, grown, emptied, destroyed and made again; for the map, of either
 * kind, and inside each of its passes; for the ring, from its producer and
 * its consumer as they run. And each stops the program with lc_panic,
 * naming itself and the invariant that broke, when one field or link of a
 * structure that was whole is broken by hand: one case for each invariant
 * its header lists, each in a child, through tests/regress/misuse.h.
 *
 * The last tests check what LD_PARANOID changes: in a build with it, each
 * function that may change a structure checks it as it returns, so a
 * structure broken before the call stops the program after it; in a build
 * without it, none does, and the call returns.
 */

#include "test.h"
#include "regress/misuse.h"
#include "../src/internal.h"   /* ld_siphash13, ld_hashmap_rekeys and the shift bound, for the stretch maps */
#include <lightc/format.h>
#include <lightc/string.h>
#include <lightc/thread.h>
#include <lightdata/array.h>
#include <lightdata/bytes.h>
#include <lightdata/bytemap.h>
#include <lightdata/hashmap.h>
#include <lightdata/list.h>
#include <lightdata/ringbuf.h>
#include <stdatomic.h>

#ifdef LD_PARANOID
#define PARANOID true
#else
#define PARANOID false
#endif

/* ========================================================================
 * Helpers
 * ======================================================================== */

/* Runs scenario in a child, and checks that it ends by lc_panic, naming
 * checker, with why after it: "CHECKER: WHY", as ld_trap joins them. */
static void expect_broken(int32_t (*scenario)(void), const char *checker, const char *why) {
    char needle[256];
    size_t checker_length = lc_string_length(checker), why_length = lc_string_length(why);
    TEST_REQUIRE(checker_length + 2 + why_length < sizeof needle);
    lc_bytes_copy(needle, checker, checker_length);
    lc_bytes_copy(needle + checker_length, ": ", 2);
    lc_bytes_copy(needle + checker_length + 2, why, why_length);
    misuse_expect_panic(scenario, checker);
    bool named = lc_string_contains(misuse_said, lc_string_length(misuse_said), needle,
                                    checker_length + 2 + why_length);
    if (!named) {
        misuse_say("  expected: ");
        misuse_say(needle);
        misuse_say("\n");
    }
    TEST_ASSERT(named);   /* "CHECKER: WHY" */
}

/* Runs scenario in a child, and checks that it returned, as a call that
 * checks nothing does on a broken structure. */
static void expect_went_on(int32_t (*scenario)(void), const char *call) {
    misuse_end end;
    TEST_REQUIRE(misuse_run(scenario, call, &end));
    TEST_ASSERT(!end.killed);
    TEST_ASSERT_EQ(end.status & 0x7f, 0);                       /* no signal */
    TEST_ASSERT_EQ((end.status >> 8) & 0xff, MISUSE_WENT_ON);
}

/* The key "<prefix><n>", n in 6 digits, in buf. */
static const char *numbered_key(char *buf, size_t size, const char *prefix, uintptr_t n) {
    lc_format fmt = lc_format_start(buf, size);
    lc_format_add_text(&fmt, prefix);
    lc_format_add_unsigned_padded(&fmt, n, 6, '0');
    lc_format_finish(&fmt);
    return buf;
}

/* ========================================================================
 * ld_array_check
 * ======================================================================== */

/* A whole array returns through its life: made, grown through several
 * buffers, with elements inserted and removed at each end and in the
 * middle, emptied, destroyed, used again and destroyed twice; and one of
 * element size 0, which push, insert and reserve refuse, and one whose
 * growth does not fit, which they refuse too. */
static void test_array_check_returns_through_its_life(void) {
    ld_array arr = ld_array_create(sizeof(uint32_t));
    ld_array_check(&arr);
    for (uint32_t i = 0; i < 100; i++) {
        TEST_REQUIRE_PTR_OK(ld_array_push(&arr, &i));
        ld_array_check(&arr);
    }
    uint32_t v = 7;
    TEST_REQUIRE_PTR_OK(ld_array_insert(&arr, 0, &v));
    ld_array_check(&arr);
    TEST_REQUIRE_PTR_OK(ld_array_insert(&arr, 50, ld_array_get(&arr, 3)));
    ld_array_check(&arr);
    TEST_REQUIRE_OK(ld_array_remove(&arr, 10));
    ld_array_check(&arr);
    TEST_ASSERT_EQ(ld_array_remove(&arr, 1000).error, (int32_t)LC_ERR_INVAL);
    ld_array_check(&arr);
    TEST_REQUIRE_OK(ld_array_reserve(&arr, 1000));
    ld_array_check(&arr);
    while (ld_array_pop(&arr, &v)) ld_array_check(&arr);
    TEST_ASSERT_EQ(ld_array_count(&arr), (size_t)0);
    TEST_REQUIRE_PTR_OK(ld_array_push(&arr, &v));
    ld_array_clear(&arr);
    ld_array_check(&arr);
    ld_array_destroy(&arr);
    ld_array_check(&arr);
    TEST_REQUIRE_PTR_OK(ld_array_push(&arr, &v));
    ld_array_check(&arr);
    ld_array_destroy(&arr);
    ld_array_destroy(&arr);
    ld_array_check(&arr);

    ld_array zero = ld_array_create(0);
    ld_array_check(&zero);
    TEST_ASSERT_EQ(ld_array_push(&zero, &v).error, (int32_t)LC_ERR_INVAL);
    TEST_ASSERT_EQ(ld_array_reserve(&zero, 8).error, (int32_t)LC_ERR_INVAL);
    ld_array_check(&zero);
    ld_array_destroy(&zero);
    ld_array_check(&zero);

    ld_array huge = ld_array_create((size_t)1 << 61);
    TEST_ASSERT_EQ(ld_array_reserve(&huge, 8).error, (int32_t)LC_ERR_NOMEM);
    ld_array_check(&huge);
    ld_array_destroy(&huge);

    /* The ranges and the shrink: n at once, of the array's own elements
     * too, out and back in, and the buffer given back, then freed. */
    ld_array ranges = ld_array_create(sizeof(uint32_t));
    uint32_t src[40];
    for (uint32_t i = 0; i < 40; i++) src[i] = i;
    TEST_REQUIRE_OK(ld_array_append(&ranges, src, 40));
    ld_array_check(&ranges);
    TEST_REQUIRE_OK(ld_array_append(&ranges, ld_array_data(&ranges), 40));
    ld_array_check(&ranges);
    TEST_REQUIRE_OK(ld_array_insert_range(&ranges, 10, ld_array_get(&ranges, 30), 20));
    ld_array_check(&ranges);
    TEST_REQUIRE_OK(ld_array_remove_range(&ranges, 5, 60));
    ld_array_check(&ranges);
    TEST_REQUIRE_OK(ld_array_swap_remove(&ranges, 0));
    ld_array_check(&ranges);
    TEST_ASSERT_EQ(ld_array_append(&ranges, src, SIZE_MAX).error, (int32_t)LC_ERR_INVAL);
    ld_array_check(&ranges);
    TEST_REQUIRE_OK(ld_array_shrink(&ranges));
    ld_array_check(&ranges);
    TEST_ASSERT_EQ(ranges.capacity, ld_array_count(&ranges));
    ld_array_clear(&ranges);
    TEST_REQUIRE_OK(ld_array_shrink(&ranges));
    ld_array_check(&ranges);
    TEST_ASSERT_NULL(ranges.data);
    ld_array_destroy(&ranges);
}

/* --- Each invariant broken --- */

/* What each checker says of an allocator that is none of lightc's. */
#define ALLOCATOR_NOT_LIGHTCS \
    "an allocator that is none of lightc's: a kind it does not have, or a context that does not fit its kind"

/* An array of 3 elements of 4 bytes, in a buffer of 8, whole. */
static bool array_make(ld_array *arr) {
    *arr = ld_array_create(sizeof(uint32_t));
    for (uint32_t i = 0; i < 3; i++)
        if (lc_ptr_is_err(ld_array_push(arr, &i))) return false;
    return arr->capacity == 8;
}

/* The allocator: one that is all zero, as a stray write of zeros leaves
 * it, and one of a kind lightc has with a context that kind has not. */
static void array_allocator_0(ld_array *arr)    { arr->allocator = (lc_allocator){ .kind = 0, .context = NULL }; }
static void array_allocator_with(ld_array *arr) { arr->allocator.context = arr; }
static void array_drop_buffer(ld_array *arr)    { arr->data = NULL; }
static void array_capacity_0(ld_array *arr)     { arr->capacity = 0; }
static void array_element_size_0(ld_array *arr) { arr->element_size = 0; }
static void array_size_too_big(ld_array *arr)   { arr->element_size = SIZE_MAX / 4; }
static void array_count_past(ld_array *arr)     { arr->count = arr->capacity + 1; }
static void array_max_count(ld_array *arr)      { arr->max_count = arr->capacity - 1; }
static void array_max_bytes(ld_array *arr)      { arr->max_bytes = arr->capacity * arr->element_size - 1; }

static const struct {
    void (*breaks)(ld_array *arr);
    const char *why;
} array_cases[] = {
    { array_allocator_0,    ALLOCATOR_NOT_LIGHTCS },
    { array_allocator_with, ALLOCATOR_NOT_LIGHTCS },
    { array_drop_buffer,    "no buffer, but a capacity" },
    { array_capacity_0,     "a buffer, but a capacity of 0" },
    { array_element_size_0, "a buffer, for elements of size 0" },
    { array_size_too_big,   "a capacity whose size in bytes, times the element size, does not fit in a size_t" },
    { array_max_count,      "a capacity above the limit on the count, max_count" },
    { array_max_bytes,      "a buffer whose size in bytes is above the limit, max_bytes" },
    { array_count_past,     "a count above the capacity" },
};
static size_t array_case;

static int32_t array_broken(void) {
    ld_array arr;
    if (!array_make(&arr)) return MISUSE_STEP_SETUP;
    ld_array_check(&arr);
    array_cases[array_case].breaks(&arr);
    ld_array_check(&arr);
    return MISUSE_WENT_ON;
}

static void test_array_check_traps_on_each_invariant_broken(void) {
    for (array_case = 0; array_case < sizeof array_cases / sizeof array_cases[0]; array_case++)
        expect_broken(array_broken, "ld_array_check", array_cases[array_case].why);
}

/* ========================================================================
 * ld_hashmap_check
 * ======================================================================== */

static const uint8_t reference_key[16] = {
    0x00, 0x01, 0x02, 0x03, 0x04, 0x05, 0x06, 0x07, 0x08, 0x09, 0x0a, 0x0b, 0x0c, 0x0d, 0x0e, 0x0f,
};

/* Set the keys "<prefix>000000" up to n, with the values 1 to n, checking
 * the map after each. */
static bool map_fill(ld_hashmap *map, const char *prefix, uintptr_t n) {
    char buf[16];
    for (uintptr_t i = 0; i < n; i++) {
        if (lc_is_err(ld_hashmap_set(map, numbered_key(buf, sizeof buf, prefix, i), (void *)(i + 1)))) return false;
        ld_hashmap_check(map);
    }
    return true;
}

/* What the passes below do, beside checking the map: the key given, or
 * every other one, is removed or given a new value, and a pass of
 * iterate is made inside each. */
static ld_hashmap *pass_map;
static size_t pass_calls;

static bool check_inner(const char *key, void *value, void *user_data) {
    (void)key, (void)value, (void)user_data;
    ld_hashmap_check(pass_map);
    return true;
}

static bool check_and_remove(const char *key, void *value, void *user_data) {
    (void)value, (void)user_data;
    ld_hashmap_check(pass_map);
    if (pass_calls++ % 2 == 0) {
        ld_hashmap_iterate(pass_map, check_inner, NULL);
        ld_hashmap_check(pass_map);
        TEST_ASSERT(ld_hashmap_remove(pass_map, key, NULL));
    } else {
        TEST_ASSERT_OK(ld_hashmap_set(pass_map, key, (void *)3));
    }
    ld_hashmap_check(pass_map);
    return true;
}

static bool check_and_choose(const char *key, void *value, void *context) {
    (void)value, (void)context;
    ld_hashmap_check(pass_map);
    TEST_ASSERT_OK(ld_hashmap_set(pass_map, key, (void *)5));
    ld_hashmap_check(pass_map);
    return pass_calls++ % 3 == 0;
}

static void check_in_clear(void *value) {
    (void)value;
    ld_hashmap_check(pass_map);
    ld_hashmap_iterate(pass_map, check_inner, NULL);
    pass_calls++;
}

/* The life of one map, checked after each call: grown through six tables,
 * given new values, emptied by removals, by iterate removing every other
 * key, by remove_if, by a cursor's loop and by clear, each pass checking
 * it inside too, shrunk, then destroyed, used again and destroyed
 * again. */
static void map_life(ld_hashmap *map) {
    pass_map = map;
    ld_hashmap_check(map);
    TEST_ASSERT(!ld_hashmap_remove(map, "none", NULL));
    ld_hashmap_check(map);
    TEST_REQUIRE(map_fill(map, "a", 600));
    TEST_ASSERT_EQ(map->capacity, (size_t)1024);
    TEST_REQUIRE(map_fill(map, "a", 600));                  /* new values */
    char buf[16];
    for (uintptr_t i = 0; i < 600; i += 2) {
        TEST_ASSERT(ld_hashmap_remove(map, numbered_key(buf, sizeof buf, "a", i), NULL));
        ld_hashmap_check(map);
    }
    TEST_ASSERT_EQ(ld_hashmap_count(map), (size_t)300);

    pass_calls = 0;
    ld_hashmap_iterate(map, check_and_remove, NULL);
    ld_hashmap_check(map);
    TEST_ASSERT_EQ(ld_hashmap_count(map), (size_t)150);

    pass_calls = 0;
    size_t removed = ld_hashmap_remove_if(map, check_and_choose, NULL);
    ld_hashmap_check(map);
    TEST_ASSERT_EQ(removed, (size_t)50);

    /* A cursor's pass, checked as it goes, that removes every third key
     * given and gives every other a new value; then shrinks, the first to
     * a table of 128, the second with nothing to give back. */
    ld_hashmap_cursor cursor = {};
    const char *key;
    size_t given = 0;
    while (ld_hashmap_next(map, &cursor, &key, NULL)) {
        ld_hashmap_check(map);
        if (given++ % 3 == 0) TEST_ASSERT(ld_hashmap_remove(map, key, NULL));
        else TEST_ASSERT_OK(ld_hashmap_set(map, key, (void *)7));
        ld_hashmap_check(map);
    }
    ld_hashmap_check(map);
    TEST_ASSERT_EQ(given, (size_t)100);
    TEST_ASSERT_EQ(ld_hashmap_count(map), (size_t)66);
    TEST_ASSERT_OK(ld_hashmap_shrink(map));
    ld_hashmap_check(map);
    TEST_ASSERT_EQ(map->capacity, (size_t)128);
    TEST_ASSERT_OK(ld_hashmap_shrink(map));
    ld_hashmap_check(map);
    ld_hashmap_cursor stopped = {};
    TEST_ASSERT(ld_hashmap_next(map, &stopped, &key, NULL));
    ld_hashmap_check(map);
    ld_hashmap_stop(map, &stopped);
    ld_hashmap_check(map);

    pass_calls = 0;
    ld_hashmap_clear(map, check_in_clear);
    ld_hashmap_check(map);
    TEST_ASSERT_EQ(pass_calls, (size_t)66);
    TEST_ASSERT_EQ(ld_hashmap_count(map), (size_t)0);
    ld_hashmap_clear(map, NULL);
    ld_hashmap_check(map);

    TEST_REQUIRE(map_fill(map, "b", 40));
    ld_hashmap_clear(map, NULL);
    ld_hashmap_check(map);
    TEST_ASSERT_OK(ld_hashmap_shrink(map));                 /* no entries: no table */
    ld_hashmap_check(map);
    TEST_ASSERT_NULL(map->entries);
    TEST_REQUIRE(map_fill(map, "b", 40));
    ld_hashmap_destroy(map);
    ld_hashmap_check(map);
    TEST_REQUIRE(map_fill(map, "c", 20));
    ld_hashmap_destroy(map);
    ld_hashmap_destroy(map);
    ld_hashmap_check(map);
}

/* A whole map returns through its life, of either kind: one of
 * ld_hashmap_create, which takes its key at its first set, and one of
 * ld_hashmap_create_keyed. */
static void test_hashmap_check_returns_through_its_life(void) {
    ld_hashmap map = ld_hashmap_create();
    map_life(&map);
    ld_hashmap keyed = ld_hashmap_create_keyed(reference_key);
    map_life(&keyed);
}

/* --- Each invariant broken --- */

/* Where a case breaks the map: a map of ld_hashmap_create with no table;
 * one of 90 keys in 128 slots; that one inside a pass, of iterate or of
 * clear; or a map of make_stretch_map below, its stretch from slot 1 or
 * round the end of the table. */
enum map_start { MAP_NONE, MAP_FULL, MAP_IN_ITERATE, MAP_IN_CLEAR, MAP_STRETCH, MAP_STRETCH_ROUND };

#define MAP_KEYS 90

static ld_hashmap broken_map;

/* A map of the caller's key, in 2,048 slots: STRETCH_RUN keys of the home
 * slots from first on, one each, set in that order so each lies in its
 * home slot; then another of home slot first, whose set moves every one
 * after it on a slot, into a stretch of STRETCH_RUN entries past their
 * home slots, past the shift bound. The map notes a rekey skipped, and
 * its table's rekey is spent. MAP_STRETCH's starts at slot 0, and
 * MAP_STRETCH_ROUND's half its run before the end of the table, so its
 * stretch goes on round into slot 0. Each is made once, in the test, as
 * its keys take some 16,000 hashes to find, and each case's child starts
 * from a copy of it. */
#define STRETCH_SLOTS 2048
#define STRETCH_RUN   1200

static ld_hashmap stretch_maps[2];
static const size_t stretch_first[2] = { 0, STRETCH_SLOTS - STRETCH_RUN / 2 };

static bool make_stretch_map(ld_hashmap *map, size_t first) {
    static char keys[STRETCH_RUN + 1][12];
    bool have[STRETCH_RUN] = {};
    size_t found = 0;
    bool second = false;
    char buf[12];
    for (uintptr_t n = 0; n < 1000000 && (found < STRETCH_RUN || !second); n++) {
        numbered_key(buf, sizeof buf, "s", n);
        size_t home = (size_t)ld_siphash13(reference_key, buf, lc_string_length(buf)) & (STRETCH_SLOTS - 1);
        size_t place = (home - first) & (STRETCH_SLOTS - 1);
        if (place >= STRETCH_RUN) continue;
        if (!have[place]) {
            lc_bytes_copy(keys[place], buf, sizeof buf);
            have[place] = true;
            found++;
        } else if (place == 0 && !second) {
            lc_bytes_copy(keys[STRETCH_RUN], buf, sizeof buf);
            second = true;
        }
    }
    if (found < STRETCH_RUN || !second) return false;
    *map = ld_hashmap_create_keyed(reference_key);
    for (size_t i = 0; i <= STRETCH_RUN; i++)
        if (lc_is_err(ld_hashmap_set(map, keys[i], NULL))) return false;
    size_t skipped;
    return map->capacity == STRETCH_SLOTS && ld_hashmap_rekeys(map, &skipped) == 0 && skipped == 1 &&
           map->rekey_spent && map->longest == 1 && STRETCH_RUN > LD_HASHMAP_SHIFT_BOUND;
}

/* How far the entry in slot i lies past its home slot. */
static size_t slot_distance(const ld_hashmap *map, size_t i) {
    return (i - (size_t)map->entries[i].hash) & (map->capacity - 1);
}

/* The first slot whose entry is in its home slot and the slot after it
 * empty, or SIZE_MAX. */
static size_t at_home_before_an_empty_slot(const ld_hashmap *map) {
    for (size_t i = 0; i + 1 < map->capacity; i++)
        if (map->entries[i].key != NULL && slot_distance(map, i) == 0 && map->entries[i + 1].key == NULL) return i;
    return SIZE_MAX;
}

/* The first slot whose entry and the next one lie both past their home
 * slots, which differ, or SIZE_MAX: swapped, the second lies a slot
 * nearer its home and the first a slot further from its own, two past the
 * second. */
static size_t two_entries_to_swap(const ld_hashmap *map) {
    for (size_t i = 0; i + 1 < map->capacity; i++) {
        const ld_hashmap_entry *a = &map->entries[i], *b = &map->entries[i + 1];
        if (a->key == NULL || b->key == NULL) continue;
        size_t da = slot_distance(map, i), db = slot_distance(map, i + 1);
        if (da > 0 && db > 0 && db <= da) return i;
    }
    return SIZE_MAX;
}

static size_t first_slot(const ld_hashmap *map, bool occupied) {
    for (size_t i = 0; i < map->capacity; i++)
        if ((map->entries[i].key != NULL) == occupied) return i;
    return SIZE_MAX;
}

static void map_capacity_0(ld_hashmap *map)    { map->capacity = 0; }
static void map_count(ld_hashmap *map)         { map->count = 1; }
static void map_passes(ld_hashmap *map)        { map->passes = 1; }
static void map_entries(ld_hashmap *map)       { map->entries = NULL; }
static void map_unkeyed(ld_hashmap *map)       { map->keyed = false; }
static void map_capacity_96(ld_hashmap *map)   { map->capacity = 96; }
static void map_capacity_huge(ld_hashmap *map) { map->capacity = (size_t)1 << 60; }
static void map_overfull(ld_hashmap *map)      { map->count = 97; }
static void map_key_byte(ld_hashmap *map)      { map->hash_key[5] = 1; }
static void map_pass_slot(ld_hashmap *map)     { map->pass_slot = first_slot(map, true); }
static void map_clearing(ld_hashmap *map)      { map->clearing = true; }
static void map_slot_past(ld_hashmap *map)     { map->pass_slot = map->capacity; }
static void map_slot_empty(ld_hashmap *map)    { map->pass_slot = first_slot(map, false); }
static void map_empty_value(ld_hashmap *map)   { map->entries[first_slot(map, false)].value = (void *)1; }
static void map_length(ld_hashmap *map)        { map->entries[first_slot(map, true)].length++; }
/* A bit of the hash above those that pick the home slot, so only the hash
 * is wrong, and not the entry's place. */
static void map_hash(ld_hashmap *map)          { map->entries[first_slot(map, true)].hash ^= (uint64_t)1 << 40; }
static void map_count_less(ld_hashmap *map)    { map->count--; }
static void map_key_bytes(ld_hashmap *map)     { map->key_bytes++; }
static void map_key_bytes_none(ld_hashmap *map) { map->key_bytes = 8; }
static void map_max_count(ld_hashmap *map)     { map->max_count = map->count - 1; }
static void map_max_bytes(ld_hashmap *map) {
    map->max_bytes = map->capacity * sizeof(ld_hashmap_entry) + map->key_bytes - 1;
}
/* The allocator: of a kind lightc does not have, and of an arena with no
 * arena. */
static void map_allocator_kind(ld_hashmap *map) { map->allocator.kind = 9; }
static void map_allocator_none(ld_hashmap *map) { map->allocator = (lc_allocator){ .kind = LC_ALLOCATOR_ARENA, .context = NULL }; }
/* The probe bound's fields. A table of 128 slots has a bound of 78, and
 * had three tables before it, of 16, 32 and 64 slots. MAP_FULL's map is of
 * the caller's key. */
static void map_longest_none(ld_hashmap *map)  { map->longest = 1; }
static void map_rekeyed(ld_hashmap *map)       { map->rekeys = 1; }
static void map_longest_all(ld_hashmap *map)   { map->longest = map->capacity; }
static void map_past_unspent(ld_hashmap *map)  { map->longest = 100; }
static void map_spent(ld_hashmap *map)         { map->rekey_spent = true; }
static void map_skipped_4(ld_hashmap *map)     { map->rekeys_skipped = 4; }
static void map_callers_key(ld_hashmap *map)   { map->callers_key = true; }
/* A stretch map, its stretch past the shift bound, as if no set had spent
 * the table's rekey for it. */
static void map_unspent(ld_hashmap *map)       { map->rekey_spent = false; }

/* The longest distance of the map's entries, one less than any entry's:
 * the entry furthest from its home slot, of 1 slot or more in MAP_FULL's
 * map, lies past it. */
static void map_longest_short(ld_hashmap *map) {
    size_t longest = 0;
    for (size_t i = 0; i < map->capacity; i++)
        if (map->entries[i].key != NULL && slot_distance(map, i) > longest) longest = slot_distance(map, i);
    if (longest == 0) lc_kernel_exit(MISUSE_STEP_SETUP);
    map->longest = longest - 1;
}

/* An entry moved a slot on from its home slot, into the empty slot after
 * it, which leaves its home slot empty. */
static void map_after_empty(ld_hashmap *map) {
    size_t i = at_home_before_an_empty_slot(map);
    if (i == SIZE_MAX) lc_kernel_exit(MISUSE_STEP_SETUP);
    map->entries[i + 1] = map->entries[i];
    map->entries[i] = (ld_hashmap_entry){ .key = NULL, .value = NULL, .hash = 0, .length = 0 };
}

static void map_swapped(ld_hashmap *map) {
    size_t i = two_entries_to_swap(map);
    if (i == SIZE_MAX) lc_kernel_exit(MISUSE_STEP_SETUP);
    ld_hashmap_entry a = map->entries[i];
    map->entries[i] = map->entries[i + 1];
    map->entries[i + 1] = a;
}

static const struct {
    enum map_start start;
    void (*breaks)(ld_hashmap *map);
    const char *why;
} map_cases[] = {
    { MAP_FULL,       map_allocator_kind, ALLOCATOR_NOT_LIGHTCS },
    { MAP_NONE,       map_allocator_none, ALLOCATOR_NOT_LIGHTCS },
    { MAP_FULL,       map_capacity_0,    "a capacity of 0, but a table" },
    { MAP_NONE,       map_count,         "no table, but a count of entries" },
    { MAP_NONE,       map_passes,        "a pass going on over a map with no table" },
    { MAP_NONE,       map_longest_none,  "no table, but a longest distance" },
    { MAP_NONE,       map_spent,         "no table, but a rekey spent or counted" },
    { MAP_NONE,       map_rekeyed,       "no table, but a rekey spent or counted" },
    { MAP_FULL,       map_entries,       "a capacity, but no table" },
    { MAP_FULL,       map_unkeyed,       "a table, but no key" },
    { MAP_FULL,       map_capacity_96,   "a capacity that is not a power of two of at least 16" },
    { MAP_FULL,       map_capacity_huge, "a capacity whose table's size in bytes does not fit in a size_t" },
    { MAP_FULL,       map_overfull,      "more entries than 3/4 of the slots" },
    { MAP_FULL,       map_longest_all,   "a longest distance not below the capacity" },
    { MAP_FULL,       map_past_unspent,  "a longest distance past the probe bound, with the table's rekey not spent" },
    { MAP_FULL,       map_spent,         "the table's rekey spent, but no rekey made or skipped" },
    { MAP_FULL,       map_skipped_4,     "more rekeys made and skipped than tables that spent their rekey" },
    { MAP_NONE,       map_key_byte,      "no key, but a key that is not all zero" },
    { MAP_NONE,       map_callers_key,   "the caller's key, but no key" },
    { MAP_FULL,       map_rekeyed,       "a rekey made with the caller's key, which the map never replaces" },
    { MAP_FULL,       map_pass_slot,     "a pass slot, with no pass going on" },
    { MAP_FULL,       map_clearing,      "ld_hashmap_clear's pass marked, with no pass going on" },
    { MAP_IN_CLEAR,   map_pass_slot,     "a pass slot inside ld_hashmap_clear's pass, which sets none" },
    { MAP_IN_ITERATE, map_slot_past,     "a pass slot past the table" },
    { MAP_IN_ITERATE, map_slot_empty,    "a pass slot that holds no entry" },
    { MAP_FULL,       map_empty_value,   "an empty slot that is not all zero" },
    { MAP_FULL,       map_length,        "an entry's length is not its key's" },
    { MAP_FULL,       map_hash,          "an entry's hash is not its key's SipHash-1-3 under the map's key" },
    { MAP_FULL,       map_longest_short, "an entry further from its home slot than the map's longest distance" },
    { MAP_FULL,       map_after_empty,   "an entry past its home slot, after an empty slot, where a probe for its key stops" },
    { MAP_FULL,       map_swapped,       "an entry further from its home slot than one past the entry before it, "
                                         "where a probe for its key stops" },
    { MAP_FULL,       map_count_less,    "a count that is not the number of entries" },
    { MAP_FULL,       map_key_bytes,     "a count of the keys' copies' bytes that is not the sum of their lengths and NULs" },
    { MAP_NONE,       map_key_bytes_none, "a count of the keys' copies' bytes that is not the sum of their lengths and NULs" },
    { MAP_FULL,       map_max_count,     "more entries than the limit on the count, max_count" },
    { MAP_FULL,       map_max_bytes,     "more bytes, the table's and the keys' copies', than the limit, max_bytes" },
    { MAP_STRETCH,    map_unspent,       "a stretch of entries past their home slots longer than the shift bound, "
                                         "with the table's rekey not spent" },
    { MAP_STRETCH_ROUND, map_unspent,    "a stretch of entries past their home slots longer than the shift bound, "
                                         "with the table's rekey not spent" },
};
static size_t map_case;

/* Inside a pass: the map is whole there, as the check before the break
 * shows; once broken, the check must stop the program, and if it does
 * not, the child ends here, before the pass goes on over a broken map. */
static void break_in_a_pass(void) {
    ld_hashmap_check(&broken_map);
    map_cases[map_case].breaks(&broken_map);
    ld_hashmap_check(&broken_map);
    lc_kernel_exit(MISUSE_WENT_ON);
}

static bool break_in_iterate(const char *key, void *value, void *user_data) {
    (void)key, (void)value, (void)user_data;
    break_in_a_pass();
    return false;
}

static void break_in_clear(void *value) {
    (void)value;
    break_in_a_pass();
}

static int32_t map_broken(void) {
    enum map_start start = map_cases[map_case].start;
    if (start == MAP_NONE) {
        broken_map = ld_hashmap_create();
    } else if (start == MAP_STRETCH || start == MAP_STRETCH_ROUND) {
        broken_map = stretch_maps[start == MAP_STRETCH_ROUND];
        if (broken_map.capacity != STRETCH_SLOTS) return MISUSE_STEP_SETUP;
    } else {
        broken_map = ld_hashmap_create_keyed(reference_key);
        if (!map_fill(&broken_map, "k", MAP_KEYS) || broken_map.capacity != 128) return MISUSE_STEP_SETUP;
    }
    if (start == MAP_IN_ITERATE) ld_hashmap_iterate(&broken_map, break_in_iterate, NULL);
    if (start == MAP_IN_CLEAR) ld_hashmap_clear(&broken_map, break_in_clear);
    ld_hashmap_check(&broken_map);
    map_cases[map_case].breaks(&broken_map);
    ld_hashmap_check(&broken_map);
    return MISUSE_WENT_ON;
}

/* The map of MAP_FULL has a slot for each of the moves above, and the
 * fields each probe-bound case starts from, so that each case breaks what
 * it says. */
static void test_hashmap_check_cases_find_their_slots(void) {
    ld_hashmap map = ld_hashmap_create_keyed(reference_key);
    TEST_REQUIRE(map_fill(&map, "k", MAP_KEYS));
    TEST_ASSERT_EQ(map.capacity, (size_t)128);
    TEST_ASSERT(at_home_before_an_empty_slot(&map) != SIZE_MAX);
    TEST_ASSERT(two_entries_to_swap(&map) != SIZE_MAX);
    TEST_ASSERT(first_slot(&map, false) != SIZE_MAX);
    TEST_ASSERT(map.longest >= 1);                    /* for map_longest_short */
    TEST_ASSERT(map.longest < 78);                    /* the bound of 128 slots, for map_spent */
    TEST_ASSERT(map.callers_key);                     /* for map_rekeyed */
    ld_hashmap_destroy(&map);
}

static void test_hashmap_check_traps_on_each_invariant_broken(void) {
    for (size_t i = 0; i < 2; i++) {
        TEST_REQUIRE(make_stretch_map(&stretch_maps[i], stretch_first[i]));
        ld_hashmap_check(&stretch_maps[i]);
    }
    TEST_REQUIRE(stretch_maps[1].entries[STRETCH_SLOTS - 1].key != NULL && stretch_maps[1].entries[0].key != NULL);
    for (map_case = 0; map_case < sizeof map_cases / sizeof map_cases[0]; map_case++)
        expect_broken(map_broken, "ld_hashmap_check", map_cases[map_case].why);
    for (size_t i = 0; i < 2; i++) ld_hashmap_destroy(&stretch_maps[i]);
}

/* ========================================================================
 * ld_bytemap_check
 *
 * The byte map is the hash map's table (src/bytemap.c), so the cases above
 * cover every invariant the two share; these cover what ld_bytemap_check
 * adds, of a key's bytes and length, copied or borrowed, and that a broken
 * invariant of the shared ones names ld_bytemap_check.
 * ======================================================================== */

#define BYTEMAP_KEYS 40
#define MAP_KEY_BYTES_WHY "a count of the keys' copies' bytes that is not the sum of their lengths and NULs"

/* Keys of 9 bytes, "b", a NUL, then the number in 7 digits, which the
 * borrowed map points into; the copied map copies them. */
static char bytemap_key_text[BYTEMAP_KEYS][9];

/* Set the BYTEMAP_KEYS keys, checking the map after each. */
static bool bytemap_fill(ld_bytemap *map) {
    for (uintptr_t i = 0; i < BYTEMAP_KEYS; i++) {
        char digits[8];
        numbered_key(digits, sizeof digits, "", i);
        bytemap_key_text[i][0] = 'b';
        bytemap_key_text[i][1] = '\0';
        lc_bytes_copy(bytemap_key_text[i] + 2, digits, 7);
        if (lc_is_err(ld_bytemap_set(map, bytemap_key_text[i], sizeof bytemap_key_text[i], (void *)(i + 1))))
            return false;
        ld_bytemap_check(map);
    }
    return true;
}

static ld_bytemap *bytemap_pass;

static bool bytemap_check_inside(const void *key, size_t length, void *value, void *user_data) {
    (void)value, (void)user_data;
    ld_bytemap_check(bytemap_pass);
    bool added;
    lc_result_ptr found = ld_bytemap_insert(bytemap_pass, key, length, &added);
    TEST_ASSERT(lc_ptr_is_ok(found) && !added);
    ld_bytemap_check(bytemap_pass);
    return true;
}

/* A byte map of either kind returns through its life: filled, with keys
 * found by insert, reserved for more, removed, shrunk, cleared, destroyed
 * and filled again, and inside a pass. */
static void test_bytemap_check_returns_through_its_life(void) {
    for (unsigned flags = 0; flags <= LD_KEYS_BORROWED; flags++) {
        ld_bytemap map = ld_bytemap_create(flags);
        ld_bytemap_check(&map);
        TEST_REQUIRE_OK(ld_bytemap_reserve(&map, 100));
        ld_bytemap_check(&map);
        TEST_REQUIRE(bytemap_fill(&map));
        TEST_ASSERT_EQ(map.key_bytes, flags == 0 ? (size_t)BYTEMAP_KEYS * 10 : (size_t)0);
        bytemap_pass = &map;
        ld_bytemap_iterate(&map, bytemap_check_inside, NULL);
        for (size_t i = 0; i < BYTEMAP_KEYS; i += 2) {
            TEST_ASSERT(ld_bytemap_remove(&map, bytemap_key_text[i], 9, NULL));
            ld_bytemap_check(&map);
        }
        TEST_REQUIRE_OK(ld_bytemap_shrink(&map));
        ld_bytemap_check(&map);
        ld_bytemap_clear(&map, NULL);
        ld_bytemap_check(&map);
        TEST_REQUIRE(bytemap_fill(&map));
        ld_bytemap_destroy(&map);
        ld_bytemap_check(&map);
        TEST_REQUIRE(bytemap_fill(&map));
        ld_bytemap_destroy(&map);
    }
}

static ld_bytemap broken_bytemap;

/* The first slot that holds an entry; the fill leaves one. */
static ld_bytemap_entry *bytemap_first(ld_bytemap *map) {
    for (size_t i = 0; i < map->capacity; i++)
        if (map->entries[i].key != NULL) return &map->entries[i];
    return &map->entries[0];
}

static void bytemap_key_bytes(ld_bytemap *map)    { map->key_bytes++; }
static void bytemap_length(ld_bytemap *map)       { bytemap_first(map)->length++; }
static void bytemap_length_past(ld_bytemap *map)  { bytemap_first(map)->length = LD_BYTEMAP_KEY_MAX + 1; }
static void bytemap_nul(ld_bytemap *map)          { bytemap_first(map)->key[9] = 'x'; }
static void bytemap_byte(ld_bytemap *map)         { bytemap_first(map)->key[3] ^= 1; }
static void bytemap_made_borrowed(ld_bytemap *map) { map->borrowed = true; }
static void bytemap_made_copied(ld_bytemap *map)  { map->borrowed = false; }
static void bytemap_borrowed_bytes(ld_bytemap *map) { map->key_bytes = 10; }
static void bytemap_capacity_0(ld_bytemap *map)   { map->capacity = 0; }
static void bytemap_clearing(ld_bytemap *map)     { map->clearing = true; }
static void bytemap_callers_byte(ld_bytemap *map) {
    (void)map;
    bytemap_key_text[7][4] ^= 1;   /* the caller broke its promise */
}

static const struct {
    bool borrowed;
    void (*breaks)(ld_bytemap *map);
    const char *why;
} bytemap_cases[] = {
    /* A map of copied keys: the lengths are summed first, so a length
     * broken alone is found before any copy is read past its end. */
    { false, bytemap_key_bytes,     MAP_KEY_BYTES_WHY },
    { false, bytemap_length,        MAP_KEY_BYTES_WHY },
    { false, bytemap_length_past,   "an entry's length past LD_BYTEMAP_KEY_MAX" },
    { false, bytemap_nul,           "an entry's length is not its key's" },
    { false, bytemap_byte,          "an entry's hash is not its key's SipHash-1-3 under the map's key" },
    { false, bytemap_made_borrowed, MAP_KEY_BYTES_WHY },
    /* A map of borrowed keys. */
    { true,  bytemap_borrowed_bytes, MAP_KEY_BYTES_WHY },
    { true,  bytemap_length_past,   "an entry's length past LD_BYTEMAP_KEY_MAX" },
    { true,  bytemap_callers_byte,  "an entry's hash is not its key's SipHash-1-3 under the map's key" },
    { true,  bytemap_made_copied,   MAP_KEY_BYTES_WHY },
    /* The invariants it shares with the hash map, naming it. */
    { false, bytemap_capacity_0,    "a capacity of 0, but a table" },
    { true,  bytemap_clearing,      "ld_bytemap_clear's pass marked, with no pass going on" },
};
static size_t bytemap_case;

static int32_t bytemap_broken(void) {
    broken_bytemap = ld_bytemap_create_keyed(reference_key, bytemap_cases[bytemap_case].borrowed ? LD_KEYS_BORROWED : 0);
    if (!bytemap_fill(&broken_bytemap)) return MISUSE_STEP_SETUP;
    bytemap_cases[bytemap_case].breaks(&broken_bytemap);
    ld_bytemap_check(&broken_bytemap);
    return MISUSE_WENT_ON;
}

/* A copied key with a NUL in it is a byte map's key, which
 * ld_hashmap_check takes for a C string's copy, as hashmap.h says. */
static int32_t bytemap_checked_as_hashmap(void) {
    broken_bytemap = ld_bytemap_create_keyed(reference_key, 0);
    if (!bytemap_fill(&broken_bytemap)) return MISUSE_STEP_SETUP;
    ld_bytemap_check(&broken_bytemap);
    ld_hashmap_check(&broken_bytemap);
    return MISUSE_WENT_ON;
}

static void test_bytemap_check_traps_on_each_invariant_broken(void) {
    for (bytemap_case = 0; bytemap_case < sizeof bytemap_cases / sizeof bytemap_cases[0]; bytemap_case++)
        expect_broken(bytemap_broken, "ld_bytemap_check", bytemap_cases[bytemap_case].why);
    expect_broken(bytemap_checked_as_hashmap, "ld_hashmap_check", "an entry's length is not its key's");
}

/* ========================================================================
 * ld_list_check
 * ======================================================================== */

#define LIST_NODES 6

/* A whole list returns through its life: made, filled from both ends,
 * with nodes removed from the middle and popped from both ends, a node
 * removed that is not linked, emptied, and made again. */
static void test_list_check_returns_through_its_life(void) {
    ld_list list;
    ld_list_node nodes[LIST_NODES] = {0};
    ld_list_init(&list);
    ld_list_check(&list);
    for (size_t i = 0; i < LIST_NODES; i++) {
        if (i % 2 == 0) ld_list_push_back(&list, &nodes[i]);
        else ld_list_push_front(&list, &nodes[i]);
        ld_list_check(&list);
    }
    ld_list_remove(&list, &nodes[2]);
    ld_list_check(&list);
    ld_list_remove(&list, &nodes[2]);                         /* not linked: nothing */
    ld_list_check(&list);
    TEST_ASSERT(ld_list_pop_front(&list) == &nodes[5]);
    ld_list_check(&list);
    TEST_ASSERT(ld_list_pop_back(&list) == &nodes[4]);
    ld_list_check(&list);
    ld_list_push_back(&list, &nodes[2]);
    ld_list_check(&list);

    /* Inserts beside a node, and a splice of a list in, and back out. */
    ld_list other;
    ld_list_init(&other);
    ld_list_node more[4] = {0};
    ld_list_insert_before(&list, &nodes[2], &more[0]);
    ld_list_check(&list);
    ld_list_insert_after(&list, &nodes[2], &more[1]);
    ld_list_check(&list);
    ld_list_push_back(&other, &more[2]);
    ld_list_push_back(&other, &more[3]);
    ld_list_splice(&list, &more[1], &other);
    ld_list_check(&list);
    ld_list_check(&other);
    ld_list_splice(&other, NULL, &list);
    ld_list_check(&list);
    ld_list_check(&other);
    TEST_ASSERT(ld_list_is_empty(&list));
    ld_list_splice(&list, ld_list_front(&list), &other);
    ld_list_check(&list);
    ld_list_check(&other);
    while (ld_list_pop_back(&list) != NULL) ld_list_check(&list);
    TEST_ASSERT(ld_list_is_empty(&list));
    ld_list_check(&list);
    ld_list_push_front(&list, &nodes[0]);
    ld_list_init(&list);
    ld_list_check(&list);
}

/* --- Each invariant broken --- */

static ld_list broken_list, list_copy;
static ld_list_node list_nodes[5], stray_node;

static void list_null_next(ld_list *list) { (void)list; list_nodes[2].next = NULL; }
static void list_count_more(ld_list *list) { list->count++; }
static void list_count_less(ld_list *list) { list->count--; }
static void list_leads_out(ld_list *list)  { (void)list; list_nodes[4].next = &stray_node; }
static void list_back_link(ld_list *list)  { (void)list; list_nodes[3].prev = &list_nodes[1]; }

static const struct {
    void (*breaks)(ld_list *list);
    const char *why;
} list_cases[] = {
    { list_null_next,  "a NULL link: the list was never made, or a link overwritten" },
    { list_count_more, "the walk came back to the head after fewer nodes than the count" },
    { list_count_less, "the walk did not come back to the head after count nodes: "
                       "more nodes than the count, or a link that leads out of the list" },
    { list_leads_out,  "the walk did not come back to the head after count nodes: "
                       "more nodes than the count, or a link that leads out of the list" },
    { list_back_link,  "a node's next node does not link back to it" },
};
static size_t list_case;

static bool list_make(ld_list *list) {
    ld_list_init(list);
    for (size_t i = 0; i < 5; i++) {
        ld_list_node_init(&list_nodes[i]);
        ld_list_push_back(list, &list_nodes[i]);
    }
    ld_list_node_init(&stray_node);
    return ld_list_count(list) == 5;
}

static int32_t list_broken(void) {
    if (!list_make(&broken_list)) return MISUSE_STEP_SETUP;
    ld_list_check(&broken_list);
    list_cases[list_case].breaks(&broken_list);
    ld_list_check(&broken_list);
    return MISUSE_WENT_ON;
}

/* A list never made, all zero: its head's links are NULL. */
static int32_t list_never_made(void) {
    static ld_list zeroed;
    ld_list_check(&zeroed);
    return MISUSE_WENT_ON;
}

/* A copy of a list: its first node links back to the original's head. */
static int32_t list_copied(void) {
    if (!list_make(&broken_list)) return MISUSE_STEP_SETUP;
    list_copy = broken_list;
    ld_list_check(&broken_list);
    ld_list_check(&list_copy);
    return MISUSE_WENT_ON;
}

static void test_list_check_traps_on_each_invariant_broken(void) {
    for (list_case = 0; list_case < sizeof list_cases / sizeof list_cases[0]; list_case++)
        expect_broken(list_broken, "ld_list_check", list_cases[list_case].why);
    expect_broken(list_never_made, "ld_list_check", "a NULL link: the list was never made, or a link overwritten");
    expect_broken(list_copied, "ld_list_check", "a node's next node does not link back to it");
}

/* ========================================================================
 * ld_ringbuf_check
 * ======================================================================== */

/* A whole ring returns through its life: all zero, made, filled, refused
 * when full, drained around its end, cleared, destroyed, made again, and
 * left with no buffer by an init that failed. */
static void test_ringbuf_check_returns_through_its_life(void) {
    static ld_ringbuf ring;
    ld_ringbuf_check(&ring);
    TEST_REQUIRE_OK(ld_ringbuf_init(&ring, sizeof(uint64_t), 8));
    ld_ringbuf_check(&ring);
    for (uint64_t round = 0; round < 5; round++) {
        uint64_t v = round;
        while (lc_is_ok(ld_ringbuf_push(&ring, &v))) ld_ringbuf_check(&ring);
        ld_ringbuf_check(&ring);
        for (int i = 0; i < 5; i++) {
            TEST_ASSERT(ld_ringbuf_pop(&ring, &v));
            ld_ringbuf_check(&ring);
        }
    }
    /* The spans and n at once, round the end of the buffer. */
    for (uint64_t round = 0; round < 5; round++) {
        uint64_t n[5] = { round, round, round, round, round };
        TEST_ASSERT_OK(ld_ringbuf_push_n(&ring, n, 5));
        ld_ringbuf_check(&ring);
        size_t count;
        uint64_t *span = ld_ringbuf_reserve(&ring, &count);
        if (count > 0) span[0] = round;
        ld_ringbuf_commit(&ring, count > 0 ? 1 : 0);
        ld_ringbuf_check(&ring);
        (void)ld_ringbuf_peek_span(&ring, &count);
        ld_ringbuf_release(&ring, count);
        ld_ringbuf_check(&ring);
        TEST_ASSERT_OK(ld_ringbuf_pop_n(&ring, n, 3));
        ld_ringbuf_check(&ring);
    }
    ld_ringbuf_clear(&ring);
    ld_ringbuf_check(&ring);
    ld_ringbuf_destroy(&ring);
    ld_ringbuf_check(&ring);
    ld_ringbuf_destroy(&ring);
    ld_ringbuf_check(&ring);
    TEST_ASSERT_EQ(ld_ringbuf_init(&ring, 0, 8).error, (int32_t)LC_ERR_INVAL);
    ld_ringbuf_check(&ring);
    TEST_ASSERT_EQ(ld_ringbuf_init(&ring, 16, (size_t)1 << 60).error, (int32_t)LC_ERR_NOMEM);
    ld_ringbuf_check(&ring);
    TEST_REQUIRE_OK(ld_ringbuf_init(&ring, 3, 1));
    ld_ringbuf_check(&ring);
    ld_ringbuf_destroy(&ring);
}

/* The producer and the consumer may each check the ring as the other
 * runs, between their own calls: one of the two indices is their own, so
 * to them it never holds more than its capacity, nor than its limit. */
#define CHECKED_ELEMENTS 200000
static ld_ringbuf checked_ring;

static int32_t checking_producer(void *arg) {
    (void)arg;
    for (uint32_t i = 0; i < CHECKED_ELEMENTS; i++) {
        while (lc_is_err(ld_ringbuf_push(&checked_ring, &i))) ld_ringbuf_check(&checked_ring);
        ld_ringbuf_check(&checked_ring);
    }
    return 0;
}

static void check_from_the_producer_and_the_consumer(ld_limits limits) {
    TEST_REQUIRE_OK(ld_ringbuf_init_with(&checked_ring, sizeof(uint32_t), 16, lc_allocator_heap(), limits));
    lc_thread producer;
    TEST_REQUIRE_OK(lc_thread_create(&producer, checking_producer, NULL));
    uint32_t want = 0, wrong = 0;
    while (want < CHECKED_ELEMENTS) {
        uint32_t v;
        if (ld_ringbuf_pop(&checked_ring, &v)) {
            wrong += v != want;
            want++;
        }
        ld_ringbuf_check(&checked_ring);
    }
    lc_thread_join(&producer);
    TEST_ASSERT_EQ(wrong, (uint32_t)0);
    ld_ringbuf_check(&checked_ring);
    ld_ringbuf_destroy(&checked_ring);
}

static void test_ringbuf_check_from_the_producer_and_the_consumer(void) {
    check_from_the_producer_and_the_consumer(LD_LIMITS_NONE);
}

/* So too with a limit on the count below the capacity: to either of them,
 * the ring never holds more than the limit. */
static void test_ringbuf_check_from_both_under_a_limit(void) {
    check_from_the_producer_and_the_consumer((ld_limits){ .max_count = 5, .max_bytes = LD_NO_LIMIT });
}

/* --- Each invariant broken --- */

static ld_ringbuf broken_ring;

static void ring_capacity(ld_ringbuf *ring)     { ring->capacity = 8; }
static void ring_allocator(ld_ringbuf *ring)    { ring->allocator = lc_allocator_pages(); }
static void ring_allocator_0(ld_ringbuf *ring)  { ring->allocator = (lc_allocator){ .kind = 0, .context = NULL }; }
static void ring_tail(ld_ringbuf *ring)         { atomic_store(&ring->tail, 1); }
static void ring_size_0(ld_ringbuf *ring)       { ring->element_size = 0; }
static void ring_capacity_6(ld_ringbuf *ring)   { ring->capacity = 6; }
static void ring_mask(ld_ringbuf *ring)         { ring->mask = 3; }
static void ring_size_too_big(ld_ringbuf *ring) { ring->element_size = SIZE_MAX / 4; }
static void ring_overfull(ld_ringbuf *ring)     { atomic_store(&ring->tail, atomic_load(&ring->head) + 9); }
static void ring_head_past(ld_ringbuf *ring)    { atomic_store(&ring->head, atomic_load(&ring->tail) + 1); }
static void ring_limits(ld_ringbuf *ring)       { ring->max_bytes = LD_NO_LIMIT; }
static void ring_max_count_0(ld_ringbuf *ring)  { ring->max_count = 0; }
static void ring_max_count_9(ld_ringbuf *ring)  { ring->max_count = 9; }
static void ring_max_bytes(ld_ringbuf *ring)    { ring->max_bytes = 8 * sizeof(uint64_t) - 1; }
static void ring_over_count(ld_ringbuf *ring)   { ring->max_count = 2; }

static const struct {
    bool none;                       /* breaks a ring with no buffer */
    void (*breaks)(ld_ringbuf *ring);
    const char *why;
} ring_cases[] = {
    { true,  ring_capacity,     "no buffer, but an element size, a capacity or a mask other than 0" },
    { true,  ring_limits,       "no buffer, but a limit other than 0" },
    { true,  ring_allocator,    "no buffer, but an allocator other than 0" },
    { true,  ring_tail,         "no buffer, but a head or a tail other than 0" },
    { false, ring_allocator_0,  ALLOCATOR_NOT_LIGHTCS },
    { false, ring_size_0,       "a buffer, for elements of size 0" },
    { false, ring_capacity_6,   "a capacity that is not a power of 2" },
    { false, ring_mask,         "a mask that is not the capacity less 1" },
    { false, ring_size_too_big, "a capacity whose size in bytes, times the element size, does not fit in a size_t" },
    { false, ring_overfull,     "more elements than the capacity, or a head past the tail" },
    { false, ring_head_past,    "more elements than the capacity, or a head past the tail" },
    { false, ring_max_count_0,  "a limit on the count, max_count, of 0 or above the capacity" },
    { false, ring_max_count_9,  "a limit on the count, max_count, of 0 or above the capacity" },
    { false, ring_max_bytes,    "a buffer whose size in bytes is above the limit, max_bytes" },
    { false, ring_over_count,   "more elements than the limit on the count, max_count" },
};
static size_t ring_case;

/* A ring of capacity 8 holding 3 elements, or one with no buffer. */
static int32_t ring_broken(void) {
    if (ring_cases[ring_case].none) {
        ld_ringbuf_destroy(&broken_ring);
    } else {
        if (lc_is_err(ld_ringbuf_init(&broken_ring, sizeof(uint64_t), 8))) return MISUSE_STEP_SETUP;
        for (uint64_t v = 0; v < 3; v++)
            if (lc_is_err(ld_ringbuf_push(&broken_ring, &v))) return MISUSE_STEP_SETUP;
    }
    ld_ringbuf_check(&broken_ring);
    ring_cases[ring_case].breaks(&broken_ring);
    ld_ringbuf_check(&broken_ring);
    return MISUSE_WENT_ON;
}

static void test_ringbuf_check_traps_on_each_invariant_broken(void) {
    for (ring_case = 0; ring_case < sizeof ring_cases / sizeof ring_cases[0]; ring_case++)
        expect_broken(ring_broken, "ld_ringbuf_check", ring_cases[ring_case].why);
}

/* ========================================================================
 * ld_bytes_check
 * ======================================================================== */

/* A whole buffer returns through its life: made, appended to, reserved in
 * and committed, consumed, moved to the front, grown, shrunk, refused at
 * its limits, cleared, destroyed and made again. */
static void test_bytes_check_returns_through_its_life(void) {
    ld_bytes b = ld_bytes_create_with(lc_allocator_heap(), (ld_limits){ .max_count = 3000, .max_bytes = 8192 });
    ld_bytes_check(&b);
    uint8_t chunk[97];
    for (size_t i = 0; i < sizeof chunk; i++) chunk[i] = (uint8_t)(i + 1);
    for (int round = 0; round < 200; round++) {
        if (lc_is_ok(ld_bytes_append(&b, chunk, 1 + (size_t)round % sizeof chunk))) ld_bytes_check(&b);
        ld_bytes_check(&b);
        size_t room = 0;
        lc_result_ptr r = ld_bytes_reserve(&b, (size_t)round % 50, &room);
        ld_bytes_check(&b);
        if (lc_ptr_is_ok(r)) {
            lc_bytes_fill(r.value, 'r', room);
            ld_bytes_check(&b);   /* the NUL's byte is the program's while the reserve goes on */
            ld_bytes_commit(&b, room / 2);
            ld_bytes_check(&b);
        }
        (void)ld_bytes_consume(&b, ld_bytes_count(&b) / 3 + (size_t)round % 5);
        ld_bytes_check(&b);
        if (round % 40 == 39) {
            TEST_REQUIRE_OK(ld_bytes_shrink(&b));
            ld_bytes_check(&b);
        }
    }
    TEST_ASSERT_EQ(ld_bytes_append(&b, chunk, 0).error, 0);
    TEST_ASSERT_EQ(ld_bytes_consume(&b, SIZE_MAX).error, (int32_t)LC_ERR_INVAL);
    ld_bytes_check(&b);
    ld_bytes_clear(&b);
    ld_bytes_check(&b);
    TEST_REQUIRE_OK(ld_bytes_shrink(&b));
    ld_bytes_check(&b);
    TEST_REQUIRE_OK(ld_bytes_append(&b, chunk, 10));
    ld_bytes_destroy(&b);
    ld_bytes_check(&b);
    ld_bytes_destroy(&b);
    ld_bytes_check(&b);

    ld_bytes zero = ld_bytes_create_with(lc_allocator_heap(), (ld_limits){ .max_count = LD_NO_LIMIT, .max_bytes = 0 });
    ld_bytes_check(&zero);
    TEST_ASSERT_EQ(ld_bytes_append(&zero, chunk, 1).error, (int32_t)LC_ERR_INVAL);
    ld_bytes_check(&zero);
}

/* A buffer of 10 readable bytes, 2 of them consumed, in a block of 64,
 * whole; or one with no block. */
static ld_bytes broken_bytes;

static bool bytes_make(ld_bytes *b, bool none) {
    *b = ld_bytes_create();
    if (none) return true;
    if (lc_is_err(ld_bytes_append(b, "0123456789", 10))) return false;
    return lc_is_ok(ld_bytes_consume(b, 2));
}

static void bytes_allocator_0(ld_bytes *b)    { b->allocator = (lc_allocator){ .kind = 0, .context = NULL }; }
static void bytes_capacity(ld_bytes *b)       { b->capacity = 64; }
static void bytes_start(ld_bytes *b)          { b->start = 1; }
static void bytes_reserved(ld_bytes *b)       { b->reserved = 1; }
static void bytes_drop_block(ld_bytes *b)     { b->data = NULL; }
static void bytes_capacity_0(ld_bytes *b)     { b->capacity = 0; }
static void bytes_start_past(ld_bytes *b)     { b->start = b->end + 1; }
static void bytes_end_at_capacity(ld_bytes *b) { b->end = b->capacity; }
static void bytes_reserved_all(ld_bytes *b)   { b->reserved = b->capacity - b->end; }
static void bytes_max_bytes(ld_bytes *b)      { b->max_bytes = b->capacity - 1; }
static void bytes_max_count(ld_bytes *b)      { b->max_count = b->end - b->start - 1; }
static void bytes_reserved_past_count(ld_bytes *b) {
    b->max_count = b->end - b->start + 1;
    b->reserved = 2;
    b->data[b->end] = 0;
}
static void bytes_empty_not_at_front(ld_bytes *b) { b->start = b->end; }
static void bytes_no_nul(ld_bytes *b)         { b->data[b->end] = 'x'; }

static const struct {
    bool none;                      /* breaks a buffer with no block */
    void (*breaks)(ld_bytes *b);
    const char *why;
} bytes_cases[] = {
    { false, bytes_allocator_0,         ALLOCATOR_NOT_LIGHTCS },
    { true,  bytes_allocator_0,         ALLOCATOR_NOT_LIGHTCS },
    { true,  bytes_capacity,            "no block, but a capacity" },
    { false, bytes_drop_block,          "no block, but a capacity" },
    { true,  bytes_start,               "no block, but readable bytes, a start or a reserve" },
    { true,  bytes_reserved,            "no block, but readable bytes, a start or a reserve" },
    { false, bytes_capacity_0,          "a block, but a capacity of 0" },
    { false, bytes_start_past,          "a first readable byte past the end of them" },
    { false, bytes_end_at_capacity,     "an end that leaves no room in the block for the NUL" },
    { false, bytes_reserved_all,        "a reserve whose room runs past the block, or into the byte its NUL needs" },
    { false, bytes_max_bytes,           "a block whose size in bytes is above the limit, max_bytes" },
    { false, bytes_max_count,           "more readable bytes than the limit, max_count" },
    { false, bytes_reserved_past_count, "readable bytes and a reserve's room more than the limit, max_count" },
    { false, bytes_empty_not_at_front,  "an empty buffer that does not start at the front of its block" },
    { false, bytes_no_nul,              "no NUL after the readable bytes" },
};
static size_t bytes_case;

static int32_t bytes_broken(void) {
    if (!bytes_make(&broken_bytes, bytes_cases[bytes_case].none)) return MISUSE_STEP_SETUP;
    ld_bytes_check(&broken_bytes);
    bytes_cases[bytes_case].breaks(&broken_bytes);
    ld_bytes_check(&broken_bytes);
    return MISUSE_WENT_ON;
}

static void test_bytes_check_traps_on_each_invariant_broken(void) {
    for (bytes_case = 0; bytes_case < sizeof bytes_cases / sizeof bytes_cases[0]; bytes_case++)
        expect_broken(bytes_broken, "ld_bytes_check", bytes_cases[bytes_case].why);
}

/* ========================================================================
 * LD_PARANOID
 *
 * Each function that may change a structure is called on one broken
 * before the call in a way the call does not mend and does not trip on:
 * with LD_PARANOID it checks the structure as it returns, and stops the
 * program as the checker does, or, in the ring's push, pop, clear,
 * commit, release, push_n and pop_n, with __builtin_trap(); without
 * LD_PARANOID it returns. The calls that
 * write every field, ld_array_destroy, ld_list_init, ld_ringbuf_init and
 * ld_ringbuf_destroy, mend any break, so a break cannot show their check.
 * ======================================================================== */

/* --- The array: an element size of 0 with a buffer --- */

static ld_array paranoid_array;
static uint32_t paranoid_element = 9;

static void array_call_push(void)    { (void)ld_array_push(&paranoid_array, &paranoid_element); }
static void array_call_insert(void)  { (void)ld_array_insert(&paranoid_array, 0, &paranoid_element); }
static void array_call_reserve(void) { (void)ld_array_reserve(&paranoid_array, 100); }
static void array_call_pop(void)     { (void)ld_array_pop(&paranoid_array, &paranoid_element); }
static void array_call_remove(void)  { (void)ld_array_remove(&paranoid_array, 0); }
static void array_call_clear(void)   { ld_array_clear(&paranoid_array); }
static void array_call_append(void)  { (void)ld_array_append(&paranoid_array, &paranoid_element, 1); }
static void array_call_insert_range(void) { (void)ld_array_insert_range(&paranoid_array, 0, &paranoid_element, 1); }
static void array_call_remove_range(void) { (void)ld_array_remove_range(&paranoid_array, 0, 1); }
static void array_call_swap_remove(void)  { (void)ld_array_swap_remove(&paranoid_array, 0); }
static void array_call_set_limits(void)   { (void)ld_array_set_limits(&paranoid_array, LD_LIMITS_NONE); }
/* A full array, which shrink leaves as it is, as it would size a block of
 * 0 bytes for elements of size 0. */
static void array_call_shrink(void) {
    paranoid_array.count = paranoid_array.capacity;
    (void)ld_array_shrink(&paranoid_array);
}

static const struct {
    void (*call)(void);
    const char *name;
} array_calls[] = {
    { array_call_push, "ld_array_push" },       { array_call_insert, "ld_array_insert" },
    { array_call_reserve, "ld_array_reserve" }, { array_call_pop, "ld_array_pop" },
    { array_call_remove, "ld_array_remove" },   { array_call_clear, "ld_array_clear" },
    { array_call_append, "ld_array_append" },   { array_call_insert_range, "ld_array_insert_range" },
    { array_call_remove_range, "ld_array_remove_range" },
    { array_call_swap_remove, "ld_array_swap_remove" }, { array_call_shrink, "ld_array_shrink" },
    { array_call_set_limits, "ld_array_set_limits" },
};
static size_t array_call;

static int32_t array_call_on_broken(void) {
    if (!array_make(&paranoid_array)) return MISUSE_STEP_SETUP;
    paranoid_array.element_size = 0;
    array_calls[array_call].call();
    return MISUSE_WENT_ON;
}

static void test_paranoid_array(void) {
    for (array_call = 0; array_call < sizeof array_calls / sizeof array_calls[0]; array_call++) {
        if (PARANOID) expect_broken(array_call_on_broken, "ld_array_check", "a buffer, for elements of size 0");
        else expect_went_on(array_call_on_broken, array_calls[array_call].name);
    }
}

/* --- The map: an entry's length wrong; clear and destroy, which empty
 * every slot, a map with a table and no key, or the mark of clear's pass
 * with no pass --- */

static bool give_nothing(const char *key, void *value, void *user_data) {
    (void)key, (void)value, (void)user_data;
    return false;
}

static char paranoid_key[16];

static void map_call_overwrite(void) { (void)ld_hashmap_set(&broken_map, numbered_key(paranoid_key, 16, "k", 1), NULL); }
static void map_call_set(void)       { (void)ld_hashmap_set(&broken_map, "new", NULL); }
static void map_call_remove(void)    { (void)ld_hashmap_remove(&broken_map, numbered_key(paranoid_key, 16, "k", 1), NULL); }
static void map_call_iterate(void)   { ld_hashmap_iterate(&broken_map, give_nothing, NULL); }
static void map_call_remove_if(void) { (void)ld_hashmap_remove_if(&broken_map, give_nothing, NULL); }
static void map_call_clear(void)     { ld_hashmap_clear(&broken_map, NULL); }
static void map_call_destroy(void)   { ld_hashmap_destroy(&broken_map); }
static void map_call_shrink(void)    { (void)ld_hashmap_shrink(&broken_map); }
static void map_call_set_limits(void) { (void)ld_hashmap_set_limits(&broken_map, LD_LIMITS_NONE); }
static void map_call_next(void) {
    ld_hashmap_cursor cursor = {};
    const char *key;
    (void)ld_hashmap_next(&broken_map, &cursor, &key, NULL);
}
static void map_call_stop(void) {
    ld_hashmap_cursor cursor = {};
    ld_hashmap_stop(&broken_map, &cursor);
}

/* Breaks the length of the entry of "k000000", which none of the calls
 * above reads. */
static void map_length_of_k0(ld_hashmap *map) {
    for (size_t i = 0; i < map->capacity; i++)
        if (map->entries[i].key != NULL && lc_string_length(map->entries[i].key) == 7 &&
            lc_bytes_compare(map->entries[i].key, "k000000", 7) == 0) map->entries[i].length = 3;
}

static const struct {
    void (*call)(void);
    const char *name;
    void (*breaks)(ld_hashmap *map);
    const char *why;
} map_calls[] = {
    { map_call_overwrite, "ld_hashmap_set",       map_length_of_k0, "an entry's length is not its key's" },
    { map_call_set,       "ld_hashmap_set",       map_length_of_k0, "an entry's length is not its key's" },
    { map_call_remove,    "ld_hashmap_remove",    map_length_of_k0, "an entry's length is not its key's" },
    { map_call_iterate,   "ld_hashmap_iterate",   map_length_of_k0, "an entry's length is not its key's" },
    { map_call_remove_if, "ld_hashmap_remove_if", map_length_of_k0, "an entry's length is not its key's" },
    { map_call_clear,     "ld_hashmap_clear",     map_unkeyed,      "a table, but no key" },
    { map_call_destroy,   "ld_hashmap_destroy",   map_clearing,     "ld_hashmap_clear's pass marked, with no pass going on" },
    { map_call_shrink,    "ld_hashmap_shrink",    map_length_of_k0, "an entry's length is not its key's" },
    { map_call_next,      "ld_hashmap_next",      map_length_of_k0, "an entry's length is not its key's" },
    { map_call_stop,      "ld_hashmap_stop",      map_length_of_k0, "an entry's length is not its key's" },
    { map_call_set_limits, "ld_hashmap_set_limits", map_length_of_k0, "an entry's length is not its key's" },
};
static size_t map_call;

static int32_t map_call_on_broken(void) {
    broken_map = ld_hashmap_create_keyed(reference_key);
    if (!map_fill(&broken_map, "k", 20)) return MISUSE_STEP_SETUP;
    map_calls[map_call].breaks(&broken_map);
    map_calls[map_call].call();
    return MISUSE_WENT_ON;
}

static void test_paranoid_hashmap(void) {
    for (map_call = 0; map_call < sizeof map_calls / sizeof map_calls[0]; map_call++) {
        if (PARANOID) expect_broken(map_call_on_broken, "ld_hashmap_check", map_calls[map_call].why);
        else expect_went_on(map_call_on_broken, map_calls[map_call].name);
    }
}

/* --- The byte map: the count of its keys' bytes one more than their sum;
 * clear and destroy, which set it to 0, as the hash map's above --- */

static bool give_no_bytes(const void *key, size_t length, void *value, void *user_data) {
    (void)key, (void)length, (void)value, (void)user_data;
    return false;
}

static void bytemap_call_overwrite(void) { (void)ld_bytemap_set(&broken_bytemap, bytemap_key_text[1], 9, NULL); }
static void bytemap_call_set(void)       { (void)ld_bytemap_set(&broken_bytemap, "n\0w", 3, NULL); }
static void bytemap_call_insert(void) {
    bool added;
    (void)ld_bytemap_insert(&broken_bytemap, bytemap_key_text[1], 9, &added);
}
static void bytemap_call_remove(void)    { (void)ld_bytemap_remove(&broken_bytemap, bytemap_key_text[1], 9, NULL); }
static void bytemap_call_reserve(void)   { (void)ld_bytemap_reserve(&broken_bytemap, 1000); }
static void bytemap_call_iterate(void)   { ld_bytemap_iterate(&broken_bytemap, give_no_bytes, NULL); }
static void bytemap_call_remove_if(void) { (void)ld_bytemap_remove_if(&broken_bytemap, give_no_bytes, NULL); }
static void bytemap_call_clear(void)     { ld_bytemap_clear(&broken_bytemap, NULL); }
static void bytemap_call_destroy(void)   { ld_bytemap_destroy(&broken_bytemap); }
static void bytemap_call_shrink(void)    { (void)ld_bytemap_shrink(&broken_bytemap); }
static void bytemap_call_set_limits(void) { (void)ld_bytemap_set_limits(&broken_bytemap, LD_LIMITS_NONE); }
static void bytemap_call_next(void) {
    ld_bytemap_cursor cursor = {};
    const void *key;
    size_t length;
    (void)ld_bytemap_next(&broken_bytemap, &cursor, &key, &length, NULL);
}
static void bytemap_call_stop(void) {
    ld_bytemap_cursor cursor = {};
    ld_bytemap_stop(&broken_bytemap, &cursor);
}
static void bytemap_unkeyed(ld_bytemap *map) { map->keyed = false; }

static const struct {
    void (*call)(void);
    const char *name;
    void (*breaks)(ld_bytemap *map);
    const char *why;
} bytemap_calls[] = {
    { bytemap_call_overwrite,  "ld_bytemap_set",        bytemap_key_bytes, MAP_KEY_BYTES_WHY },
    { bytemap_call_set,        "ld_bytemap_set",        bytemap_key_bytes, MAP_KEY_BYTES_WHY },
    { bytemap_call_insert,     "ld_bytemap_insert",     bytemap_key_bytes, MAP_KEY_BYTES_WHY },
    { bytemap_call_remove,     "ld_bytemap_remove",     bytemap_key_bytes, MAP_KEY_BYTES_WHY },
    { bytemap_call_reserve,    "ld_bytemap_reserve",    bytemap_key_bytes, MAP_KEY_BYTES_WHY },
    { bytemap_call_iterate,    "ld_bytemap_iterate",    bytemap_key_bytes, MAP_KEY_BYTES_WHY },
    { bytemap_call_remove_if,  "ld_bytemap_remove_if",  bytemap_key_bytes, MAP_KEY_BYTES_WHY },
    { bytemap_call_clear,      "ld_bytemap_clear",      bytemap_unkeyed,   "a table, but no key" },
    { bytemap_call_destroy,    "ld_bytemap_destroy",    bytemap_clearing,  "ld_bytemap_clear's pass marked, with no pass going on" },
    { bytemap_call_shrink,     "ld_bytemap_shrink",     bytemap_key_bytes, MAP_KEY_BYTES_WHY },
    { bytemap_call_next,       "ld_bytemap_next",       bytemap_key_bytes, MAP_KEY_BYTES_WHY },
    { bytemap_call_stop,       "ld_bytemap_stop",       bytemap_key_bytes, MAP_KEY_BYTES_WHY },
    { bytemap_call_set_limits, "ld_bytemap_set_limits", bytemap_key_bytes, MAP_KEY_BYTES_WHY },
};
static size_t bytemap_call;

static int32_t bytemap_call_on_broken(void) {
    broken_bytemap = ld_bytemap_create_keyed(reference_key, 0);
    if (!bytemap_fill(&broken_bytemap)) return MISUSE_STEP_SETUP;
    bytemap_calls[bytemap_call].breaks(&broken_bytemap);
    bytemap_calls[bytemap_call].call();
    return MISUSE_WENT_ON;
}

static void test_paranoid_bytemap(void) {
    for (bytemap_call = 0; bytemap_call < sizeof bytemap_calls / sizeof bytemap_calls[0]; bytemap_call++) {
        if (PARANOID) expect_broken(bytemap_call_on_broken, "ld_bytemap_check", bytemap_calls[bytemap_call].why);
        else expect_went_on(bytemap_call_on_broken, bytemap_calls[bytemap_call].name);
    }
}

/* --- The list: a count one above its nodes --- */

static ld_list_node paranoid_node;

static void list_call_push_front(void) { ld_list_push_front(&broken_list, &paranoid_node); }
static void list_call_push_back(void)  { ld_list_push_back(&broken_list, &paranoid_node); }
static void list_call_remove(void)     { ld_list_remove(&broken_list, &list_nodes[2]); }
static void list_call_pop_front(void)  { (void)ld_list_pop_front(&broken_list); }
static void list_call_pop_back(void)   { (void)ld_list_pop_back(&broken_list); }
static void list_call_insert_before(void) { ld_list_insert_before(&broken_list, &list_nodes[2], &paranoid_node); }
static void list_call_insert_after(void)  { ld_list_insert_after(&broken_list, &list_nodes[2], &paranoid_node); }
static ld_list paranoid_other;
static void list_call_splice(void) {
    ld_list_init(&paranoid_other);
    ld_list_push_back(&paranoid_other, &paranoid_node);
    ld_list_splice(&broken_list, &list_nodes[2], &paranoid_other);
}

static const struct {
    void (*call)(void);
    const char *name;
} list_calls[] = {
    { list_call_push_front, "ld_list_push_front" }, { list_call_push_back, "ld_list_push_back" },
    { list_call_remove, "ld_list_remove" },         { list_call_pop_front, "ld_list_pop_front" },
    { list_call_pop_back, "ld_list_pop_back" },
    { list_call_insert_before, "ld_list_insert_before" }, { list_call_insert_after, "ld_list_insert_after" },
    { list_call_splice, "ld_list_splice" },
};
static size_t list_call;

static int32_t list_call_on_broken(void) {
    if (!list_make(&broken_list)) return MISUSE_STEP_SETUP;
    ld_list_node_init(&paranoid_node);
    broken_list.count++;
    list_calls[list_call].call();
    return MISUSE_WENT_ON;
}

static void test_paranoid_list(void) {
    for (list_call = 0; list_call < sizeof list_calls / sizeof list_calls[0]; list_call++) {
        if (PARANOID) {
            expect_broken(list_call_on_broken, "ld_list_check",
                          "the walk came back to the head after fewer nodes than the count");
        } else {
            expect_went_on(list_call_on_broken, list_calls[list_call].name);
        }
    }
}

/* --- The ring: a capacity of 16 with a mask, and a buffer, of 8. Push,
 * pop, clear, commit, release, push_n and pop_n make no system call, so
 * with LD_PARANOID their check is __builtin_trap(), which writes
 * nothing --- */

static void ring_call_push(void)  { uint64_t v = 1; (void)ld_ringbuf_push(&broken_ring, &v); }
static void ring_call_pop(void)   { uint64_t v; (void)ld_ringbuf_pop(&broken_ring, &v); }
static void ring_call_clear(void) { ld_ringbuf_clear(&broken_ring); }
static void ring_call_commit(void)  { ld_ringbuf_commit(&broken_ring, 0); }
static void ring_call_release(void) { ld_ringbuf_release(&broken_ring, 0); }
static void ring_call_push_n(void)  { uint64_t v = 1; (void)ld_ringbuf_push_n(&broken_ring, &v, 1); }
static void ring_call_pop_n(void)   { uint64_t v; (void)ld_ringbuf_pop_n(&broken_ring, &v, 1); }

static const struct {
    void (*call)(void);
    const char *name;
} ring_calls[] = {
    { ring_call_push, "ld_ringbuf_push" }, { ring_call_pop, "ld_ringbuf_pop" }, { ring_call_clear, "ld_ringbuf_clear" },
    { ring_call_commit, "ld_ringbuf_commit" }, { ring_call_release, "ld_ringbuf_release" },
    { ring_call_push_n, "ld_ringbuf_push_n" }, { ring_call_pop_n, "ld_ringbuf_pop_n" },
};
static size_t ring_call;

static int32_t ring_call_on_broken(void) {
    if (lc_is_err(ld_ringbuf_init(&broken_ring, sizeof(uint64_t), 8))) return MISUSE_STEP_SETUP;
    uint64_t v = 7;
    if (lc_is_err(ld_ringbuf_push(&broken_ring, &v))) return MISUSE_STEP_SETUP;
    broken_ring.capacity = 16;
    ring_calls[ring_call].call();
    return MISUSE_WENT_ON;
}

static void test_paranoid_ringbuf(void) {
    for (ring_call = 0; ring_call < sizeof ring_calls / sizeof ring_calls[0]; ring_call++) {
        if (PARANOID) misuse_expect_trap(ring_call_on_broken, ring_calls[ring_call].name);
        else expect_went_on(ring_call_on_broken, ring_calls[ring_call].name);
    }
}

/* --- The bytes: a block above max_bytes, which append, reserve, commit,
 * consume and clear neither grow nor mend. shrink would give the block
 * back below the limit, set_limits would write new limits and destroy
 * would free the block, so each of those is called on a buffer with no
 * block and an allocator of no kind, which none of them reaches and none
 * writes --- */

static void bytes_call_append(void)     { (void)ld_bytes_append(&broken_bytes, "ab", 2); }
static void bytes_call_reserve(void)    { (void)ld_bytes_reserve(&broken_bytes, 4, NULL); }
static void bytes_call_commit(void)     { ld_bytes_commit(&broken_bytes, 0); }
static void bytes_call_consume(void)    { (void)ld_bytes_consume(&broken_bytes, 1); }
static void bytes_call_clear(void)      { ld_bytes_clear(&broken_bytes); }
static void bytes_call_shrink(void)     { (void)ld_bytes_shrink(&broken_bytes); }
static void bytes_call_set_limits(void) { (void)ld_bytes_set_limits(&broken_bytes, LD_LIMITS_NONE); }
static void bytes_call_destroy(void)    { ld_bytes_destroy(&broken_bytes); }

static const struct {
    void (*call)(void);
    const char *name;
    bool none;                      /* on a buffer with no block, with an allocator of no kind */
} bytes_calls[] = {
    { bytes_call_append, "ld_bytes_append", false },   { bytes_call_reserve, "ld_bytes_reserve", false },
    { bytes_call_commit, "ld_bytes_commit", false },   { bytes_call_consume, "ld_bytes_consume", false },
    { bytes_call_clear, "ld_bytes_clear", false },     { bytes_call_shrink, "ld_bytes_shrink", true },
    { bytes_call_set_limits, "ld_bytes_set_limits", true }, { bytes_call_destroy, "ld_bytes_destroy", true },
};
static size_t bytes_call;

/* A block of 64 bytes (a page over pages) holding 8, with a max_bytes of
 * 32 below it, or the allocator of no kind on a buffer with no block. */
static int32_t bytes_call_on_broken(void) {
    if (!bytes_make(&broken_bytes, bytes_calls[bytes_call].none)) return MISUSE_STEP_SETUP;
    if (bytes_calls[bytes_call].none) broken_bytes.allocator = (lc_allocator){ .kind = 0, .context = NULL };
    else broken_bytes.max_bytes = 32;
    bytes_calls[bytes_call].call();
    return MISUSE_WENT_ON;
}

static void test_paranoid_bytes(void) {
    for (bytes_call = 0; bytes_call < sizeof bytes_calls / sizeof bytes_calls[0]; bytes_call++) {
        if (PARANOID) {
            expect_broken(bytes_call_on_broken, "ld_bytes_check",
                          bytes_calls[bytes_call].none ? ALLOCATOR_NOT_LIGHTCS
                                                       : "a block whose size in bytes is above the limit, max_bytes");
        } else {
            expect_went_on(bytes_call_on_broken, bytes_calls[bytes_call].name);
        }
    }
}

int main(int argc, char **argv, char **envp) {
    (void)envp;
    test_init(argc, argv);

    TEST_RUN(test_array_check_returns_through_its_life);
    TEST_RUN(test_array_check_traps_on_each_invariant_broken);

    TEST_RUN(test_hashmap_check_returns_through_its_life);
    TEST_RUN(test_hashmap_check_cases_find_their_slots);
    TEST_RUN(test_hashmap_check_traps_on_each_invariant_broken);
    TEST_RUN(test_bytemap_check_returns_through_its_life);
    TEST_RUN(test_bytemap_check_traps_on_each_invariant_broken);

    TEST_RUN(test_list_check_returns_through_its_life);
    TEST_RUN(test_list_check_traps_on_each_invariant_broken);

    TEST_RUN(test_ringbuf_check_returns_through_its_life);
    TEST_RUN(test_ringbuf_check_from_the_producer_and_the_consumer);
    TEST_RUN(test_ringbuf_check_from_both_under_a_limit);
    TEST_RUN(test_ringbuf_check_traps_on_each_invariant_broken);

    TEST_RUN(test_bytes_check_returns_through_its_life);
    TEST_RUN(test_bytes_check_traps_on_each_invariant_broken);

    TEST_RUN(test_paranoid_array);
    TEST_RUN(test_paranoid_hashmap);
    TEST_RUN(test_paranoid_bytemap);
    TEST_RUN(test_paranoid_list);
    TEST_RUN(test_paranoid_ringbuf);
    TEST_RUN(test_paranoid_bytes);

    return test_main();
}
