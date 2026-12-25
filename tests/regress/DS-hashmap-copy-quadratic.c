/*
 * DS-hashmap-copy-quadratic — copying an ld_hashmap into another by
 * iterating it, setting each key it gives in the second, must cost no
 * more than inserting the same keys in random order.
 *
 * Every map hashed alike, with FNV-1a and no key, so ld_hashmap_iterate
 * gave a map's keys in the order of their home slots in any other map,
 * and setting them in a second map filled its table from one end. While
 * the second table was smaller than the first, the first's keys came to
 * it in two runs over the same slots, and the second run's keys found
 * those slots full and walked on past each other. At a load near 0.6 that
 * cost hundreds of probes an insert, where random order costs about
 * three, with no one choosing the keys. Each map now hashes under a key of
 * its own, so the order of one map's slots is a random order in another.
 *
 * The program sets 80,000 keys in a map in random order, which leaves
 * them at a load of 0.61 in its 131,072 slots, copies that map into a new
 * one by iterating it, and counts the probes of both from the distances
 * of the entries: the copy must cost no more than twice what the first
 * map's inserts did. A build with LD_PARANOID checks a map as each set
 * returns, in time in proportion to its table, so that 80,000 keys would
 * take minutes there: it sets 5,000, at the same load of the 8,192 slots
 * they end in.
 */

#include "test.h"
#include <lightc/format.h>
#include <lightc/print.h>
#include <lightc/random.h>
#include <lightdata/hashmap.h>

#ifdef LD_PARANOID
#define KEYS     5000
#define SLOTS    8192
#else
#define KEYS     80000
#define SLOTS    131072        /* the table they end in */
#endif
#define KEY_SIZE 8             /* "c", 5 digits and the NUL */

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
static bool metered_set(ld_hashmap *map, meter *m, const char *key, void *value) {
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
static size_t meter_total(const ld_hashmap *map, const meter *m) {
    return m->probes + distance_sum(map) - m->since;
}

/* --- The keys, in random order --- */

static char keys[KEYS][KEY_SIZE];

/* splitmix64, from a seed of the kernel's random pool: the order of the
 * keys, different on each run. */
static uint64_t splitmix_state;
static uint64_t splitmix_next(void) {
    uint64_t z = (splitmix_state += 0x9e3779b97f4a7c15u);
    z = (z ^ (z >> 30)) * 0xbf58476d1ce4e5b9u;
    z = (z ^ (z >> 27)) * 0x94d049bb133111ebu;
    return z ^ (z >> 31);
}

/* keys: "c00000" to "c79999", or to "c04999", shuffled by Fisher and Yates. */
static bool make_keys(void) {
    if (lc_is_err(lc_random_bytes(&splitmix_state, sizeof splitmix_state))) return false;
    for (size_t i = 0; i < KEYS; i++) {
        lc_format f = lc_format_start(keys[i], KEY_SIZE);
        lc_format_add_text(&f, "c");
        lc_format_add_unsigned_padded(&f, i, 5, '0');
        lc_format_finish(&f);
    }
    for (size_t i = KEYS - 1; i > 0; i--) {
        size_t j = (size_t)(splitmix_next() % (i + 1));
        char swap[KEY_SIZE];
        for (size_t b = 0; b < KEY_SIZE; b++) swap[b] = keys[i][b];
        for (size_t b = 0; b < KEY_SIZE; b++) keys[i][b] = keys[j][b];
        for (size_t b = 0; b < KEY_SIZE; b++) keys[j][b] = swap[b];
    }
    return true;
}

/* --- The copy --- */

typedef struct {
    ld_hashmap *map;
    meter       meter;
    bool        failed;
} copy;

static bool copy_one(const char *key, void *value, void *user_data) {
    copy *c = user_data;
    if (!metered_set(c->map, &c->meter, key, value)) {
        c->failed = true;
        return false;
    }
    return true;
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

static void test_a_copy_by_iteration_costs_what_random_order_does(void) {
    TEST_REQUIRE(make_keys());

    ld_hashmap first = ld_hashmap_create();
    meter m = {0, 0};
    bool set = true;
    for (uintptr_t i = 0; i < KEYS && set; i++) set = metered_set(&first, &m, keys[i], (void *)(i + 1));
    TEST_REQUIRE(set);
    TEST_REQUIRE_EQ(ld_hashmap_count(&first), (size_t)KEYS);
    TEST_REQUIRE_EQ(first.capacity, (size_t)SLOTS);
    size_t random_order = meter_total(&first, &m);

    ld_hashmap second = ld_hashmap_create();
    copy c = { &second, {0, 0}, false };
    ld_hashmap_iterate(&first, copy_one, &c);
    TEST_REQUIRE(!c.failed);
    TEST_REQUIRE_EQ(ld_hashmap_count(&second), (size_t)KEYS);
    size_t copied = meter_total(&second, &c.meter);

    if (copied > 2 * random_order) {
        print_probes("the first map, in random order", random_order);
        print_probes("its copy, by iterating it", copied);
    }
    TEST_ASSERT(copied <= 2 * random_order);

    /* The copy holds each key with its value, as the first map does. */
    size_t right = 0;
    for (uintptr_t i = 0; i < KEYS; i++) {
        void *in_first = NULL, *in_second = NULL;
        right += ld_hashmap_find(&first, keys[i], &in_first) && ld_hashmap_find(&second, keys[i], &in_second) &&
                 in_first == (void *)(i + 1) && in_second == in_first;
    }
    TEST_ASSERT_EQ(right, (size_t)KEYS);

    ld_hashmap_destroy(&second);
    ld_hashmap_destroy(&first);
}

int main(int argc, char **argv, char **envp) {
    (void)envp;
    test_init(argc, argv);
    TEST_RUN(test_a_copy_by_iteration_costs_what_random_order_does);
    return test_main();
}
