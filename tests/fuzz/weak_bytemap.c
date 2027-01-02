/*
 * weak_bytemap — model_bytemap, over a map whose hash piles keys up, or
 * lays them out along a run.
 *
 * This is tests/fuzz/model_bytemap.c, which it includes: the same model,
 * checks and input format, over the same corpus, tests/fuzz/corpus/bytemap/.
 * Only the map's hash differs, as weak_hashmap's does for model_hashmap:
 * the hosted lane links this target alone with the linker's --wrap for
 * ld_siphash13, so the map, built as it always is, hashes through
 * weak_hash below. Under a map key whose first byte is even:
 *
 *   - a key of even length, of any bytes, NULs among them, has the low 24
 *     bits of its hash zero, so home slot 0 in every table of up to 2^24
 *     slots: the keys "k" and a byte, the FILL keys of 4 bytes and the
 *     long keys of 64 + 8n bytes all pile up there;
 *   - a key of odd length of 3 bytes or more whose first byte is 'r' has
 *     for the low 24 bits of its hash the low 7 bits of its second byte,
 *     then those of its third: so such keys set in the order of those
 *     numbers lay out a run, each in its home slot.
 *
 * Every other key, and every key under a map key whose first byte is odd,
 * hashes as SipHash-1-3 does. The first map of each input has the key 00
 * 01 .. 0f, whose first byte is even; a map of ld_bytemap_create piles or
 * not as the key it takes says, and so does each key a rekey takes. So an
 * input that sets a hundred keys or so takes a table past the probe bound,
 * after a RESERVE too, which then rekeys, the one table a set after a
 * reserve may allocate: model_bytemap's check that a set with room in the
 * table moves it only with a rekey holds it to that. ld_bytemap_check,
 * which the lane's LD_PARANOID calls after every change, finds every
 * invariant, those of both bounds among them, and each entry's hash the
 * wrapped one of its key's bytes, a borrowed key's too.
 *
 * It wraps ld_bytemap_destroy and ld_bytemap_shrink too, as weak_hashmap
 * wraps ld_hashmap's, to add up the rekeys made and skipped of each map,
 * and prints the totals to stderr when the process ends, so a run over the
 * corpus shows that the map rekeyed.
 */
#define TARGET "weak_bytemap"
#include "model_bytemap.c"

#include "../../src/internal.h"   /* ld_hashmap_rekeys */

#define PILE_MASK (((uint64_t)1 << 24) - 1)

uint64_t  __real_ld_siphash13(const uint8_t key[16], const void *data, size_t length);
uint64_t  __wrap_ld_siphash13(const uint8_t key[16], const void *data, size_t length);
void      __real_ld_bytemap_destroy(ld_bytemap *map);
void      __wrap_ld_bytemap_destroy(ld_bytemap *map);
lc_result __real_ld_bytemap_shrink(ld_bytemap *map);
lc_result __wrap_ld_bytemap_shrink(ld_bytemap *map);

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

void __wrap_ld_bytemap_destroy(ld_bytemap *map) {
    size_t skipped;
    rekeys_made += ld_hashmap_rekeys(map, &skipped);
    rekeys_skipped += skipped;
    maps_destroyed++;
    __real_ld_bytemap_destroy(map);
}

static size_t shrinks_made;

lc_result __wrap_ld_bytemap_shrink(ld_bytemap *map) {
    size_t skipped;
    size_t made = ld_hashmap_rekeys(map, &skipped);
    uint64_t generation = map->generation;
    lc_result r = __real_ld_bytemap_shrink(map);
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
