/*
 * DS-hashmap-unkeyed — inserting keys into an ld_hashmap must cost near
 * the expected number of probes whatever the keys are, as long as the
 * map's key is secret: keys found to share a home slot under some known
 * hash cost what random keys do.
 *
 * The map hashed every string with FNV-1a, which has no key, so a key's
 * home slot was the same in every map of every program, and known before
 * the key was given to the map. Keys that share their home slot each walk
 * past all those before them, so the cost of inserting n of them grew as
 * n squared, where random keys cost a few probes each: the cost of the
 * inserts depended on the keys chosen. Each map now hashes with
 * SipHash-1-3 under a key of its own, from the kernel's random pool, so
 * keys that share a home slot under FNV-1a land as any keys do.
 *
 * The program finds, while it runs, 4,096 keys whose FNV-1a hashes have
 * the same low 13 bits, so that they share their home slot in every table
 * of up to 8,192 slots, the size the map grows to as it takes them. It
 * sets them in one map and 4,096 random keys in another, counting the
 * probes of the inserts from the distances of the entries, and the first
 * must cost no more than twice what the second does.
 */

#include "test.h"
#include <lightc/print.h>
#include <lightc/random.h>
#include <lightdata/hashmap.h>

#define KEYS     4096
#define LOW_BITS 13            /* a table of 2^13 slots holds 4,096 keys */
#define DIGITS   6             /* of a key found: "u" and 6 digits */
#define HEX      14            /* of a random key: "r" and 14 hex digits */
#define KEY_SIZE 16            /* the longer, with its NUL */

/* --- The probes of a map's inserts, from its entries' distances --- */

/* The sum of the distances of the map's entries from their home slots:
 * from the low bits of an entry's hash on to its slot, round the end of
 * the table. */
static size_t distance_sum(const ld_hashmap *map) {
    size_t sum = 0;
    for (size_t i = 0; i < map->capacity; i++)
        if (map->entries[i].key != NULL) sum += (i - (size_t)map->entries[i].hash) & (map->capacity - 1);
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
} meter;

/* Set a new key, counting its probes: false when the set failed, or when
 * the map grew where the program did not expect it to, which a change of
 * the map's rule of growth would make, and this program must follow. */
static bool metered_set(ld_hashmap *map, meter *m, const char *key) {
    /* The map grows before one more entry would fill more than 3/4 of
     * its slots. */
    bool grows = map->capacity == 0 || map->count + 1 > map->capacity - map->capacity / 4;
    size_t capacity = map->capacity;
    if (grows) m->probes += distance_sum(map) - m->since;
    if (lc_is_err(ld_hashmap_set(map, key, NULL))) return false;
    if ((map->capacity != capacity) != grows) return false;
    if (grows) m->since = distance_sum(map);
    m->probes++;
    return true;
}

/* The probes of every set so far. */
static size_t meter_total(const ld_hashmap *map, const meter *m) {
    return m->probes + distance_sum(map) - m->since;
}

/* --- Keys --- */

/* FNV-1a, 32 bits, as src/containers.c hashed keys before each map had a
 * key of its own: the offset basis, then for each byte an xor and a
 * multiplication by the FNV prime, modulo 2^32. */
#define FNV1A_BASIS 2166136261u
static uint32_t fnv1a_byte(uint32_t hash, char byte) {
    return (hash ^ (uint8_t)byte) * 16777619u;
}

static const char digit_chars[64] = "0123456789ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz-_";

static char found[KEYS][KEY_SIZE];
static char random_keys[KEYS][KEY_SIZE];

/*
 * Fill found with keys "u" and 6 digits whose FNV-1a hashes have their low
 * LOW_BITS bits 0: every key in turn, counting in base 64, with the hash
 * of each prefix kept, so a key costs one step of the hash. Some 2^13
 * keys are tried for each one found. False when the keys ran out first.
 */
static bool find_keys(void) {
    const uint32_t mask = ((uint32_t)1 << LOW_BITS) - 1;
    uint8_t digit[DIGITS] = {0};
    uint32_t prefix[DIGITS];     /* prefix[i]: the hash of "u" and the digits before i */
    prefix[0] = fnv1a_byte(FNV1A_BASIS, 'u');
    for (int i = 1; i < DIGITS; i++) prefix[i] = fnv1a_byte(prefix[i - 1], digit_chars[0]);

    size_t count = 0;
    while (count < KEYS) {
        for (int last = 0; last < 64 && count < KEYS; last++) {
            if ((fnv1a_byte(prefix[DIGITS - 1], digit_chars[last]) & mask) != 0) continue;
            char *key = found[count++];
            key[0] = 'u';
            for (int i = 0; i < DIGITS - 1; i++) key[1 + i] = digit_chars[digit[i]];
            key[DIGITS] = digit_chars[last];
            key[DIGITS + 1] = '\0';
        }
        /* The next value of the digits before the last. */
        int i = DIGITS - 2;
        while (i >= 0 && ++digit[i] == 64) digit[i--] = 0;
        if (i < 0) return false;
        for (int j = i; j < DIGITS - 1; j++) prefix[j + 1] = fnv1a_byte(prefix[j], digit_chars[digit[j]]);
    }
    return true;
}

/* Fill random_keys with "r" and 14 random hex digits each: 56 bits, so
 * two of the 4,096 are the same once in some 10^10 runs, which then fails
 * the count below. */
static bool make_random_keys(void) {
    for (size_t n = 0; n < KEYS; n++) {
        char *key = random_keys[n];
        key[0] = 'r';
        if (lc_is_err(lc_random_hex(key + 1, HEX))) return false;
        key[1 + HEX] = '\0';
    }
    return true;
}

/* The probes of setting keys[0..KEYS) in a new map, in order, or 0 when a
 * set failed, or the map does not hold KEYS keys after. */
static size_t insert_probes(char (*keys)[KEY_SIZE]) {
    ld_hashmap map = ld_hashmap_create();
    meter m = {0, 0};
    for (size_t i = 0; i < KEYS; i++) {
        if (!metered_set(&map, &m, keys[i])) {
            ld_hashmap_destroy(&map);
            return 0;
        }
    }
    size_t probes = ld_hashmap_count(&map) == KEYS ? meter_total(&map, &m) : 0;
    ld_hashmap_destroy(&map);
    return probes;
}

static void print_probes(const char *what, size_t probes) {
    _test_print_text("  ");
    _test_print_text(what);
    _test_print_text(": ");
    lc_print_unsigned(TEST_FD, probes);
    _test_print_text(" probes for ");
    lc_print_unsigned(TEST_FD, KEYS);
    _test_print_text(" keys\n");
}

static void test_keys_of_one_home_slot_under_fnv1a_cost_what_random_keys_do(void) {
    TEST_REQUIRE(find_keys());
    TEST_REQUIRE(make_random_keys());

    size_t colliding = insert_probes(found);
    size_t random = insert_probes(random_keys);
    TEST_REQUIRE(colliding != 0 && random != 0);
    if (colliding > 2 * random) {
        print_probes("keys of one home slot under FNV-1a", colliding);
        print_probes("random keys", random);
    }
    TEST_ASSERT(colliding <= 2 * random);
}

int main(int argc, char **argv, char **envp) {
    (void)envp;
    test_init(argc, argv);
    TEST_RUN(test_keys_of_one_home_slot_under_fnv1a_cost_what_random_keys_do);
    return test_main();
}
