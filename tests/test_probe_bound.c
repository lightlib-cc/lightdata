/*
 * test_probe_bound.c — the hash map's probe bound and shift bound, and
 * the rekey they call for (<lightdata/hashmap.h>, "The probe bound, and
 * the shift bound").
 *
 * A map keeps the longest distance of its entries past their home slots.
 * When a set of a new key takes it past the probe bound, or leaves a
 * stretch, entries in consecutive slots each past its home slot, longer
 * than the shift bound, a map of ld_hashmap_create takes a new key and
 * moves every entry under it, once for each table; a map of
 * ld_hashmap_create_keyed only counts it. These check that random keys
 * stay far below both bounds; that the longest distance is kept as the map
 * says; and, with a hash that piles keys up or lays them out along a run,
 * that a map whose key is known rekeys and its keys spread out, that it
 * rekeys once for each table and no more, that it never replaces a
 * caller's key, that a rekey that cannot have its table or its key is
 * skipped without failing the set, that the key it replaces is wiped, and
 * that the map stays whole and finds every key through all of it; and
 * that a rekey is not refused by a limit the map holds just at; and that
 * a byte map's table made by ld_bytemap_reserve rekeys as any other, the
 * one table a set after the reserve may allocate, as
 * <lightdata/bytemap.h> says ("Reserve").
 *
 * The weak hash, and the rest. This program, and no other, is linked with
 * the linker's --wrap for five functions the map calls, which configure
 * gives its link alone; the library is built as it always is. They are
 * ld_siphash13, so a test can make the map's hash pile keys up;
 * lc_random_bytes, so a test can give a map a key it knows, as one who
 * learned the map's key would know it, or refuse it, as a seccomp filter
 * can; lc_heap_allocate_zeroed and lc_heap_free, from which the map's
 * tables come, so a test can refuse a rekey's table and count the tables;
 * and ld_wipe, so a test can see which bytes the map wipes. Each wrapper
 * calls the real function unless the test that runs says otherwise, and
 * each test runs in a process of its own, so what one sets ends with it.
 */

#include "test.h"
#include "../src/internal.h"
#include <lightc/format.h>
#include <lightc/heap.h>
#include <lightc/random.h>
#include <lightc/string.h>
#include <lightdata/bytemap.h>
#include <lightdata/hashmap.h>

/* ========================================================================
 * The wrappers
 * ======================================================================== */

uint64_t      __real_ld_siphash13(const uint8_t key[16], const void *data, size_t length);
lc_result     __real_lc_random_bytes(void *buf, size_t len);
lc_result_ptr __real_lc_heap_allocate_zeroed(size_t size);
void          __real_lc_heap_free(void *ptr);
void          __real_ld_wipe(void *buffer, size_t length);

uint64_t      __wrap_ld_siphash13(const uint8_t key[16], const void *data, size_t length);
lc_result     __wrap_lc_random_bytes(void *buf, size_t len);
lc_result_ptr __wrap_lc_heap_allocate_zeroed(size_t size);
void          __wrap_lc_heap_free(void *ptr);
void          __wrap_ld_wipe(void *buffer, size_t length);

static bool same_key(const uint8_t *a, const uint8_t *b) {
    uint8_t differ = 0;
    for (size_t i = 0; i < 16; i++) differ |= a[i] ^ b[i];
    return differ == 0;
}

/* --- The hash --- */

/* A piled hash has its low PILE_BITS bits zero: every key's home slot is
 * slot 0 in each table of up to 2^PILE_BITS slots. Its other bits are
 * SipHash-1-3's, so two keys' hashes still differ, and a probe compares
 * the bytes of no key but its own. */
#define PILE_BITS 24

/* Under HASH_KNOWN_KEYS, keys that begin with 'x' pile up under
 * known_keys[0], and keys that begin with 'y' under known_keys[1], as keys
 * chosen by one who knows that key could; and the key "h<n>", n in 6
 * digits, has home slot n under known_keys[0] in each table of more than
 * n slots, up to 2^PILE_BITS, so such keys lay out a run. For the shrink,
 * three more under known_keys[0], each "<letter><n>", n in 6 digits:
 *
 *   z<n>  low bits n * 128: home slot 0 in each table of up to 128 slots,
 *         where they pile up, and spread over 2^k / 128 slots in a table
 *         of 2^k slots;
 *   w<n>  in a table of 2,048 slots, home slot 0 for w0 and w1, and n - 1
 *         for the rest, so that each lies a slot past its home, in one
 *         stretch from slot 1; in one of 4,096, each in a slot of its own,
 *         those of odd n moved on by 2,048: w0 at 0, the even ones at the
 *         odd slots 1 to 1,197, the odd ones at 2,048 to 3,246;
 *   f<n>  a slot of its own in every table, and none that a w key takes
 *         in 4,096 slots: r = n + 1, moved on by 2,048 when r is odd and
 *         at most 1,197, so slot r in each table of up to 2,048.
 *
 * Every other key, and those keys under every other key, hash as
 * SipHash-1-3 does. So the hash is one function of the key and the
 * string, all through a test, as a map needs it to be, and keys chosen
 * for one key spread out under the next. */
static enum {
    HASH_SIPHASH,      /* SipHash-1-3, as the library has it */
    HASH_KNOWN_KEYS,   /* piled as above */
    HASH_PILED,        /* piled under every key: no new key helps */
} hash_kind;
static uint8_t known_keys[2][16];

/* The number of "<letter><n>", n in 6 digits, or -1 for any other
 * string. */
static int64_t key_number(const char *string, size_t length, char letter) {
    if (length != 7 || string[0] != letter) return -1;
    int64_t n = 0;
    for (size_t i = 1; i < 7; i++) {
        if (string[i] < '0' || string[i] > '9') return -1;
        n = n * 10 + (string[i] - '0');
    }
    return n;
}

uint64_t __wrap_ld_siphash13(const uint8_t key[16], const void *data, size_t length) {
    uint64_t hash = __real_ld_siphash13(key, data, length);
    const char *string = data;
    uint64_t low = ((uint64_t)1 << PILE_BITS) - 1;
    bool known = hash_kind == HASH_KNOWN_KEYS;
    bool chosen = known && length > 0 &&
                  ((string[0] == 'x' && same_key(key, known_keys[0])) ||
                   (string[0] == 'y' && same_key(key, known_keys[1])));
    bool piled = hash_kind == HASH_PILED || chosen;
    bool first = known && same_key(key, known_keys[0]);
    int64_t home = first ? key_number(string, length, 'h') : -1;
    if (home >= 0) return (hash & ~low) | (uint64_t)home;
    int64_t n = first ? key_number(string, length, 'z') : -1;
    if (n >= 0) return (hash & ~low) | ((uint64_t)n << 7);
    n = first ? key_number(string, length, 'w') : -1;
    if (n >= 0) return (hash & ~low) | ((uint64_t)(n & 1) << 11) | (uint64_t)(n == 0 ? 0 : n - 1);
    n = first ? key_number(string, length, 'f') : -1;
    if (n >= 0) {
        uint64_t r = (uint64_t)n + 1;
        return (hash & ~low) | ((r & 1) != 0 && r <= 1197 ? r + 2048 : r);
    }
    return piled ? hash & ~low : hash;
}

/* --- The key from the kernel --- */

/* draws counts the calls. The first known_draws calls for 16 bytes give
 * known_keys[0], then known_keys[1], as the kernel's keys would be had
 * they leaked; while refuse_draws is set, every call fails with
 * LC_ERR_PERM, as under a seccomp filter. */
static size_t draws, known_draws, known_given;
static bool refuse_draws;

lc_result __wrap_lc_random_bytes(void *buf, size_t len) {
    draws++;
    if (refuse_draws) return lc_err(LC_ERR_PERM);
    if (known_given < known_draws && known_given < 2 && len == 16) {
        lc_bytes_copy(buf, known_keys[known_given++], len);
        return lc_ok(0);
    }
    return __real_lc_random_bytes(buf, len);
}

/* --- The tables --- */

