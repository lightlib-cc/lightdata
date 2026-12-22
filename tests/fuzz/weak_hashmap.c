/*
 * weak_hashmap — model_hashmap, over a map whose hash piles keys up, or
 * lays them out along a run.
 *
 * This is tests/fuzz/model_hashmap.c, which it includes: the same model,
 * checks and input format, over the same corpus, tests/fuzz/corpus/hashmap/.
 * Only the map's hash differs. The hosted lane links this target alone
 * with the linker's --wrap for ld_siphash13, so the map, built as it
 * always is, hashes through weak_hash below. Under a map key whose first
 * byte is even, as keys chosen by one who knows the map's key could:
 *
 *   - a string of even length has the low 24 bits of its hash zero, so it
 *     has home slot 0 in every table of up to 2^24 slots;
 *   - a string of odd length of 3 bytes or more whose first is 'r' has
 *     for the low 24 bits of its hash the low 7 bits of its second byte,
 *     then those of its third: a number below 2^14, its home slot in every
 *     table of more slots, up to 2^24. So such strings set in the order of
 *     those numbers lay out a run, each in its home slot.
 *
 * Every other string, and every string under a key whose first byte is
 * odd, hashes as SipHash-1-3 does. The piled strings, those of the run and
 * the others share the runs from slot 0.
 *
 * The first map of each input has the key 00 01 .. 0f, whose first byte
 * is even. A map of ld_hashmap_create piles or not as the key it takes
 * from the kernel says, and so does each key a rekey takes. So an input
 * that sets a hundred keys or so takes a table of 128 slots or more past
 * the probe bound, and one that sets more than 1,152 strings of a run, and
 * one more of the run's first home slot, or of the home slots 0, 0, 1, 2
 * and on, past the shift bound (<lightdata/hashmap.h>, "The probe bound,
 * and the shift bound"): a map of ld_hashmap_create rekeys, and its keys
 * spread out or pile up again as its new key says, and a map of
 * ld_hashmap_create_keyed counts the rekey skipped, each table at most
 * once. model_hashmap's checks must hold all the same: the model, which
 * hashes as it always does, finds no difference; ld_hashmap_check, which
 * the lane's LD_PARANOID calls after every change, finds every invariant,
 * those of both bounds among them, and each entry's hash the wrapped one
 * of its string; and check_key finds a map of the caller's key with the
 * caller's key still. tests/fuzz/seeds.sh has inputs of both runs.
 *
 * It wraps ld_hashmap_destroy too, to add up the rekeys made and skipped
 * of each map as it is destroyed, and prints the totals to stderr when
 * the process ends, so a run over the corpus shows that the map rekeyed;
 * and ld_hashmap_shrink, which counts a map's rekeys anew from its new
 * table, so that those made and skipped before a shrink that changed the
 * table are added up as it returns. A shrink places the keys in a smaller
 * table, where a pile or a run may pass a bound it did not pass in the
 * larger one, which rekeys or counts the rekey skipped as a growth does.
 */
#define TARGET "weak_hashmap"
#include "model_hashmap.c"

#include "../../src/internal.h"   /* ld_hashmap_rekeys */

#define PILE_MASK (((uint64_t)1 << 24) - 1)

uint64_t __real_ld_siphash13(const uint8_t key[16], const void *data, size_t length);
uint64_t __wrap_ld_siphash13(const uint8_t key[16], const void *data, size_t length);
void     __real_ld_hashmap_destroy(ld_hashmap *map);
void     __wrap_ld_hashmap_destroy(ld_hashmap *map);
lc_result __real_ld_hashmap_shrink(ld_hashmap *map);
lc_result __wrap_ld_hashmap_shrink(ld_hashmap *map);

static uint64_t weak_hash(const uint8_t key[16], const void *data, size_t length) {
    uint64_t hash = __real_ld_siphash13(key, data, length);
    const uint8_t *bytes = data;
    if ((key[0] & 1) != 0) return hash;
    if (length % 2 == 0) return hash & ~PILE_MASK;
    if (length >= 3 && bytes[0] == 'r')
        return (hash & ~PILE_MASK) | ((uint64_t)(bytes[1] & 0x7f) << 7) | (uint64_t)(bytes[2] & 0x7f);
    return hash;
}

uint64_t __wrap_ld_siphash13(const uint8_t key[16], const void *data, size_t length) {
    return weak_hash(key, data, length);
}

static size_t maps_destroyed, rekeys_made, rekeys_skipped;

void __wrap_ld_hashmap_destroy(ld_hashmap *map) {
    size_t skipped;
    rekeys_made += ld_hashmap_rekeys(map, &skipped);
    rekeys_skipped += skipped;
    maps_destroyed++;
    __real_ld_hashmap_destroy(map);
}

static size_t shrinks_made;

lc_result __wrap_ld_hashmap_shrink(ld_hashmap *map) {
    size_t skipped;
    size_t made = ld_hashmap_rekeys(map, &skipped);
    uint64_t generation = map->generation;
    lc_result r = __real_ld_hashmap_shrink(map);
    if (map->generation != generation) {
        rekeys_made += made;
        rekeys_skipped += skipped;
        shrinks_made++;
    }
    return r;
}

[[gnu::destructor]]
static void print_totals(void) {
    fprintf(stderr, "%s: %zu maps destroyed and %zu tables shrunk, with %zu rekeys made and %zu skipped\n", TARGET,
            maps_destroyed, shrinks_made, rekeys_made, rekeys_skipped);
}