/* Only the map's tables come from lc_heap_allocate_zeroed here. A call for
 * refuse_size bytes, when it is not 0, fails as a heap with no room does,
 * and counts in refused; tables_made counts those given, and tables holds
 * those not freed yet. */
#define MAX_TABLES 64
static size_t refuse_size, refused, tables_made;
static void *tables[MAX_TABLES];

lc_result_ptr __wrap_lc_heap_allocate_zeroed(size_t size) {
    if (refuse_size != 0 && size == refuse_size) {
        refused++;
        return lc_err_ptr(LC_ERR_NOMEM);
    }
    lc_result_ptr block = __real_lc_heap_allocate_zeroed(size);
    if (!lc_ptr_is_err(block)) {
        tables_made++;
        for (size_t i = 0; i < MAX_TABLES; i++) {
            if (tables[i] == NULL) {
                tables[i] = block.value;
                break;
            }
        }
    }
    return block;
}

void __wrap_lc_heap_free(void *ptr) {
    for (size_t i = 0; ptr != NULL && i < MAX_TABLES; i++)
        if (tables[i] == ptr) tables[i] = NULL;
    __real_lc_heap_free(ptr);
}

static size_t tables_live(void) {
    size_t live = 0;
    for (size_t i = 0; i < MAX_TABLES; i++) live += tables[i] != NULL;
    return live;
}

/* --- The wipes --- */

/* The first MAX_WIPES wipes of 16 bytes since wipe_count was set to 0:
 * where each was, and the bytes it wiped. */
#define MAX_WIPES 8
static struct {
    const void *at;
    uint8_t     bytes[16];
} wipes[MAX_WIPES];
static size_t wipe_count;

void __wrap_ld_wipe(void *buffer, size_t length) {
    if (length == 16 && wipe_count < MAX_WIPES) {
        wipes[wipe_count].at = buffer;
        lc_bytes_copy(wipes[wipe_count].bytes, buffer, 16);
        wipe_count++;
    }
    __real_ld_wipe(buffer, length);
}

/* Whether one of the wipes recorded wiped key, at at when at is not NULL,
 * or else anywhere but avoid. */
static bool wiped(const uint8_t *key, const void *at, const void *avoid) {
    for (size_t i = 0; i < wipe_count; i++) {
        bool where = at != NULL ? wipes[i].at == at : wipes[i].at != avoid;
        if (where && same_key(wipes[i].bytes, key)) return true;
    }
    return false;
}

/* ========================================================================
 * Helpers
 * ======================================================================== */

/* The key "<prefix><n>", n in 6 digits, in buf. */
static const char *numbered_key(char *buf, size_t size, const char *prefix, uintptr_t n) {
    lc_format fmt = lc_format_start(buf, size);
    lc_format_add_text(&fmt, prefix);
    lc_format_add_unsigned_padded(&fmt, n, 6, '0');
    lc_format_finish(&fmt);
    return buf;
}

/* Set the keys "<prefix><n>" for n from first up to end, each with the
 * value n + 1: false when a set failed. */
static bool set_keys(ld_hashmap *map, const char *prefix, uintptr_t first, uintptr_t end) {
    char buf[16];
    for (uintptr_t n = first; n < end; n++)
        if (lc_is_err(ld_hashmap_set(map, numbered_key(buf, sizeof buf, prefix, n), (void *)(n + 1)))) return false;
    return true;
}

/* The keys "<prefix><n>", n below count, that map does not hold with the
 * value n + 1. */
static size_t keys_not_found(const ld_hashmap *map, const char *prefix, uintptr_t count) {
    char buf[16];
    size_t missing = 0;
    for (uintptr_t n = 0; n < count; n++) {
        void *value = NULL;
        missing += !ld_hashmap_find(map, numbered_key(buf, sizeof buf, prefix, n), &value) || value != (void *)(n + 1);
    }
    return missing;
}

/* The most slots past its home slot of any entry of map: its table's own
 * longest distance, which map->longest is never below. */
static size_t table_longest(const ld_hashmap *map) {
    size_t longest = 0;
    for (size_t i = 0; i < map->capacity; i++) {
        if (map->entries[i].key == NULL) continue;
        size_t distance = (i - (size_t)map->entries[i].hash) & (map->capacity - 1);
        if (distance > longest) longest = distance;
    }
    return longest;
}

/* The most entries of map in consecutive slots each past its home slot:
 * its longest stretch, from the slot after an empty one round the table. */
static size_t table_stretch(const ld_hashmap *map) {
    size_t capacity = map->capacity, start = 0, run = 0, most = 0;
    if (capacity == 0) return 0;
    while (map->entries[start].key != NULL) start++;
    for (size_t k = 1; k <= capacity; k++) {
        size_t i = (start + k) & (capacity - 1);
        bool past = map->entries[i].key != NULL && ((i - (size_t)map->entries[i].hash) & (capacity - 1)) != 0;
        run = past ? run + 1 : 0;
        if (run > most) most = run;
    }
    return most;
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

static size_t bound_of(const ld_hashmap *map) {
    return ld_hashmap_probe_bound(map->capacity);
}

/* The keys one who knows the map's keys chooses: the first, under which
 * the keys "x..." pile up, and the second, under which the keys "y..." do. */
static void know_keys(void) {
    for (size_t i = 0; i < 16; i++) {
        known_keys[0][i] = (uint8_t)(0xa0 + 7 * i);
        known_keys[1][i] = (uint8_t)(0x31 + 11 * i);
    }
}

/* ========================================================================
 * The bound
 * ======================================================================== */

/* The bound is 2 log2(capacity) + 64, the same on every arch: 72 for the
 * first table, 78 for one of 128 slots, the first that keys piled up can
 * take past it, and 128 for one of 2^32 slots. */
static void test_the_bound_grows_by_two_with_each_doubling(void) {
    TEST_ASSERT_EQ(ld_hashmap_probe_bound(16), (size_t)72);
    TEST_ASSERT_EQ(ld_hashmap_probe_bound(64), (size_t)76);
    TEST_ASSERT_EQ(ld_hashmap_probe_bound(128), (size_t)78);
    TEST_ASSERT_EQ(ld_hashmap_probe_bound((size_t)1 << 20), (size_t)104);
    TEST_ASSERT_EQ(ld_hashmap_probe_bound((size_t)1 << 32), (size_t)128);
    TEST_ASSERT_EQ(ld_hashmap_probe_bound((size_t)1 << 58), (size_t)180);
    /* A table of 64 slots holds 48 entries, so none lies 76 past its home. */
    TEST_ASSERT(ld_hashmap_probe_bound(64) > 64 - 64 / 4);
}

/* The shift bound is 1,152 entries at every capacity, above the 768 that a
 * table of 1,024 slots holds, so no smaller table passes it. */
static void test_the_shift_bound_is_the_same_at_every_capacity(void) {
    TEST_ASSERT_EQ(LD_HASHMAP_SHIFT_BOUND, (size_t)1152);
    TEST_ASSERT(LD_HASHMAP_SHIFT_BOUND > 1024 - 1024 / 4);
    TEST_ASSERT(LD_HASHMAP_SHIFT_BOUND < 2048 - 2048 / 4);
}

/* With LD_PARANOID, which checks a map as each set returns, in time in
 * proportion to its table, tables up to 2^11 slots, and two maps of each
 * size, where the others go to 2^16 with four. */
#ifdef LD_PARANOID
#define RANDOM_MAX_BITS 11
#define RANDOM_MAPS     2
#else
#define RANDOM_MAX_BITS 16
#define RANDOM_MAPS     4
#endif

/* Maps of ld_hashmap_create, whose keys are random to them, filled to 3/4
 * of 16 up to 2^16 slots, then churned there, a removal and a new key at a
 * time, half as many again: the longest distance each keeps is its
 * table's own after the fill, and no less than it after the churn; none
 * comes within 32 slots of the probe bound, nor has a stretch of half the
 * shift bound, after the fill or the churn; and none rekeys, or skips a
 * rekey. src/bytemap.c gives longer runs: 724 million sets in 2.8
 * million maps of up to 2^22 slots, none further than 49 slots past its
 * home, where the bound was 104; and 644 million in 3.7 million, none of
 * which left a stretch of more than 410 entries. */
static void test_random_keys_stay_far_below_the_bound(void) {
    size_t worst_margin = SIZE_MAX, not_its_own = 0, below_the_table = 0, rekeys = 0, longest_stretch = 0;
    char buf[16];
    for (unsigned bits = 4; bits <= RANDOM_MAX_BITS; bits++) {
        size_t capacity = (size_t)1 << bits, keys = capacity - capacity / 4;
        for (int m = 0; m < RANDOM_MAPS; m++) {
            ld_hashmap map = ld_hashmap_create();
            TEST_REQUIRE(set_keys(&map, "r", 0, keys));
            TEST_REQUIRE_EQ(map.capacity, capacity);
            not_its_own += map.longest != table_longest(&map);
            if (table_stretch(&map) > longest_stretch) longest_stretch = table_stretch(&map);
            for (uintptr_t n = 0; n < keys / 2; n++) {
                TEST_REQUIRE(ld_hashmap_remove(&map, numbered_key(buf, sizeof buf, "r", n), NULL));
                TEST_REQUIRE_OK(ld_hashmap_set(&map, numbered_key(buf, sizeof buf, "r", keys + n), NULL));
            }
            TEST_REQUIRE_EQ(map.capacity, capacity);
            below_the_table += map.longest < table_longest(&map);
            if (table_stretch(&map) > longest_stretch) longest_stretch = table_stretch(&map);
            size_t margin = map.longest > bound_of(&map) ? 0 : bound_of(&map) - map.longest;
            if (margin < worst_margin) worst_margin = margin;
            rekeys += rekeys_of(&map) + skipped_of(&map);
            ld_hashmap_destroy(&map);
        }
    }
    TEST_ASSERT_EQ(not_its_own, (size_t)0);
    TEST_ASSERT_EQ(below_the_table, (size_t)0);
    TEST_ASSERT_EQ(rekeys, (size_t)0);
    TEST_ASSERT(worst_margin >= 32);
    TEST_ASSERT(longest_stretch <= LD_HASHMAP_SHIFT_BOUND / 2);
}

/* The longest distance, in a map of the caller's key: 0 when made; after
 * each set of a fill, which only adds, its table's own, through each
 * growth, which places the entries anew; after removals, which move
 * entries nearer home, where it was, and no less than the table's own; 0
 * after ld_hashmap_clear and after ld_hashmap_destroy. */
static void test_the_longest_distance_is_kept(void) {
    static const uint8_t key[16] = { 0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15 };
    ld_hashmap map = ld_hashmap_create_keyed(key);
    TEST_ASSERT_EQ(map.longest, (size_t)0);
    char buf[16];
    size_t not_its_own = 0, growths = 0;
    for (uintptr_t n = 0; n < 3000; n++) {
        size_t capacity = map.capacity;
        TEST_REQUIRE_OK(ld_hashmap_set(&map, numbered_key(buf, sizeof buf, "t", n), (void *)(n + 1)));
        growths += map.capacity != capacity;
        not_its_own += map.longest != table_longest(&map);
    }
    TEST_ASSERT_EQ(not_its_own, (size_t)0);
    TEST_ASSERT_EQ(growths, (size_t)9);   /* to 16 slots, then up to 4,096 */

    size_t longest = map.longest;
    for (uintptr_t n = 0; n < 3000; n += 2)
        TEST_REQUIRE(ld_hashmap_remove(&map, numbered_key(buf, sizeof buf, "t", n), NULL));
    TEST_ASSERT_EQ(map.longest, longest);
    TEST_ASSERT(table_longest(&map) <= map.longest);
    ld_hashmap_check(&map);

    ld_hashmap_clear(&map, NULL);
    TEST_ASSERT_EQ(map.longest, (size_t)0);
    TEST_REQUIRE_OK(ld_hashmap_set(&map, "again", NULL));
    TEST_ASSERT_EQ(map.longest, table_longest(&map));
    ld_hashmap_destroy(&map);
    TEST_ASSERT_EQ(map.longest, (size_t)0);
    TEST_ASSERT_EQ(rekeys_of(&map) + skipped_of(&map), (size_t)0);
}

/* ========================================================================
 * The rekey, with a hash that piles keys up
 * ======================================================================== */

/* Under the first known key, the keys "x..." lie in one run from slot 0,
 * so the one set n-th, from 0, lies n slots past its home: the first to
 * pass the bound of a table of 128 slots, 78, is the 80th, "x000079",
 * which that table, of 96 keys at most, holds. */
#define FIRST_PAST_128 79

/* A map of ld_hashmap_create whose key, from the kernel, one who chooses
 * its keys knows: the keys pile up in slot 0 until the set that takes the
 * longest distance past the bound. That set succeeds, and the map rekeys:
 * a new key from the kernel; the old one wiped where the map held it, and
 * the rekey's own copy of the new one wiped too; a new table of the same
 * size, the old one freed; and the same keys, values and count, placed by
 * the new key, under which they spread out, their longest distance the new
 * table's own and far below the bound. The generation moves only for the
 * key added. The map then takes a thousand keys more, through four
 * growths, with no rekey more. */
static void test_a_known_key_makes_the_map_rekey(void) {
    know_keys();
    hash_kind = HASH_KNOWN_KEYS;
    known_draws = 1;
    ld_hashmap map = ld_hashmap_create();
    TEST_REQUIRE(set_keys(&map, "x", 0, FIRST_PAST_128));
    TEST_REQUIRE_EQ(map.capacity, (size_t)128);
    TEST_REQUIRE(same_key(map.hash_key, known_keys[0]));
    TEST_ASSERT_EQ(map.longest, (size_t)FIRST_PAST_128 - 1);   /* the bound, and not past it */
    TEST_ASSERT_EQ(map.longest, bound_of(&map));
    TEST_ASSERT_EQ(rekeys_of(&map), (size_t)0);

    const ld_hashmap_entry *entries = map.entries;
    uint64_t generation = map.generation;
    size_t made = tables_made;
    wipe_count = 0;
    TEST_ASSERT_OK(ld_hashmap_set(&map, "x000079", (void *)(FIRST_PAST_128 + 1)));
    TEST_ASSERT_EQ(rekeys_of(&map), (size_t)1);
    TEST_ASSERT_EQ(skipped_of(&map), (size_t)0);
    TEST_ASSERT(map.rekey_spent);
    TEST_ASSERT_EQ(draws, (size_t)2);
    TEST_ASSERT(!same_key(map.hash_key, known_keys[0]));
    TEST_ASSERT(wiped(known_keys[0], map.hash_key, NULL));   /* the old key, where the map held it */
    TEST_ASSERT(wiped(map.hash_key, NULL, map.hash_key));    /* the rekey's copy of the new one */
    TEST_ASSERT_EQ(map.capacity, (size_t)128);
    TEST_ASSERT(map.entries != entries);
    TEST_ASSERT_EQ(tables_made, made + 1);
    TEST_ASSERT_EQ(tables_live(), (size_t)1);
    TEST_ASSERT_EQ(ld_hashmap_count(&map), (size_t)FIRST_PAST_128 + 1);
    TEST_ASSERT_EQ(map.generation, generation + 1);
    TEST_ASSERT_EQ(map.longest, table_longest(&map));
    TEST_ASSERT(map.longest < 32);
    TEST_ASSERT_EQ(keys_not_found(&map, "x", FIRST_PAST_128 + 1), (size_t)0);
    ld_hashmap_check(&map);

    TEST_REQUIRE(set_keys(&map, "x", FIRST_PAST_128 + 1, 1000));
    TEST_ASSERT_EQ(map.capacity, (size_t)2048);
    TEST_ASSERT_EQ(rekeys_of(&map), (size_t)1);
    TEST_ASSERT_EQ(draws, (size_t)2);
    TEST_ASSERT(map.longest <= bound_of(&map) / 2);
    TEST_ASSERT_EQ(keys_not_found(&map, "x", 1000), (size_t)0);
    ld_hashmap_check(&map);
    ld_hashmap_destroy(&map);
}

/* A rekey is never refused by a limit: it holds a second table of the
 * same size for a moment, which max_bytes does not count, and leaves the
 * map holding what it held. A map whose max_bytes is just its table of
 * 128 slots and 80 keys' copies of 8 bytes rekeys at the 80th key as one
 * with no limit does; the 81st is refused, before the heap is asked. */
static void test_a_rekey_under_a_limit_it_holds_just_at(void) {
    know_keys();
    hash_kind = HASH_KNOWN_KEYS;
    known_draws = 1;
    size_t bytes = 128 * sizeof(ld_hashmap_entry) + (FIRST_PAST_128 + 1) * 8;
    ld_hashmap map = ld_hashmap_create_with(lc_allocator_heap(),
                                            (ld_limits){ .max_count = LD_NO_LIMIT, .max_bytes = bytes });
    TEST_REQUIRE(set_keys(&map, "x", 0, FIRST_PAST_128));
    TEST_REQUIRE_EQ(map.capacity, (size_t)128);
    TEST_ASSERT_OK(ld_hashmap_set(&map, "x000079", (void *)(FIRST_PAST_128 + 1)));
    TEST_ASSERT_EQ(rekeys_of(&map), (size_t)1);
    TEST_ASSERT(!same_key(map.hash_key, known_keys[0]));
    TEST_ASSERT_EQ(tables_live(), (size_t)1);
    TEST_ASSERT_EQ(map.key_bytes + map.capacity * sizeof(ld_hashmap_entry), bytes);
    size_t made = tables_made;
    TEST_ASSERT_EQ(ld_hashmap_set(&map, "x000080", NULL).error, (int32_t)LC_ERR_NOSPC);
    TEST_ASSERT_EQ(tables_made, made);
    TEST_ASSERT_EQ(keys_not_found(&map, "x", FIRST_PAST_128 + 1), (size_t)0);
    ld_hashmap_check(&map);
    ld_hashmap_destroy(&map);
}

/* One who learns the new key too can pile keys up under it, but the table
 * has had its rekey: with the keys of the first removed, 96 keys chosen for
 * the second take its longest distance past the bound in the same table,
 * and the map goes on so, past the bound, rekeying nothing. The growth
 * that the 97th makes gives the new table a rekey of its own, which it
 * makes at once, as every key it places is one of the pile. */
static void test_a_second_known_key_waits_for_the_next_table(void) {
    know_keys();
    hash_kind = HASH_KNOWN_KEYS;
    known_draws = 2;
    ld_hashmap map = ld_hashmap_create();
    TEST_REQUIRE(set_keys(&map, "x", 0, FIRST_PAST_128 + 1));
    TEST_REQUIRE_EQ(rekeys_of(&map), (size_t)1);
    TEST_REQUIRE(same_key(map.hash_key, known_keys[1]));
    TEST_REQUIRE_EQ(map.capacity, (size_t)128);
    char buf[16];
    for (uintptr_t n = 0; n <= FIRST_PAST_128; n++)
        TEST_REQUIRE(ld_hashmap_remove(&map, numbered_key(buf, sizeof buf, "x", n), NULL));

    TEST_REQUIRE(set_keys(&map, "y", 0, 96));
    TEST_ASSERT_EQ(map.capacity, (size_t)128);
    TEST_ASSERT_EQ(map.longest, (size_t)95);
    TEST_ASSERT(map.longest > bound_of(&map));
    TEST_ASSERT_EQ(rekeys_of(&map), (size_t)1);
    TEST_ASSERT_EQ(skipped_of(&map), (size_t)0);
    TEST_ASSERT_EQ(draws, (size_t)2);
    TEST_ASSERT(same_key(map.hash_key, known_keys[1]));
    TEST_ASSERT_EQ(keys_not_found(&map, "y", 96), (size_t)0);
    ld_hashmap_check(&map);

    TEST_ASSERT_OK(ld_hashmap_set(&map, "y000096", (void *)97));
    TEST_ASSERT_EQ(map.capacity, (size_t)256);
    TEST_ASSERT_EQ(rekeys_of(&map), (size_t)2);
    TEST_ASSERT_EQ(draws, (size_t)3);
    TEST_ASSERT(!same_key(map.hash_key, known_keys[1]));
    TEST_ASSERT(map.longest <= bound_of(&map));
    TEST_ASSERT_EQ(keys_not_found(&map, "y", 97), (size_t)0);
    ld_hashmap_check(&map);
    ld_hashmap_destroy(&map);
}

/* With LD_PARANOID, fewer keys: a check of a pile hashes every key. */
#ifdef LD_PARANOID
#define PILED_KEYS   1000
#define PILED_SLOTS  2048
#define PILED_TABLES 5      /* of 128 up to 2,048 slots */
#else
#define PILED_KEYS   2000
#define PILED_SLOTS  4096
#define PILED_TABLES 6      /* of 128 up to 4,096 slots */
#endif

/* With a hash that piles keys up under every key, no rekey helps: each
 * table of 128 slots or more passes the bound, and rekeys once, at the set
 * that passes it first, which for every table past the first of 128 slots
 * is the growth that makes it; then it goes on, past the bound, set after
 * set, and makes no rekey more until it grows. The map finds every key all
 * through, and its tables are those of its growths and of its rekeys, the
 * last of them alone still allocated. */
static void test_a_rekey_comes_once_for_each_table(void) {
    hash_kind = HASH_PILED;
    ld_hashmap map = ld_hashmap_create();
    size_t rekeyed_tables = 0, twice = 0, growths = 0, past_unspent = 0;
    size_t rekeyed_at = 0;     /* the capacity of the last table that rekeyed */
    char buf[16];
    for (uintptr_t n = 0; n < PILED_KEYS; n++) {
        size_t capacity = map.capacity, rekeys = rekeys_of(&map);
        TEST_REQUIRE_OK(ld_hashmap_set(&map, numbered_key(buf, sizeof buf, "p", n), (void *)(n + 1)));
        growths += map.capacity != capacity;
        if (rekeys_of(&map) != rekeys) {
            twice += rekeys_of(&map) != rekeys + 1 || rekeyed_at == map.capacity;
            rekeyed_at = map.capacity;
            rekeyed_tables++;
        }
        past_unspent += map.longest > bound_of(&map) && !map.rekey_spent;
    }
    TEST_ASSERT_EQ(map.capacity, (size_t)PILED_SLOTS);
    TEST_ASSERT_EQ(twice, (size_t)0);
    TEST_ASSERT_EQ(past_unspent, (size_t)0);
    TEST_ASSERT_EQ(rekeyed_tables, (size_t)PILED_TABLES);
    TEST_ASSERT_EQ(rekeys_of(&map), (size_t)PILED_TABLES);
    TEST_ASSERT_EQ(skipped_of(&map), (size_t)0);
    TEST_ASSERT_EQ(draws, (size_t)1 + PILED_TABLES);
    TEST_ASSERT_EQ(tables_made, growths + PILED_TABLES);
    TEST_ASSERT_EQ(tables_live(), (size_t)1);
    TEST_ASSERT_EQ(map.longest, (size_t)PILED_KEYS - 1);   /* one run from slot 0, of every key */
    TEST_ASSERT_EQ(keys_not_found(&map, "p", PILED_KEYS), (size_t)0);
    ld_hashmap_check(&map);
    ld_hashmap_destroy(&map);
    TEST_ASSERT_EQ(rekeys_of(&map) + skipped_of(&map), (size_t)0);
    TEST_ASSERT_EQ(tables_live(), (size_t)0);
}

/* ld_hashmap_clear empties the table, and its longest distance is 0, but
 * the table keeps its rekey spent: keys piled up again past the bound get
 * no rekey, nor a draw, until the table grows. */
static void test_a_clear_does_not_give_the_table_its_rekey_again(void) {
    hash_kind = HASH_PILED;
    ld_hashmap map = ld_hashmap_create();
    TEST_REQUIRE(set_keys(&map, "p", 0, FIRST_PAST_128 + 1));
    TEST_REQUIRE_EQ(rekeys_of(&map), (size_t)1);
    ld_hashmap_clear(&map, NULL);
    TEST_ASSERT_EQ(map.longest, (size_t)0);
    TEST_ASSERT(map.rekey_spent);
    TEST_REQUIRE(set_keys(&map, "p", 0, 96));
    TEST_ASSERT_EQ(map.capacity, (size_t)128);
    TEST_ASSERT_EQ(map.longest, (size_t)95);
    TEST_ASSERT_EQ(rekeys_of(&map), (size_t)1);
    TEST_ASSERT_EQ(draws, (size_t)2);
    TEST_REQUIRE(set_keys(&map, "p", 96, 97));
    TEST_ASSERT_EQ(map.capacity, (size_t)256);
    TEST_ASSERT_EQ(rekeys_of(&map), (size_t)2);
    TEST_ASSERT_EQ(keys_not_found(&map, "p", 97), (size_t)0);
    ld_hashmap_check(&map);
    ld_hashmap_destroy(&map);
}

/* A map of ld_hashmap_create_keyed never replaces the caller's key: under
 * it, keys pile up past the bound of each table from 128 slots up, and the
 * map only counts a skipped rekey for each, never draws a key, allocates
 * no table but its growths', and places every key as the caller's key
 * does, as a second map of the same key and keys shows, slot for slot. */
static void test_a_map_of_the_callers_key_never_rekeys(void) {
    know_keys();
    hash_kind = HASH_KNOWN_KEYS;
    ld_hashmap maps[2] = { ld_hashmap_create_keyed(known_keys[0]), ld_hashmap_create_keyed(known_keys[0]) };
    for (size_t m = 0; m < 2; m++) TEST_REQUIRE(set_keys(&maps[m], "x", 0, 400));
    for (size_t m = 0; m < 2; m++) {
        TEST_ASSERT_EQ(maps[m].capacity, (size_t)1024);
        TEST_ASSERT_EQ(rekeys_of(&maps[m]), (size_t)0);
        TEST_ASSERT_EQ(skipped_of(&maps[m]), (size_t)4);   /* 128, 256, 512 and 1,024 slots */
        TEST_ASSERT(same_key(maps[m].hash_key, known_keys[0]));
        TEST_ASSERT_EQ(maps[m].longest, (size_t)399);
        TEST_ASSERT(maps[m].longest > bound_of(&maps[m]));
        TEST_ASSERT_EQ(keys_not_found(&maps[m], "x", 400), (size_t)0);
        ld_hashmap_check(&maps[m]);
    }
    TEST_ASSERT_EQ(draws, (size_t)0);
    TEST_ASSERT_EQ(tables_made, (size_t)2 * 7);   /* 16 up to 1,024 slots, for each */
    size_t differ = 0;
    for (size_t i = 0; i < 1024; i++) {
        const char *a = maps[0].entries[i].key, *b = maps[1].entries[i].key;
        differ += (a == NULL) != (b == NULL) ||
                  (a != NULL && !lc_string_equal(a, lc_string_length(a), b, lc_string_length(b)));
    }
    TEST_ASSERT_EQ(differ, (size_t)0);
    for (size_t m = 0; m < 2; m++) ld_hashmap_destroy(&maps[m]);
}

/* A map of ld_hashmap_create whose key is known, with FIRST_PAST_128 keys
 * piled up in its table of 128 slots: at the bound, and not past it. */
static bool make_piled_map(ld_hashmap *map) {
    know_keys();
    hash_kind = HASH_KNOWN_KEYS;
    known_draws = 1;
    *map = ld_hashmap_create();
    return set_keys(map, "x", 0, FIRST_PAST_128) && map->capacity == 128 && rekeys_of(map) == 0 &&
           map->longest == bound_of(map);
}

/* The keys set after a skipped rekey, up to the growth to 256 slots, then
 * the growth: the skip spent the table's rekey, so no set before the
 * growth tries again, draws a key or asks for a table; the growth's new
 * table, past the bound too, rekeys at once, now that it can. */
static void finish_after_a_skip(ld_hashmap *map, size_t draws_after_skip) {
    size_t refused_after_skip = refused, made_after_skip = tables_made;
    TEST_REQUIRE(set_keys(map, "x", FIRST_PAST_128 + 1, 96));
    TEST_ASSERT_EQ(map->capacity, (size_t)128);
    TEST_ASSERT_EQ(skipped_of(map), (size_t)1);
    TEST_ASSERT_EQ(rekeys_of(map), (size_t)0);
    TEST_ASSERT_EQ(draws, draws_after_skip);
    TEST_ASSERT_EQ(refused, refused_after_skip);
    TEST_ASSERT_EQ(tables_made, made_after_skip);

    refuse_size = 0;
    refuse_draws = false;
    TEST_ASSERT_OK(ld_hashmap_set(map, "x000096", (void *)97));
    TEST_ASSERT_EQ(map->capacity, (size_t)256);
    TEST_ASSERT_EQ(rekeys_of(map), (size_t)1);
    TEST_ASSERT_EQ(skipped_of(map), (size_t)1);
    TEST_ASSERT(!same_key(map->hash_key, known_keys[0]));
    TEST_ASSERT(map->longest <= bound_of(map));
    TEST_ASSERT_EQ(keys_not_found(map, "x", 97), (size_t)0);
    TEST_ASSERT_EQ(tables_live(), (size_t)1);
    ld_hashmap_check(map);
}

/* A rekey whose table the heap cannot give is skipped: the set that passed
 * the bound succeeds, with its key added, and the map keeps its table, its
 * key and every entry where it was, its rekey spent and counted skipped.
 * The rekey asks for its table before it draws a key, so it draws none. */
static void test_a_rekey_without_its_table_is_skipped(void) {
    ld_hashmap map;
    TEST_REQUIRE(make_piled_map(&map));
    const ld_hashmap_entry *entries = map.entries;
    refuse_size = 128 * sizeof(ld_hashmap_entry);
    TEST_ASSERT_OK(ld_hashmap_set(&map, "x000079", (void *)(FIRST_PAST_128 + 1)));
    TEST_ASSERT_EQ(refused, (size_t)1);
    TEST_ASSERT_EQ(rekeys_of(&map), (size_t)0);
    TEST_ASSERT_EQ(skipped_of(&map), (size_t)1);
    TEST_ASSERT(map.rekey_spent);
    TEST_ASSERT(map.entries == entries);
    TEST_ASSERT(same_key(map.hash_key, known_keys[0]));
    TEST_ASSERT_EQ(draws, (size_t)1);
    TEST_ASSERT_EQ(map.longest, (size_t)FIRST_PAST_128);
    TEST_ASSERT_EQ(ld_hashmap_count(&map), (size_t)FIRST_PAST_128 + 1);
    TEST_ASSERT_EQ(keys_not_found(&map, "x", FIRST_PAST_128 + 1), (size_t)0);
    ld_hashmap_check(&map);
    finish_after_a_skip(&map, 1);
    ld_hashmap_destroy(&map);
}

/* A rekey whose key the kernel refuses is skipped the same way: the table
 * it allocated for the rekey is freed, and the bytes it drew into are
 * wiped, as none of them is to be used. */
static void test_a_rekey_without_its_key_is_skipped(void) {
    ld_hashmap map;
    TEST_REQUIRE(make_piled_map(&map));
    const ld_hashmap_entry *entries = map.entries;
    size_t made = tables_made;
    refuse_draws = true;
    wipe_count = 0;
    TEST_ASSERT_OK(ld_hashmap_set(&map, "x000079", (void *)(FIRST_PAST_128 + 1)));
    TEST_ASSERT_EQ(rekeys_of(&map), (size_t)0);
    TEST_ASSERT_EQ(skipped_of(&map), (size_t)1);
    TEST_ASSERT_EQ(draws, (size_t)2);
    TEST_ASSERT_EQ(tables_made, made + 1);
    TEST_ASSERT_EQ(tables_live(), (size_t)1);
    TEST_ASSERT(map.entries == entries);
    TEST_ASSERT(same_key(map.hash_key, known_keys[0]));
    TEST_ASSERT_EQ(wipe_count, (size_t)1);
    TEST_ASSERT(wipes[0].at != map.hash_key);
    TEST_ASSERT_EQ(ld_hashmap_count(&map), (size_t)FIRST_PAST_128 + 1);
    TEST_ASSERT_EQ(keys_not_found(&map, "x", FIRST_PAST_128 + 1), (size_t)0);
    ld_hashmap_check(&map);
    finish_after_a_skip(&map, 2);
    ld_hashmap_destroy(&map);
}

/* ========================================================================
 * The shift bound, with keys laid out along a run
 * ======================================================================== */

/* Keys "h..." each in its home slot, from slot 0 on: more than the shift
 * bound, and fewer than the 1,536 entries a table of 2,048 slots holds. */
#define RUN 1400

/* A map of ld_hashmap_create whose key one who chooses its keys knows:
 * the keys "h000000" up to RUN lie each in its home slot, along a run
 * from slot 0 that passes no bound. A key of home slot 0, set then, moves
 * every one of them on a slot, into one stretch of RUN entries, past the
 * shift bound: the set succeeds, its key added, and the map rekeys, as at
 * the probe bound, and its keys spread out under the new key. */
static void test_a_run_of_known_keys_makes_the_map_rekey(void) {
    know_keys();
    hash_kind = HASH_KNOWN_KEYS;
    known_draws = 1;
    ld_hashmap map = ld_hashmap_create();
    TEST_REQUIRE(set_keys(&map, "h", 0, RUN));
    TEST_REQUIRE_EQ(map.capacity, (size_t)2048);
    TEST_REQUIRE(same_key(map.hash_key, known_keys[0]));
    TEST_ASSERT_EQ(map.longest, (size_t)0);
    TEST_ASSERT_EQ(table_stretch(&map), (size_t)0);
    TEST_ASSERT_EQ(rekeys_of(&map), (size_t)0);

    uint64_t generation = map.generation;
    TEST_ASSERT_OK(ld_hashmap_set(&map, "x000000", (void *)1));
    TEST_ASSERT_EQ(rekeys_of(&map), (size_t)1);
    TEST_ASSERT_EQ(skipped_of(&map), (size_t)0);
    TEST_ASSERT(map.rekey_spent);
    TEST_ASSERT_EQ(draws, (size_t)2);
    TEST_ASSERT(!same_key(map.hash_key, known_keys[0]));
    TEST_ASSERT_EQ(map.capacity, (size_t)2048);
    TEST_ASSERT_EQ(map.generation, generation + 1);
    TEST_ASSERT_EQ(ld_hashmap_count(&map), (size_t)RUN + 1);
    TEST_ASSERT(table_stretch(&map) <= LD_HASHMAP_SHIFT_BOUND / 2);
    TEST_ASSERT_EQ(map.longest, table_longest(&map));
    TEST_ASSERT_EQ(keys_not_found(&map, "h", RUN), (size_t)0);
    TEST_ASSERT_EQ(keys_not_found(&map, "x", 1), (size_t)0);
    ld_hashmap_check(&map);
    ld_hashmap_destroy(&map);
}

/* The keys "x000000" and "h000000", both of home slot 0, then "h000001"
 * on: each lies a slot past its home but the first, in one stretch from
 * slot 1, and no set moves an entry, as each goes into the empty slot at
 * the stretch's end. With as many as the bound in it, a removal of the
 * first key moves every one back, the most a removal may move, each to
 * its home slot; the same key set again moves them on into a stretch as
 * long again. Neither passes the bound, and the map does not rekey; the
 * next key, at the stretch's end, passes it, and the map rekeys. */
static void test_a_stretch_made_a_key_at_a_time_makes_the_map_rekey(void) {
    know_keys();
    hash_kind = HASH_KNOWN_KEYS;
    known_draws = 1;
    ld_hashmap map = ld_hashmap_create();
    TEST_REQUIRE_OK(ld_hashmap_set(&map, "x000000", NULL));
    TEST_REQUIRE(set_keys(&map, "h", 0, LD_HASHMAP_SHIFT_BOUND));
    TEST_REQUIRE_EQ(map.capacity, (size_t)2048);
    TEST_ASSERT_EQ(map.longest, (size_t)1);
    TEST_ASSERT_EQ(table_stretch(&map), LD_HASHMAP_SHIFT_BOUND);
    TEST_ASSERT_EQ(rekeys_of(&map), (size_t)0);
    ld_hashmap_check(&map);

    TEST_ASSERT(ld_hashmap_remove(&map, "x000000", NULL));
    TEST_ASSERT_EQ(table_longest(&map), (size_t)0);
    TEST_ASSERT_EQ(table_stretch(&map), (size_t)0);
    TEST_ASSERT_OK(ld_hashmap_set(&map, "x000000", NULL));
    TEST_ASSERT_EQ(table_stretch(&map), LD_HASHMAP_SHIFT_BOUND);
    TEST_ASSERT_EQ(rekeys_of(&map), (size_t)0);
    TEST_ASSERT(same_key(map.hash_key, known_keys[0]));
    ld_hashmap_check(&map);

    TEST_ASSERT_OK(ld_hashmap_set(&map, "h001152", (void *)(LD_HASHMAP_SHIFT_BOUND + 1)));
    TEST_ASSERT_EQ(rekeys_of(&map), (size_t)1);
    TEST_ASSERT_EQ(draws, (size_t)2);
    TEST_ASSERT(!same_key(map.hash_key, known_keys[0]));
    TEST_ASSERT(table_stretch(&map) <= LD_HASHMAP_SHIFT_BOUND / 2);
    TEST_ASSERT_EQ(keys_not_found(&map, "h", LD_HASHMAP_SHIFT_BOUND + 1), (size_t)0);
    ld_hashmap_check(&map);
    ld_hashmap_destroy(&map);
}

/* A map of the caller's key, with the run of the test before last and the
 * key of home slot 0 before it: the set of that key notes a rekey skipped
 * for the table of 2,048 slots, and the stretch stays, as the key does.
 * The keys "h..." lie in the same slots in a table of 4,096 slots, so the
 * growth that the key "h003000" makes places the stretch again, from slot
 * 1: the new table, whose rekey is not spent, notes its own at once,
 * though the key the growth's set adds lies in its home slot, far from
 * the stretch. */
static void test_a_growth_from_a_spent_table_finds_the_stretch_it_keeps(void) {
    know_keys();
    hash_kind = HASH_KNOWN_KEYS;
    ld_hashmap map = ld_hashmap_create_keyed(known_keys[0]);
    TEST_REQUIRE(set_keys(&map, "h", 0, RUN));
    TEST_REQUIRE_OK(ld_hashmap_set(&map, "x000000", NULL));
    TEST_ASSERT_EQ(map.capacity, (size_t)2048);
    TEST_ASSERT_EQ(skipped_of(&map), (size_t)1);
    TEST_ASSERT_EQ(rekeys_of(&map), (size_t)0);
    TEST_ASSERT(map.rekey_spent);
    TEST_ASSERT_EQ(table_stretch(&map), (size_t)RUN);
    TEST_ASSERT(same_key(map.hash_key, known_keys[0]));
    ld_hashmap_check(&map);

    TEST_REQUIRE(set_keys(&map, "h", RUN, 1535));       /* 1,536 keys: the most 2,048 slots hold */
    TEST_ASSERT_EQ(map.capacity, (size_t)2048);
    TEST_ASSERT_EQ(skipped_of(&map), (size_t)1);
    TEST_ASSERT_EQ(table_stretch(&map), (size_t)1535);
    TEST_REQUIRE_OK(ld_hashmap_set(&map, "h003000", NULL));
    TEST_ASSERT_EQ(map.capacity, (size_t)4096);
    TEST_ASSERT_EQ(skipped_of(&map), (size_t)2);
    TEST_ASSERT(map.rekey_spent);
    TEST_ASSERT_EQ(table_stretch(&map), (size_t)1535);
    TEST_ASSERT(map.entries[3000].key != NULL && lc_string_equal(map.entries[3000].key, 7, "h003000", 7));
    TEST_ASSERT_EQ(draws, (size_t)0);
    TEST_ASSERT_EQ(keys_not_found(&map, "h", 1535), (size_t)0);
    ld_hashmap_check(&map);
    ld_hashmap_destroy(&map);
}

/* ========================================================================
 * The shrink
 * ======================================================================== */

/* A shrink places the entries in a smaller table, where keys that lay
 * apart in the larger one may share a home slot. 96 keys "z..." lie four
 * ways in a table of 512 slots, at distances below 24, among 200 keys
 * "f..." in slots of their own; with the "f" keys removed, the shrink to
 * 128 slots piles the 96 up in slot 0, their longest distance 95, past
 * the bound of 78. The new table's rekey is not spent, so the map of
 * ld_hashmap_create whose key is known rekeys at once, as a set would,
 * and its keys spread out under the new key; the shrink succeeds. */
static void test_a_shrink_past_the_probe_bound_rekeys(void) {
    know_keys();
    hash_kind = HASH_KNOWN_KEYS;
    known_draws = 1;
    ld_hashmap map = ld_hashmap_create();
    TEST_REQUIRE(set_keys(&map, "f", 0, 200));
    TEST_REQUIRE(set_keys(&map, "z", 0, 96));
    TEST_REQUIRE_EQ(map.capacity, (size_t)512);
    TEST_REQUIRE(same_key(map.hash_key, known_keys[0]));
    TEST_ASSERT(map.longest < 50);
    TEST_ASSERT_EQ(rekeys_of(&map), (size_t)0);
    char buf[16];
    for (uintptr_t n = 0; n < 200; n++) TEST_REQUIRE(ld_hashmap_remove(&map, numbered_key(buf, sizeof buf, "f", n), NULL));

    uint64_t generation = map.generation;
    TEST_ASSERT_OK(ld_hashmap_shrink(&map));
    TEST_ASSERT_EQ(map.capacity, (size_t)128);
    TEST_ASSERT_EQ(rekeys_of(&map), (size_t)1);
    TEST_ASSERT_EQ(skipped_of(&map), (size_t)0);
    TEST_ASSERT(map.rekey_spent);
    TEST_ASSERT_EQ(draws, (size_t)2);
    TEST_ASSERT(!same_key(map.hash_key, known_keys[0]));
    TEST_ASSERT_EQ(map.generation, generation + 1);
    TEST_ASSERT_EQ(map.longest, table_longest(&map));
    TEST_ASSERT(map.longest <= bound_of(&map));
    TEST_ASSERT_EQ(tables_live(), (size_t)1);
    TEST_ASSERT_EQ(keys_not_found(&map, "z", 96), (size_t)0);
    ld_hashmap_check(&map);
    ld_hashmap_destroy(&map);
}

/* The same in a map of the caller's key: the shrink notes the rekey
 * skipped, and its table stays past the bound, its rekey spent. The
 * shrink counts the rekeys anew: the 4 skipped before it, for the tables
 * of 128 to 1,024 slots that keys "x..." piled up in, are forgotten, and
 * the one of the new table counted. */
static void test_a_shrink_past_the_bound_with_the_callers_key_is_skipped(void) {
    know_keys();
    hash_kind = HASH_KNOWN_KEYS;
    ld_hashmap map = ld_hashmap_create_keyed(known_keys[0]);
    TEST_REQUIRE(set_keys(&map, "x", 0, 400));
    TEST_REQUIRE_EQ(map.capacity, (size_t)1024);
    TEST_ASSERT_EQ(skipped_of(&map), (size_t)4);
    char buf[16];
    for (uintptr_t n = 96; n < 400; n++) TEST_REQUIRE(ld_hashmap_remove(&map, numbered_key(buf, sizeof buf, "x", n), NULL));
    TEST_ASSERT_OK(ld_hashmap_shrink(&map));
    TEST_ASSERT_EQ(map.capacity, (size_t)128);
    TEST_ASSERT_EQ(rekeys_of(&map), (size_t)0);
    TEST_ASSERT_EQ(skipped_of(&map), (size_t)1);
    TEST_ASSERT(map.rekey_spent);
    TEST_ASSERT(same_key(map.hash_key, known_keys[0]));
    TEST_ASSERT_EQ(map.longest, (size_t)95);
    TEST_ASSERT(map.longest > bound_of(&map));
    TEST_ASSERT_EQ(draws, (size_t)0);
    TEST_ASSERT_EQ(keys_not_found(&map, "x", 96), (size_t)0);
    ld_hashmap_check(&map);

    /* A shrink with keys that fit a table without passing either bound
     * gives a table whose rekey is not spent, and counts none. */
    for (uintptr_t n = 10; n < 96; n++) TEST_REQUIRE(ld_hashmap_remove(&map, numbered_key(buf, sizeof buf, "x", n), NULL));
    TEST_ASSERT_OK(ld_hashmap_shrink(&map));
    TEST_ASSERT_EQ(map.capacity, (size_t)16);
    TEST_ASSERT(!map.rekey_spent);
    TEST_ASSERT_EQ(skipped_of(&map), (size_t)0);
    ld_hashmap_check(&map);
    ld_hashmap_destroy(&map);
}

/* The keys "w..." lie in slots of their own in a table of 4,096, with the
 * 1,537 keys "f..." that make the table that large; with those removed,
 * the shrink to 2,048 slots lays the 1,200 "w" keys out in one stretch
 * from slot 1, each one slot past its home: a longest distance of 1, far
 * below the probe bound, and a stretch of 1,199, past the shift bound of
 * 1,152. So the shrink measures its table's stretches as well as its
 * distances, and the map of ld_hashmap_create rekeys; one of the caller's
 * key notes it skipped. */
#define FOLD_FILL 1537
#define FOLD_RUN  1200

static void test_a_shrink_past_the_shift_bound_rekeys(void) {
    know_keys();
    hash_kind = HASH_KNOWN_KEYS;
    for (int keyed = 0; keyed < 2; keyed++) {
        draws = known_given = 0;
        known_draws = 1;
        ld_hashmap map = keyed ? ld_hashmap_create_keyed(known_keys[0]) : ld_hashmap_create();
        TEST_REQUIRE(set_keys(&map, "f", 0, FOLD_FILL));
        TEST_REQUIRE(set_keys(&map, "w", 0, FOLD_RUN));
        TEST_REQUIRE_EQ(map.capacity, (size_t)4096);
        TEST_REQUIRE(same_key(map.hash_key, known_keys[0]));
        TEST_ASSERT_EQ(table_longest(&map), (size_t)0);
        TEST_ASSERT_EQ(rekeys_of(&map) + skipped_of(&map), (size_t)0);
        char buf[16];
        for (uintptr_t n = 0; n < FOLD_FILL; n++)
            TEST_REQUIRE(ld_hashmap_remove(&map, numbered_key(buf, sizeof buf, "f", n), NULL));

        TEST_ASSERT_OK(ld_hashmap_shrink(&map));
        TEST_ASSERT_EQ(map.capacity, (size_t)2048);
        TEST_ASSERT(map.rekey_spent);
        if (keyed) {
            TEST_ASSERT_EQ(skipped_of(&map), (size_t)1);
            TEST_ASSERT_EQ(rekeys_of(&map), (size_t)0);
            TEST_ASSERT_EQ(table_longest(&map), (size_t)1);
            TEST_ASSERT_EQ(table_stretch(&map), (size_t)FOLD_RUN - 1);
            TEST_ASSERT_EQ(draws, (size_t)0);
        } else {
            TEST_ASSERT_EQ(rekeys_of(&map), (size_t)1);
            TEST_ASSERT_EQ(skipped_of(&map), (size_t)0);
            TEST_ASSERT(!same_key(map.hash_key, known_keys[0]));
            TEST_ASSERT(table_stretch(&map) <= LD_HASHMAP_SHIFT_BOUND / 2);
            TEST_ASSERT_EQ(draws, (size_t)2);
        }
        TEST_ASSERT_EQ(keys_not_found(&map, "w", FOLD_RUN), (size_t)0);
        ld_hashmap_check(&map);
        ld_hashmap_destroy(&map);
    }
}

/* A rekey the shrink calls for that cannot have its key is skipped: the
 * shrink succeeds, with the smaller table, past the bound, its rekey
 * spent and counted skipped. */
static void test_a_shrink_whose_rekey_cannot_have_its_key_succeeds(void) {
    know_keys();
    hash_kind = HASH_KNOWN_KEYS;
    known_draws = 1;
    ld_hashmap map = ld_hashmap_create();
    TEST_REQUIRE(set_keys(&map, "f", 0, 200));
    TEST_REQUIRE(set_keys(&map, "z", 0, 96));
    char buf[16];
    for (uintptr_t n = 0; n < 200; n++) TEST_REQUIRE(ld_hashmap_remove(&map, numbered_key(buf, sizeof buf, "f", n), NULL));
    refuse_draws = true;
    TEST_ASSERT_OK(ld_hashmap_shrink(&map));
    TEST_ASSERT_EQ(map.capacity, (size_t)128);
    TEST_ASSERT_EQ(rekeys_of(&map), (size_t)0);
    TEST_ASSERT_EQ(skipped_of(&map), (size_t)1);
    TEST_ASSERT(map.rekey_spent);
    TEST_ASSERT(same_key(map.hash_key, known_keys[0]));
    TEST_ASSERT_EQ(tables_live(), (size_t)1);   /* the rekey's table given back */
    TEST_ASSERT_EQ(keys_not_found(&map, "z", 96), (size_t)0);
    ld_hashmap_check(&map);
    refuse_draws = false;
    ld_hashmap_destroy(&map);
}

/* ========================================================================
 * The reserve
 * ======================================================================== */

/* A byte map of ld_bytemap_create, reserved for 1,000 keys, has a table of
 * 2,048 slots, and its key from the kernel, here one known. Keys that pile
 * up under it, "x" and four bytes, NULs among them, take the longest
 * distance past the bound of 2,048 slots, 86, at the 88th: that set
 * rekeys, in a new table of the same 2,048 slots, the one table any set
 * after the reserve allocates, and frees the reserve's. The other 912
 * keys allocate no table, as the table's rekey is spent and they fit. */
static void test_a_reserved_table_rekeys_once_and_grows_no_more(void) {
    know_keys();
    hash_kind = HASH_KNOWN_KEYS;
    known_draws = 1;
    ld_bytemap map = ld_bytemap_create(LD_KEYS_BORROWED);
    TEST_REQUIRE_OK(ld_bytemap_reserve(&map, 1000));
    TEST_REQUIRE_EQ(map.capacity, (size_t)2048);
    TEST_REQUIRE(same_key(map.hash_key, known_keys[0]));
    TEST_ASSERT_EQ(ld_hashmap_probe_bound(2048), (size_t)86);
    static uint8_t keys[1000][5];
    size_t made = tables_made;
    const ld_bytemap_entry *reserved = map.entries;
    for (uint32_t n = 0; n < 1000; n++) {
        keys[n][0] = 'x';
        for (int b = 0; b < 4; b++) keys[n][1 + b] = (uint8_t)(n >> (8 * b));
        bool added = false;
        TEST_REQUIRE_PTR_OK(ld_bytemap_insert(&map, keys[n], 5, &added));
        TEST_REQUIRE(added);
        if (n == 86) {
            TEST_ASSERT_EQ(rekeys_of(&map), (size_t)0);
            TEST_ASSERT(map.entries == reserved);
            TEST_ASSERT_EQ(map.longest, (size_t)86);
        }
        if (n == 87) {
            TEST_ASSERT_EQ(rekeys_of(&map), (size_t)1);
            TEST_ASSERT(map.entries != reserved);
            TEST_ASSERT(!same_key(map.hash_key, known_keys[0]));
        }
    }
    TEST_ASSERT_EQ(map.capacity, (size_t)2048);
    TEST_ASSERT_EQ(tables_made, made + 1);   /* the rekey's, and no other */
    TEST_ASSERT_EQ(tables_live(), (size_t)1);
    TEST_ASSERT_EQ(rekeys_of(&map), (size_t)1);
    TEST_ASSERT(map.longest < 40);
    for (uint32_t n = 0; n < 1000; n++) TEST_ASSERT(ld_bytemap_contains(&map, keys[n], 5));
    ld_bytemap_check(&map);
    ld_bytemap_destroy(&map);
}

/* The same in a map of the caller's key, of copied keys: the rekey is
 * skipped, once, as the caller's key is never replaced, so the reserve's
 * table is the only one, and the keys stay piled up in it. */
static void test_a_reserved_table_of_the_callers_key_allocates_nothing_more(void) {
    know_keys();
    hash_kind = HASH_KNOWN_KEYS;
    ld_bytemap map = ld_bytemap_create_keyed(known_keys[0], 0);
    TEST_REQUIRE_OK(ld_bytemap_reserve(&map, 200));
    TEST_REQUIRE_EQ(map.capacity, (size_t)512);
    size_t made = tables_made;
    const ld_bytemap_entry *reserved = map.entries;
    uint8_t key[5] = { 'x', 0, 0, 0, 0 };
    for (uint32_t n = 0; n < 200; n++) {
        key[1] = (uint8_t)n;
        key[2] = (uint8_t)(n >> 8);
        TEST_REQUIRE_OK(ld_bytemap_set(&map, key, sizeof key, NULL));
    }
    TEST_ASSERT(map.entries == reserved);
    TEST_ASSERT_EQ(tables_made, made);
    TEST_ASSERT_EQ(skipped_of(&map), (size_t)1);
    TEST_ASSERT_EQ(map.longest, (size_t)199);
    TEST_ASSERT_EQ(draws, (size_t)0);
    ld_bytemap_check(&map);
    ld_bytemap_destroy(&map);
}

int main(int argc, char **argv, char **envp) {
    (void)envp;
    test_init(argc, argv);

    TEST_RUN(test_the_bound_grows_by_two_with_each_doubling);
    TEST_RUN(test_the_shift_bound_is_the_same_at_every_capacity);
    TEST_RUN(test_random_keys_stay_far_below_the_bound);
    TEST_RUN(test_the_longest_distance_is_kept);

    TEST_RUN(test_a_known_key_makes_the_map_rekey);
    TEST_RUN(test_a_rekey_under_a_limit_it_holds_just_at);
    TEST_RUN(test_a_second_known_key_waits_for_the_next_table);
    TEST_RUN(test_a_rekey_comes_once_for_each_table);
    TEST_RUN(test_a_clear_does_not_give_the_table_its_rekey_again);
    TEST_RUN(test_a_map_of_the_callers_key_never_rekeys);
    TEST_RUN(test_a_rekey_without_its_table_is_skipped);
    TEST_RUN(test_a_rekey_without_its_key_is_skipped);

    TEST_RUN(test_a_run_of_known_keys_makes_the_map_rekey);
    TEST_RUN(test_a_stretch_made_a_key_at_a_time_makes_the_map_rekey);
    TEST_RUN(test_a_growth_from_a_spent_table_finds_the_stretch_it_keeps);

    TEST_RUN(test_a_shrink_past_the_probe_bound_rekeys);
    TEST_RUN(test_a_shrink_past_the_bound_with_the_callers_key_is_skipped);
    TEST_RUN(test_a_shrink_past_the_shift_bound_rekeys);
    TEST_RUN(test_a_shrink_whose_rekey_cannot_have_its_key_succeeds);

    TEST_RUN(test_a_reserved_table_rekeys_once_and_grows_no_more);
    TEST_RUN(test_a_reserved_table_of_the_callers_key_allocates_nothing_more);

    return test_main();
}
