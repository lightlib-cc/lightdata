/*
 * bytemap.c — the one hash table of lightdata: ld_bytemap, keys of any
 * bytes, and ld_hashmap, the same map with keys as C strings.
 *
 * <lightdata/hashmap.h> makes ld_hashmap the type ld_bytemap is, and its
 * functions are each a few lines at the end of this file over the same
 * code as ld_bytemap's: the key's length taken with lc_string_length, and
 * the name the program called, ld_hashmap_ or ld_bytemap_, chosen for the
 * traps that name it. So there is one table, one probe, one placement and
 * one checker to audit, and the two names differ only in how a key comes
 * in and what a trap says.
 */

#include <lightdata/bytemap.h>
#include <lightdata/hashmap.h>
#include <lightc/allocator.h>
#include <lightc/random.h>
#include <lightc/string.h>

#include "internal.h"

/* ========================================================================
 * The map — Robin Hood open addressing
 *
 * Each map hashes its keys with SipHash-1-3 under a key of its own, for
 * the reasons <lightdata/bytemap.h> gives: where a key lands looks random
 * to whoever does not know the map's key, so the cost of an operation
 * does not depend on the keys chosen, and two maps place the same keys
 * differently. The hash is of a key's bytes, all of them, and SipHash
 * takes the length into its last block, so two keys of different lengths
 * hash apart however their bytes agree; and a probe compares the length
 * before the bytes. The hash is 64 bits, and each entry caches it, with its
 * key's length. A key's home slot is the hash's low bits, as many as the
 * table has slots, a power of two; slot indexes and distances are size_t.
 * An entry's distance, how many slots past its home slot it lies, is not
 * stored: it is its slot's index less its hash, modulo the capacity
 * (map_distance), so an entry moved back a slot is one nearer home with no
 * field to change.
 *
 * A probe compares an entry's hash with the key's, then its length, then
 * its bytes: so no probe scans a key for its end, and only an entry of
 * the same 64-bit hash and length has its bytes read.
 *
 * Keys. A key is at most LD_BYTEMAP_KEY_MAX bytes, and its bytes do not
 * run past the end of the address space: a set or an insert refuses any
 * other with LC_ERR_INVAL before it reads a byte (map_key_fits), and a
 * lookup finds nothing for one, as no entry holds it. So length + 1, a
 * copy's size, never wraps, and every entry's length is at most the
 * maximum. A map of copied keys holds, in each entry, a block of its
 * allocator's of length + 1 bytes: the key's bytes and a NUL, written
 * after them, which is no part of the key. A map of borrowed keys holds
 * the caller's pointer, and never writes, frees or wipes the bytes there;
 * it reads them as a map of copied keys reads its copies: in a probe that
 * meets an entry of the key's hash and length, at a rekey, which hashes
 * every key again, and in the checker. Every key pointer the map holds is
 * not NULL, so a slot whose key is NULL is empty: a copy is a block; a key
 * of length 0 is the empty key whatever its pointer, NULL included, and
 * each ld_bytemap_ function that takes a key puts map_empty_key in its
 * place (map_span), so a map of borrowed keys holds that pointer for it;
 * and those functions refuse a NULL key of a length above 0, reading
 * nothing. They do not declare key nonnull, so the compiler keeps the
 * test. ld_hashmap_'s functions do: a NULL C string is undefined there.
 *
 * The table and the keys' copies come from the map's allocator, the one
 * it was made with, which it keeps through destroy. A table of capacity
 * slots was allocated with exactly capacity * sizeof an entry bytes, and a
 * key's copy with its length + 1, which its entry keeps: those are the
 * old sizes each free passes, as lightc's allocator asks. Its tables are
 * allocated zeroed, which every kind of allocator does.
 *
 * Two invariants bound the arithmetic below, beside the checks in
 * ld_hashmap_grown_size and map_room_for:
 *   - A table of capacity slots was allocated, so capacity * sizeof an
 *     entry fits in a size_t, and capacity is far below SIZE_MAX.
 *   - count stays at most 3/4 of capacity, as only a set or an insert of a
 *     key the map does not hold adds an entry, and it grows the table
 *     first when it must, and a reserve and a shrink make a table that
 *     holds the entries so. So count + 1 does not wrap, every table has
 *     an empty slot, and each walk along the slots below meets one, or
 *     stops sooner, within capacity steps: a distance is below capacity.
 *
 * A set of a key the map holds looks for it before anything else, and
 * replaces its value in its slot, and in a map of borrowed keys its
 * pointer, which points to the same bytes: it copies, allocates and moves
 * nothing, so it cannot fail, and leaves the generation where it was; an
 * insert that finds its key changes nothing at all. A set or an insert of
 * a key the map does not hold makes each allocation it needs, and takes
 * the map's key when it has none, before it changes the map, so a failure
 * of any of them leaves the map as it was.
 *
 * The limits. key_bytes is the sum of length + 1 over the entries of a map
 * of copied keys, the size of each key's copy, which an add adds to and
 * each removal takes from, and 0 in a map of borrowed keys; so the map
 * holds capacity * sizeof an entry + key_bytes bytes of its allocator's,
 * which the checker sums again. A set or an insert of a new key looks at
 * the limits before it allocates anything, with the table it will have,
 * the larger one when it grows (map_within_limits): count + 1 entries
 * against max_count, and that table's bytes, key_bytes and the new copy's,
 * if any, against max_bytes, a sum that saturates at SIZE_MAX rather than
 * wrap, and so passes every limit but LD_NO_LIMIT. A reserve looks at them
 * the same way, with count + n entries and the table it would allocate.
 * Nothing else makes the map hold more: a rekey's table is of the size it
 * replaces, and a shrink's smaller, so neither looks at them.
 *
 * The longest distance. longest is at least the distance of every entry:
 * each write of an entry into a slot, by map_place, gives the distance it
 * writes, and the most of them is kept. A growth, a reserve, a shrink and
 * a rekey place every entry anew, into a table of no entries, and longest
 * is then the most of those, the table's own; clear empties the table and
 * sets it to 0. A removal moves entries back, each a slot nearer home, and
 * leaves longest as it was: an upper bound, not the table's own, which a
 * probe needs no more than. Where a set of a new key takes it past the
 * probe bound, map_bound_passed rekeys the map, or counts it skipped, once
 * for each table: rekey_spent says the table did, and only a growth, a
 * reserve or a shrink, which make a new table, set it back. So a rekey, at
 * a cost in proportion to the table, comes at most once for each of
 * those, whose own cost is of the same order, whatever keys are set. A
 * rekey moves every entry, and comes only in a set or an insert of a key
 * the map does not hold, a reserve or a shrink, which no pass allows:
 * never inside a pass.
 *
 * The stretches. A stretch is a run of entries in consecutive slots, each
 * past its home slot, with an entry in its home slot or an empty slot on
 * either side. A removal moves back the entries after its slot up to an
 * empty slot or one in its home slot: those of one stretch. A set of a new
 * key moves on the entries from where its probe stopped up to the next
 * empty slot, and leaves each of them, and itself unless it lies in its
 * home slot, past its home, in the one stretch that ends at that empty
 * slot. So the work of each is that of a stretch, and the stretches are
 * held to the shift bound, LD_HASHMAP_SHIFT_BOUND, as distances are to the
 * probe bound: a set of a new key that leaves a stretch longer than it
 * takes the map's key as known (map_stretch_past), and calls for the
 * table's rekey, the same one the probe bound calls for. Only a set of a
 * new key makes a stretch longer, as a removal splits or shortens the one
 * it moves, and a clear leaves none; a shrink makes a new table, whose
 * stretches it measures ("The shrink", below). A growth, and a reserve,
 * place every entry anew into a larger table, and need no look at its
 * stretches while the old table's rekey was not spent. An entry lies past
 * its home slot just when an entry of a home slot before its own is
 * carried into its slot, and how many are carried into each slot of a
 * run, which starts after an empty slot, depends only on how many entries
 * have each slot of it for their home. Under the same hash, slot j of the
 * old table, of c slots, is home to the entries of slots j, j + c, j + 2c
 * and on of the new one, of a power of two times c; so along a stretch of
 * the new table, folded onto the old, each slot is home to as many
 * entries or more, as many or more are carried into each, and the old
 * table had a stretch at least as long there. A run of the new table holds
 * no more entries than the old table did, at most 3c/4, so it is shorter
 * than c, and no slot is folded onto twice. When the old table's rekey was
 * spent, a growth or a reserve walks the new table for a stretch past the
 * bound (map_move_to). A rekey spends the table's turn, whatever
 * stretches it leaves. So, until a table's rekey is spent, a removal
 * moves, and a set of a new key moves on, at most the bound's entries;
 * the one set that passes the bound may have moved up to the table's, as
 * its rekey then moves every entry anyway.
 *
 * A pass, <lightdata/hashmap.h> says, is iterate, remove_if or clear while
 * it calls the caller's function, or a cursor's, from the next that begins
 * it to the next or stop that ends it ("The cursor", below). passes counts
 * those going on, one inside another, and each call that would add,
 * remove or move an entry refuses, by ld_trap, while it is not 0, but one:
 * a remove of the slot in pass_slot, which the one pass of iterate sets
 * before each call of its function, as a cursor's pass begun alone does as
 * next gives each entry, and the removal then sets to SIZE_MAX, so the
 * pass knows to look at that slot again. A new value for a key the map
 * holds moves no entry, nor does an insert that finds its key, so the
 * passes of iterate and remove_if allow them. That of clear allows no
 * change at all, a new value among them, and no insert that finds its
 * key, which gives a place to write one through, while clearing is set,
 * which is from its first call of value_free to its last, and so through
 * any pass value_free makes inside it: value_free would never be given a
 * value set for an entry it was given, nor the value replaced for one it
 * was not given yet. clearing is a flag, not a count, as clear is refused
 * inside any other pass, its own among them. generation moves on with each
 * entry added or removed but that one removal, and with each reserve or
 * shrink that moves the table, so a pass that finds it moved after its
 * function returned, or a cursor at its next call, knows the map changed
 * by a path that did not check passes, and stops the program too.
 *
 * Between the map's calls, and whenever a pass calls the caller's
 * function, the map also holds these, which the checker reads: an empty
 * slot is all zero, as the table is allocated zeroed and every slot
 * emptied is zeroed; a map with no key has a key of zeros; no pass goes on
 * over a map with no table, as each pass returns at once from an empty
 * map; pass_slot is SIZE_MAX but in a pass of iterate begun outside any
 * other, where it is the slot of the entry given until that is removed;
 * clearing is set only in clear's pass, which leaves pass_slot SIZE_MAX,
 * as remove_if's does; no entry lies further from its home slot than
 * longest, which is below the capacity, and passes the probe bound only
 * once rekey_spent is set; no stretch is longer than the shift bound but
 * once rekey_spent is set; and rekeys and rekeys_skipped count one for
 * each table that spent its rekey, none for a map with no table, and no
 * rekey made with the caller's key.
 *
 * The names. Each function below that can stop the program takes text,
 * which is true when the program called an ld_hashmap_ function and false
 * when it called an ld_bytemap_ one, so that the trap names the call the
 * program made, as tests/regress/misuse.h checks, and the reasons that
 * name other calls name those of the same family. MAP_TRAP joins the name
 * at compile time, as ld_trap does, so each trap is one constant message
 * of each family; MAP_TRAP_P takes a reason that names calls, as a macro
 * of the family's prefix. The checker is ld_hashmap_check for text, which
 * also checks that a copied key holds no NUL, as a C string's bytes do
 * not; the passes call the caller's function of the kind the program gave.
 * ======================================================================== */

#define MAP_INITIAL_CAPACITY 16

/* Stop the program through ld_trap, naming ld_hashmap_CALL when text and
 * ld_bytemap_CALL when not; WHY is a string literal. */
#define MAP_TRAP(text, call, why)                                \
    do {                                                         \
        if (text) ld_trap("ld_hashmap_" call, why);              \
        ld_trap("ld_bytemap_" call, why);                        \
    } while (0)

/* The same, with a reason that names calls: WHY(prefix), a macro that
 * joins its literals with the family's prefix. */
#define MAP_TRAP_P(text, call, why)                                       \
    do {                                                                  \
        if (text) ld_trap("ld_hashmap_" call, why("ld_hashmap_"));        \
        ld_trap("ld_bytemap_" call, why("ld_bytemap_"));                  \
    } while (0)

/* LD_PARANOID: the family's checker as each call that may change map
 * returns (see "The checkers, and LD_PARANOID" in src/containers.c),
 * inside a pass too. */
#ifdef LD_PARANOID
static void hashmap_check_on_return(ld_bytemap *const *map) {
    ld_hashmap_check(*map);
}
static void bytemap_check_on_return(ld_bytemap *const *map) {
    ld_bytemap_check(*map);
}
#define HASHMAP_PARANOID(map) [[gnu::cleanup(hashmap_check_on_return)]] ld_bytemap *const map_paranoid = (map)
#define BYTEMAP_PARANOID(map) [[gnu::cleanup(bytemap_check_on_return)]] ld_bytemap *const map_paranoid = (map)
#else
#define HASHMAP_PARANOID(map)
#define BYTEMAP_PARANOID(map)
#endif

/* What a call that changes the map says, after its name, when it is made
 * inside a pass over the map, which it refuses with ld_trap. */
#define MAP_IN_A_PASS(P)                                                           \
    "called inside a pass over the same map, of " P "iterate, "                    \
    P "remove_if, " P "clear or a cursor of " P "next, "                           \
    "which allows no change but a new value for a key the map holds, outside "     \
    P "clear's pass, and the removal of the key " P "iterate "                     \
    "gave its function, or " P "next gave last, in the one pass going on"

/* What a pass that calls a function of the caller's says, after its name,
 * when the function returns with more or fewer passes going on than when
 * it was called: it began a cursor's pass that it did not end, which the
 * changes of the pass that called it would then skew, or ended one that
 * began outside it. */
#define MAP_PASS_LEFT                                                              \
    "its function began a cursor's pass over the same map that was not over "     \
    "when it returned, or ended one that began outside it"

/* What set and insert say, after their names, inside clear's pass, which
 * allows no change at all, a new value for a key the map holds among
 * them. */
#define MAP_IN_CLEAR(P)                                                            \
    "called inside " P "clear's pass over the same map, which allows no "          \
    "change at all: value_free would never be given a new value set for an "       \
    "entry it was given, nor the value replaced for one it was not given yet"

/* What the make functions say, after their names, of flags they do not
 * know. */
#define MAP_FLAGS_UNKNOWN "flags it does not know: LD_KEYS_BORROWED is its only flag"

/* The most entries a table of capacity slots holds: 3/4 of them, exactly,
 * as capacity is a power of two of at least 16. */
static size_t map_limit(size_t capacity) {
    return capacity - capacity / 4;
}

/*
 * The probe bound of a table of capacity slots, a power of two of at least
 * 16: 2 log2(capacity) + 64. A set of a new key that leaves an entry more
 * slots than this past its home slot takes the map's key as known to
 * whoever chose the keys, and rekeys the map (map_bound_passed).
 *
 * Why this bound. Under a key that whoever chooses the keys does not know,
 * each key's home slot is as good as random. An entry whose home slot is h
 * and which lies d or more slots past it means that every slot from the
 * start s of its run up to h + d holds an entry, and Robin Hood keeps the
 * entries of a run in the order of their home slots: so the L = h - s + 1
 * home slots from s to h are those of L + d keys or more. Of n keys in c
 * slots, those of L home slots are Binomial(n, L / c), whose tail at
 * L + d is at most that of a Poisson of mean nL / c (Anderson and Samuels,
 * 1967), and n is at most 3c/4. Summed over L, and over the c home slots,
 * the chance that any entry lies d or more past its home is at most c S(d),
 * where log2 S(d) is close to 2.98 - 0.794 d: each slot more divides it by
 * 1.73, and each doubling of the table needs 1.26 slots more for the same
 * odds. At this bound, c S(d) is below 2^-50 for every capacity, 2^-51.9
 * at 128 slots and 2^-66.6 at 2^32, and falls as the table grows, since
 * the bound grows by 2 with each doubling. A removal leaves the table that
 * its keys would make, so the chance holds after each set, however many
 * keys were removed before it: a billion sets pass the bound with a chance
 * below 2^-20, and a pass costs one rekey. Tables of up to 64 slots hold
 * at most 48 entries, so they never pass it. A reserve leaves a table
 * emptier than 3/4, where the chance is smaller still.
 *
 * Measured on 2026-12-14, in 2.8 million maps of ld_hashmap_create of 16
 * to 2^22 slots, filled to 3/4 and then a quarter of them churned there,
 * a removal and a new key at a time, 724 million sets in all: no entry
 * lay further past its home than 49 slots, in a table of 2^20 slots,
 * whose bound is 104; and filled once, a table's longest was below 40 at
 * every size. The sum above is far from tight: at 1,024 slots it gives
 * 2^-2.9 for a longest of 20 or more, where 1 table in 2^11 reached it,
 * and the measured tail halves with each slot, where the sum's falls by
 * 1.73.
 *
 * What the margin costs: should the key be known, keys that all share a
 * home slot make a probe cost up to the bound before the rekey, some 100
 * slots at 2^20, against 2 or 3 under a secret key, and their sets spend
 * about bound^2 / 2 probes in all to reach it.
 */
static size_t map_probe_bound(size_t capacity) {
    return 2 * (size_t)__builtin_ctzll((unsigned long long)capacity) + 64;
}

/*
 * The shift bound, LD_HASHMAP_SHIFT_BOUND of src/internal.h: no stretch of
 * more than 1,152 entries, at every capacity (see "The stretches" above).
 * A set of a new key that leaves a longer one takes the map's key as
 * known, as at the probe bound, and calls for the same rekey.
 *
 * Why this bound, and not the probe bound. A run of slots between two
 * empty ones is long far more often than an entry lies far past its home:
 * a run of w slots needs only w keys of home slots among them, where an
 * entry d past its home needs d more than that. Under a key that whoever
 * chooses the keys does not know, a stretch of m entries or more, left by
 * a set of a key whose home slot is h, lies in a run that starts after an
 * empty slot, at t, and ends at the slot e the set filled, of w = e - t + 1
 * slots, w > m, as the stretch starts after an entry in its home slot.
 * Every entry of slots t to e has its home slot among them, as none goes
 * past an empty slot; so w keys have their home slots in those w slots,
 * the set's own among them, at h. Of the n - 1 others, n at most 3c/4,
 * those of a window of w slots are Binomial(n - 1, w / c), whose tail at
 * w - 1 is at most that of a Poisson of mean 3w/4 (Anderson and Samuels,
 * 1967). Summed over w and over the w windows of w slots that hold h, the
 * chance is at most T(m), the sum for w past m of w P(Poisson(3w/4) >=
 * w - 1), where log2 T(m) falls by some 0.054 a slot, a halving of the
 * odds every 18 slots: far slower than a distance's 0.794. It is one
 * set's chance, which the table's size does not change. At 1,152, T is
 * 2^-51.7, and with the probe bound's chance a set passes either below
 * 2^-50: a billion sets pass one with a chance below 2^-20. A removal only
 * shortens or splits a stretch, and a growth from a table whose rekey is
 * not spent makes none longer than the old table had, so neither needs a
 * chance of its own. Tables of up to 1,024 slots hold at most 768 entries,
 * so they never pass it.
 *
 * Measured on 2026-12-15, in 3.73 million maps of ld_hashmap_create of 16
 * to 2^22 slots, each filled to 3/4 and then churned there, a removal and
 * a new key at a time, half as many again, 644 million sets in all: the
 * longest stretch a set left was 410 entries, in a table of 2^17 slots,
 * and the most a removal moved 361; none rekeyed. A set left a stretch of
 * 100 or more once in 730 sets, of 200 or more once in 2^15.7, of 300 once
 * in 2^21.2, and of 400 four times: about 2^-6 for each 100 entries more,
 * near the sum's own slope, which is far from tight in its constant.
 *
 * What the margin costs: should the key be known, keys laid out one to a
 * slot along a run, each in its home slot or one past it, make a set or a
 * removal move up to 1,152 entries of 32 bytes, against a few under a
 * secret key, before the rekey. And the bound has a cost of its own: a
 * set of a new key that lies past its home slot, in a map of more than
 * 1,152 entries, also reads back from its home slot over the entries past
 * theirs, to find where its stretch starts, at most 1,152 slots. Under a
 * secret key at a load near 3/4, that is some 6 slots, 4 for each set of
 * a new key, against the 8 or 9 its walk on to an empty slot reads: on a
 * laptop of 2018, a removal and a set of a new key took some 8 per cent
 * longer for it, 192 ns against 178, in a map of 12,000 entries, and a
 * fill of 100,000 keys some 3 per cent.
 */

size_t ld_hashmap_probe_bound(size_t capacity) {
    return map_probe_bound(capacity);
}

/* The home slot of hash in a table of capacity slots: its low bits. */
static size_t map_home(uint64_t hash, size_t capacity) {
    return (size_t)hash & (capacity - 1);
}

/* The slot after slot i, the first after the last. i < capacity. */
static size_t map_next(size_t i, size_t capacity) {
    return (i + 1) & (capacity - 1);
}

/* How many slots past its home slot the entry in slot i lies, counting on
 * from the home slot and round the end of the table: below capacity. */
static size_t map_distance(const ld_bytemap_entry *entries, size_t i, size_t capacity) {
    return (i - (size_t)entries[i].hash) & (capacity - 1);
}

/* The hash of the length bytes at key, under the map's key. */
static uint64_t map_hash(const ld_bytemap *map, const void *key, size_t length) {
    return ld_siphash13(map->hash_key, key, length);
}

/* Whether a key of length bytes at key is one the map may hold: at most
 * LD_BYTEMAP_KEY_MAX bytes, which do not run past the end of the address
 * space. It reads no byte. */
static inline bool map_key_fits(const void *key, size_t length) {
    uintptr_t end;
    return length <= LD_BYTEMAP_KEY_MAX && !__builtin_add_overflow((uintptr_t)key, length, &end);
}

/* The pointer a map of borrowed keys holds for the empty key: the
 * library's, never the caller's, read as 0 bytes and never written. */
static const char map_empty_key[1] = { 0 };

/* The key an ld_bytemap_ function works with, for the length bytes at
 * key: map_empty_key for any key of length 0, NULL included, or key, which
 * the caller then refuses when it is NULL. It reads nothing. */
static inline const void *map_span(const void *key, size_t length) {
    return length == 0 ? (const void *)map_empty_key : key;
}

/* A copy of the length bytes at key, and a NUL after them, from the map's
 * allocator, or NULL. length is at most LD_BYTEMAP_KEY_MAX, so length + 1
 * does not wrap. */
static char *map_copy_key(const ld_bytemap *map, const void *key, size_t length) {
    lc_result_ptr alloc = lc_allocator_allocate(map->allocator, length + 1, 1);
    if (lc_ptr_is_err(alloc)) return NULL;
    char *copy = alloc.value;
    lc_bytes_copy(copy, key, length);
    copy[length] = '\0';
    return copy;
}

/* Where a probe for a key stopped: at the key's slot, when found, or else
 * at the slot a new key of its hash goes to, an empty slot or an entry
 * nearer its home than the key would be, with the key's distance there. */
typedef struct {
    size_t slot;
    size_t distance;
    bool   found;
} map_probe;

/* Look for the length bytes at key, of hash hash, in the map's table,
 * which it has. The walk from its home slot stops at an empty slot or at
 * an entry nearer its own home than key would be to its: Robin Hood would
 * have put key before that entry.
 *
 * This, map_slot_of, map_put and map_remove_slot are always inlined:
 * called, with the probe returned through memory, they cost a set and a
 * removal about 8 ns more than the code before them did (bench_containers'
 * set+remove), where inlined they cost about what it did. */
[[gnu::always_inline]]
static inline map_probe map_look(const ld_bytemap *map, const void *key, size_t length, uint64_t hash) {
    size_t capacity = map->capacity;
    size_t i = map_home(hash, capacity);
    for (size_t distance = 0;; distance++) {
        const ld_bytemap_entry *entry = &map->entries[i];
        if (entry->key == NULL || distance > map_distance(map->entries, i, capacity))
            return (map_probe){ .slot = i, .distance = distance, .found = false };
        if (entry->hash == hash && entry->length == length && lc_bytes_compare(entry->key, key, length) == 0)
            return (map_probe){ .slot = i, .distance = distance, .found = true };
        i = map_next(i, capacity);
    }
}

/* The slot that holds the length bytes at key, or SIZE_MAX, which is no
 * slot, when the map does not hold them, as for a key it may not hold.
 * With text, key is a C string, whose length it takes itself. */
[[gnu::always_inline]]
static inline size_t map_slot_of(const ld_bytemap *map, const void *key, size_t length, bool text) {
    if (map->count == 0) return SIZE_MAX;
    if (text) length = lc_string_length(key);   /* only once the map holds a key */
    if (!map_key_fits(key, length)) return SIZE_MAX;
    map_probe at = map_look(map, key, length, map_hash(map, key, length));
    return at.found ? at.slot : SIZE_MAX;
}

/* What map_place did: the most slots past its home of any entry it wrote,
 * the slot it wrote last, the empty one its walk stopped at, and the slot
 * it wrote first, where the entry it was given lies. */
typedef struct {
    size_t reach;
    size_t end;
    size_t first;
} map_placed;

/* Put incoming, which no entry of the table has the key of, in slot i,
 * where its distance is distance: its home slot with 0, or where a probe
 * for its key stopped. Each entry from there on that lies nearer its home
 * than the one carried does gives its slot up to it and is carried on, as
 * Robin Hood places them, up to the first empty slot. Returns that slot,
 * the slot incoming went to, and the most slots past its home of any
 * entry it wrote: the distance carried grows by one a slot and drops only
 * at a write, so that is the most of the distances at each write and at
 * the last. */
static map_placed map_place(ld_bytemap_entry *entries, size_t capacity, size_t i, size_t distance,
                            ld_bytemap_entry incoming) {
    size_t reach = 0, first = SIZE_MAX;
    while (entries[i].key != NULL) {
        size_t resident = map_distance(entries, i, capacity);
        if (distance > resident) {
            ld_bytemap_entry carried = entries[i];
            entries[i] = incoming;
            incoming = carried;
            if (first == SIZE_MAX) first = i;
            if (distance > reach) reach = distance;
            distance = resident;
        }
        distance++;
        i = map_next(i, capacity);
    }
    entries[i] = incoming;
    if (first == SIZE_MAX) first = i;
    return (map_placed){ .reach = distance > reach ? distance : reach, .end = i, .first = first };
}

/* The first empty slot of a table that holds an entry. There is one, as
 * count stays below capacity. */
static size_t map_first_empty(const ld_bytemap *map) {
    size_t slot = 0;
    while (map->entries[slot].key != NULL) slot++;
    return slot;
}

/* Whether the entry in slot i lies past its home slot: an entry, and not
 * in its home slot. */
static bool map_displaced(const ld_bytemap_entry *entries, size_t i, size_t capacity) {
    return entries[i].key != NULL && map_distance(entries, i, capacity) != 0;
}

/*
 * Whether the stretch that a set of a new key left is longer than the
 * shift bound. The set placed a key of home slot home, and wrote last into
 * slot end, the empty slot its walk stopped at. A table of no more entries
 * than the bound has no such stretch. When the key lies in its home slot,
 * it found that slot empty, end is that slot, and the set made no stretch.
 * Otherwise every slot from the one after home on to end holds an entry
 * past its home, the key's among them: those up to the key's slot, as its
 * probe went on past them, and the rest, as each was carried on a slot or
 * passed over. The stretch is those, and the entries before them, back
 * from home, that lie past their own home slots. The walk back reads a
 * slot at a time and stops as soon as the stretch is known to pass the
 * bound, so it reads no more slots than the bound.
 */
static bool map_stretch_past(const ld_bytemap *map, size_t home, size_t end) {
    if (map->count <= LD_HASHMAP_SHIFT_BOUND) return false;
    const ld_bytemap_entry *entries = map->entries;
    size_t capacity = map->capacity;
    if (map_distance(entries, end, capacity) == 0) return false;
    size_t length = (end - home) & (capacity - 1);
    for (size_t i = home; length <= LD_HASHMAP_SHIFT_BOUND; i = (i - 1) & (capacity - 1)) {
        if (!map_displaced(entries, i, capacity)) return false;
        length++;
    }
    return true;
}

/* Whether any stretch of the map's table is longer than the shift bound:
 * a walk of every slot, from the one after an empty slot round to it, as
 * no stretch goes past an empty slot. For a growth from a table whose
 * rekey was spent, and a shrink, so it is rare. */
[[gnu::noinline, gnu::cold]]
static bool map_has_stretch_past(const ld_bytemap *map) {
    if (map->count <= LD_HASHMAP_SHIFT_BOUND) return false;
    size_t capacity = map->capacity, start = map_first_empty(map), length = 0;
    for (size_t i = map_next(start, capacity); i != start; i = map_next(i, capacity)) {
        if (!map_displaced(map->entries, i, capacity)) length = 0;
        else if (++length > LD_HASHMAP_SHIFT_BOUND) return true;
    }
    return false;
}

bool ld_hashmap_grown_size(size_t capacity, size_t *slots, size_t *bytes) {
    size_t grown = MAP_INITIAL_CAPACITY, size;
    if (capacity != 0 && __builtin_mul_overflow(capacity, (size_t)2, &grown)) return false;
    if (__builtin_mul_overflow(grown, sizeof(ld_bytemap_entry), &size)) return false;
    *slots = grown;
    *bytes = size;
    return true;
}

/* The slots of the smallest table that holds want entries no more than
 * 3/4 full, a power of two of at least 16, in *slots, and their size in
 * bytes in *bytes: false, with neither written, when that table's size in
 * bytes does not fit in a size_t. For a reserve, whose want is any count,
 * and a shrink, whose is at most 3/4 of a table the map has. */
static bool map_room_for(size_t want, size_t *slots, size_t *bytes) {
    size_t grown = MAP_INITIAL_CAPACITY;
    while (map_limit(grown) < want) {
        if (grown > SIZE_MAX / 2 / sizeof(ld_bytemap_entry)) return false;
        grown *= 2;
    }
    *slots = grown;
    *bytes = grown * sizeof(ld_bytemap_entry);   /* grown <= SIZE_MAX / sizeof an entry */
    return true;
}

/* The size in bytes of the map's table, of capacity slots, which was
 * allocated, so it fits; 0 with no table. */
static size_t map_table_bytes(const ld_bytemap *map) {
    return map->capacity * sizeof(ld_bytemap_entry);
}

/* A table of bytes bytes, all empty, from the map's allocator, or NULL
 * when it cannot give it. bytes fits. */
static ld_bytemap_entry *map_allocate_table(const ld_bytemap *map, size_t bytes) {
    lc_result_ptr alloc = lc_allocator_allocate_zeroed(map->allocator, bytes, _Alignof(ld_bytemap_entry));
    return lc_ptr_is_err(alloc) ? NULL : alloc.value;
}

/* Free a table that the map's allocator gave, of slots slots. */
static void map_free_table(const ld_bytemap *map, ld_bytemap_entry *table, size_t slots) {
    lc_allocator_free(map->allocator, table, slots * sizeof(ld_bytemap_entry));
}

/* Free the copy of the key of entry, in a map of copied keys; nothing in
 * a map of borrowed keys, whose key's bytes are the caller's. */
static void map_free_key(const ld_bytemap *map, const ld_bytemap_entry *entry) {
    if (!map->borrowed) lc_allocator_free(map->allocator, entry->key, entry->length + 1);
}

/* The bytes the map holds from its allocator: its table and its keys'
 * copies. Both are in memory, so the sum fits in a size_t. */
static size_t map_held_bytes(const ld_bytemap *map) {
    return map_table_bytes(map) + map->key_bytes;
}

/* Whether a set of a new key of length bytes, with the map's table then
 * of table_bytes, keeps the map within its limits: error 0; LC_ERR_INVAL
 * when a limit is 0; LC_ERR_NOSPC when the map would hold more entries
 * than max_count, or more bytes than max_bytes. A map of borrowed keys
 * adds no bytes for the key. length is at most LD_BYTEMAP_KEY_MAX, so
 * length + 1 does not wrap; the sums saturate, as the section's comment
 * says. */
static lc_result map_within_limits(const ld_bytemap *map, size_t table_bytes, size_t length) {
    if (map->max_count == 0 || map->max_bytes == 0) return lc_err(LC_ERR_INVAL);
    if (map->count >= map->max_count) return lc_err(LC_ERR_NOSPC);
    size_t bytes, copy = map->borrowed ? 0 : length + 1;
    if (__builtin_add_overflow(map->key_bytes, copy, &bytes) || __builtin_add_overflow(bytes, table_bytes, &bytes))
        bytes = SIZE_MAX;
    if (bytes > map->max_bytes) return lc_err(LC_ERR_NOSPC);
    return lc_ok(0);
}

/* Place each entry of the map's table in table, of slots slots, all empty:
 * by the hash it holds when key is NULL, else by its hash under key, which
 * it then holds. Returns the most slots past its home slot of any entry
 * of table: an entry only moves on as others are placed, so that is the
 * most map_place gave. The map's own table is not changed. */
static size_t map_place_all(const ld_bytemap *map, ld_bytemap_entry *table, size_t slots, const uint8_t *key) {
    size_t longest = 0;
    for (size_t i = 0; i < map->capacity; i++) {
        ld_bytemap_entry entry = map->entries[i];
        if (entry.key == NULL) continue;
        if (key != NULL) entry.hash = ld_siphash13(key, entry.key, entry.length);
        size_t reach = map_place(table, slots, map_home(entry.hash, slots), 0, entry).reach;
        if (reach > longest) longest = reach;
    }
    return longest;
}

/* Move each entry of the map to its place in table, of slots slots, more
 * than the map has, then free the old table. The new table has a longest
 * distance of its own, and a rekey not spent. Returns whether it has a
 * stretch past the shift bound, which only a table whose rekey was spent
 * can leave it (see "The stretches" above), so only then is it looked
 * for. It cannot fail. */
static bool map_move_to(ld_bytemap *map, ld_bytemap_entry *table, size_t slots) {
    bool spent = map->rekey_spent;
    size_t longest = map_place_all(map, table, slots, NULL);
    if (map->entries != NULL) map_free_table(map, map->entries, map->capacity);
    map->entries     = table;
    map->capacity    = slots;
    map->longest     = longest;
    map->rekey_spent = false;
    return spent && map_has_stretch_past(map);
}

/*
 * The rekey: move every entry to a new table of the map's size, placed by
 * its hash under a new key from lc_random_bytes, then free the old table
 * and wipe the old key, with ld_wipe, before the new one takes its place.
 * The new key is drawn into this frame, which ld_wipe wipes too once it is
 * copied. True when done; false when the table or the key cannot be had,
 * and then the map is as it was, with nothing allocated.
 *
 * A new table rather than the old one reworked in place, which would need
 * no second table but either a mark on each entry moved, for which an
 * entry has no room, or a sort of the entries by their new home slots and
 * care where a run wraps round the end: a rekey comes at most once a
 * growth, so the plainer way is taken. Its cost is a second table, for as
 * long as the rekey takes, as a growth has one; a hash of each key, in
 * time in proportion to its length, a borrowed key's bytes read as a
 * copy's are; and a placement of each entry, about what a growth of the
 * table takes.
 */
static bool map_rehash_under_a_new_key(ld_bytemap *map) {
    /* A table of map->capacity slots was allocated: its size fits. */
    ld_bytemap_entry *table = map_allocate_table(map, map_table_bytes(map));
    if (table == NULL) return false;
    uint8_t key[sizeof map->hash_key];
    if (lc_is_err(lc_random_bytes(key, sizeof key))) {
        ld_wipe(key, sizeof key);   /* none of it is to be used */
        map_free_table(map, table, map->capacity);
        return false;
    }
    map->longest = map_place_all(map, table, map->capacity, key);
    map_free_table(map, map->entries, map->capacity);
    map->entries = table;
    ld_wipe(map->hash_key, sizeof map->hash_key);
    lc_bytes_copy(map->hash_key, key, sizeof key);
    ld_wipe(key, sizeof key);
    return true;
}

/* A set of a new key took the map's longest distance past the probe bound,
 * or left a stretch past the shift bound, or grew the table into one that
 * has such a stretch, or a reserve or a shrink made one that passes
 * either, and the table's rekey is not spent: spend it, by a rekey, which
 * places every entry anew under the new key, or by a skip when the key is
 * the caller's, which the map never replaces, or the rekey cannot be done.
 * Each count stays below 2^8, at most one for each table since the map was
 * made, destroyed or shrunk, each larger than the one before: a capacity
 * is a power of two from 16 whose table's size in bytes fits in a size_t,
 * so there are at most 55 of them, 2^4 to 2^58 slots of 32 bytes. Kept out
 * of the set's code, as it is rare. */
[[gnu::noinline, gnu::cold]]
static void map_bound_passed(ld_bytemap *map) {
    map->rekey_spent = true;
    if (!map->callers_key && map_rehash_under_a_new_key(map)) map->rekeys++;
    else map->rekeys_skipped++;
}

size_t ld_hashmap_rekeys(const ld_hashmap *map, size_t *skipped) {
    *skipped = map->rekeys_skipped;
    return map->rekeys;
}

/* The map's key, from the kernel's random pool, for a map that has none,
 * before its first table: error 0, or lc_random_bytes's, with the key
 * still zeros. */
static lc_result map_take_key(ld_bytemap *map) {
    lc_result drawn = lc_random_bytes(map->hash_key, sizeof map->hash_key);
    if (lc_is_err(drawn)) {
        ld_wipe(map->hash_key, sizeof map->hash_key);   /* none of it is to be used */
        return drawn;
    }
    map->keyed = true;
    return lc_ok(0);
}

/* --- Making and destroying --- */

/* An empty map of allocator and limits, which borrows its keys when
 * borrowed. */
static ld_bytemap map_create(lc_allocator allocator, ld_limits limits, bool borrowed) {
    ld_bytemap map = {
        .entries        = NULL,
        .capacity       = 0,
        .count          = 0,
        .generation     = 0,
        .passes         = 0,
        .pass_slot      = SIZE_MAX,
        .longest        = 0,
        .hash_key       = {0},
        .keyed          = false,
        .clearing       = false,
        .callers_key    = false,
        .rekey_spent    = false,
        .rekeys         = 0,
        .rekeys_skipped = 0,
        .borrowed       = borrowed,
        .allocator      = allocator,
        .max_count      = limits.max_count,
        .max_bytes      = limits.max_bytes,
        .key_bytes      = 0,
    };
    return map;
}

/* The map made again with the caller's key, which it copies. */
static ld_bytemap map_keyed(ld_bytemap map, const uint8_t key[16]) {
    lc_bytes_copy(map.hash_key, key, sizeof map.hash_key);
    map.keyed = true;
    map.callers_key = true;
    return map;
}

/* The generation goes on counting, and is not set back to 0, so that what
 * held the map's generation before sees a change. The allocator, the
 * limits and the flag of borrowed keys stay. */
static void map_destroy(ld_bytemap *map, bool text) {
    if (map->passes != 0) MAP_TRAP_P(text, "destroy", MAP_IN_A_PASS);
    if (map->entries) {
        if (!map->borrowed) {
            for (size_t i = 0; i < map->capacity; i++)
                if (map->entries[i].key != NULL) map_free_key(map, &map->entries[i]);
        }
        map_free_table(map, map->entries, map->capacity);
    }
    map->entries   = NULL;
    map->capacity  = 0;
    map->count     = 0;
    map->key_bytes = 0;
    map->generation++;
    map->pass_slot = SIZE_MAX;
    map->longest   = 0;
    ld_wipe(map->hash_key, sizeof map->hash_key);
    map->keyed          = false;
    map->callers_key    = false;
    map->rekey_spent    = false;
    map->rekeys         = 0;
    map->rekeys_skipped = 0;
}

/* --- Set and insert --- */

/* What map_put did: error 0 or the error; the slot of the key, when it
 * succeeded; and whether it added the key. */
typedef struct {
    lc_result result;
    size_t    slot;
    bool      added;
} map_put_result;

/*
 * Set the length bytes at key to value, or, for insert, find them or add
 * them with a NULL value: the one path of ld_bytemap_set, ld_hashmap_set
 * and ld_bytemap_insert. insert and text are constants at each call, so
 * each inlined copy keeps only its own branches.
 */
[[gnu::always_inline]]
static inline map_put_result map_put(ld_bytemap *map, const void *key, size_t length, void *value, bool insert,
                                     bool text) {
    if (!map_key_fits(key, length)) return (map_put_result){ .result = lc_err(LC_ERR_INVAL) };

    /* A key the map holds: set replaces its value in its slot, and the
     * pointer to its bytes in a map of borrowed keys, and nothing else
     * changes, so this is no change the passes of iterate and remove_if
     * forbid; insert changes nothing. clear's pass allows neither. A map
     * with a table has its key. Each check of clearing is on a path of its
     * own, so a set outside a pass pays for one test of it at most. */
    bool hashed = map->capacity != 0;
    uint64_t hash = 0;
    map_probe at = { .slot = 0, .distance = 0, .found = false };
    if (hashed) {
        hash = map_hash(map, key, length);
        at = map_look(map, key, length, hash);
        if (at.found) {
            if (map->clearing) {
                if (insert) MAP_TRAP_P(text, "insert", MAP_IN_CLEAR);
                MAP_TRAP_P(text, "set", MAP_IN_CLEAR);
            }
            if (!insert) {
                map->entries[at.slot].value = value;
                if (map->borrowed) map->entries[at.slot].key = (char *)key;   /* the same bytes, never written */
            }
            return (map_put_result){ .result = lc_ok(0), .slot = at.slot, .added = false };
        }
    }

    /* A new key, which every pass forbids. */
    if (map->passes != 0) {
        if (insert) {
            if (map->clearing) MAP_TRAP_P(text, "insert", MAP_IN_CLEAR);
            MAP_TRAP_P(text, "insert", MAP_IN_A_PASS);
        }
        if (map->clearing) MAP_TRAP_P(text, "set", MAP_IN_CLEAR);
        MAP_TRAP_P(text, "set", MAP_IN_A_PASS);
    }

    /* What can fail comes first, before the map changes: the size of the
     * larger table, when one more entry would fill more than 3/4 of the
     * slots, and the limits, which allocate nothing; then the key's copy,
     * in a map of copied keys, that table, and, for a map of
     * ld_bytemap_create with no table yet, its key. Each failure gives back
     * what came before it. */
    bool grows = map->capacity == 0 || map->count + 1 > map_limit(map->capacity);
    size_t slots = 0, table_bytes = map_table_bytes(map);
    if (grows && !ld_hashmap_grown_size(map->capacity, &slots, &table_bytes))
        return (map_put_result){ .result = lc_err(LC_ERR_NOMEM) };
    lc_result within = map_within_limits(map, table_bytes, length);
    if (lc_is_err(within)) return (map_put_result){ .result = within };
    char *held = (char *)key;   /* a borrowed key's bytes, which the map never writes */
    if (!map->borrowed) {
        held = map_copy_key(map, key, length);
        if (held == NULL) return (map_put_result){ .result = lc_err(LC_ERR_NOMEM) };
    }
    const ld_bytemap_entry copied = { .key = held, .length = length };
    ld_bytemap_entry *table = NULL;
    if (grows) {
        table = map_allocate_table(map, table_bytes);
        if (table == NULL) {
            map_free_key(map, &copied);
            return (map_put_result){ .result = lc_err(LC_ERR_NOMEM) };
        }
    }
    if (!map->keyed) {
        lc_result drawn = map_take_key(map);
        if (lc_is_err(drawn)) {
            if (table != NULL) map_free_table(map, table, slots);
            map_free_key(map, &copied);
            return (map_put_result){ .result = drawn };
        }
    }

    /* Nothing fails from here: a rekey that cannot be done is skipped. */
    if (!hashed) hash = map_hash(map, key, length);
    ld_bytemap_entry incoming = { .key = held, .value = insert ? NULL : value, .hash = hash, .length = length };
    map_placed placed;
    bool inherited = false;   /* a stretch past the shift bound, from a growth */
    if (table != NULL) {
        inherited = map_move_to(map, table, slots);
        placed = map_place(map->entries, map->capacity, map_home(hash, map->capacity), 0, incoming);
    } else {
        placed = map_place(map->entries, map->capacity, at.slot, at.distance, incoming);
    }
    map->count++;
    if (!map->borrowed) map->key_bytes += length + 1;   /* within max_bytes, so no wrap */
    map->generation++;
    if (placed.reach > map->longest) map->longest = placed.reach;
    size_t slot = placed.first;
    if (!map->rekey_spent && (map->longest > map_probe_bound(map->capacity) || inherited ||
                              map_stretch_past(map, map_home(hash, map->capacity), placed.end))) {
        map_bound_passed(map);
        /* A rekey placed every entry anew: find where the key went. */
        if (insert) slot = map_look(map, key, length, map_hash(map, key, length)).slot;
    }
    return (map_put_result){ .result = lc_ok(0), .slot = slot, .added = true };
}

/* --- Remove --- */

/* Remove the entry in slot idx, free its key's copy, and give its value.
 * The entries after it, up to an empty slot or one in its home slot, move
 * back a slot each, as Robin Hood keeps them, each one slot nearer its
 * home: so none moves past an empty slot, and no empty slot is filled.
 * They are those of one stretch, so at most the shift bound's entries
 * while the table's rekey is not spent, and that stretch only shortens, or
 * splits where an entry comes to its home slot. longest stays as it was,
 * an upper bound still, as no entry moves further from its home. */
[[gnu::always_inline]]
static inline void *map_remove_slot(ld_bytemap *map, size_t idx) {
    void *removed_value = map->entries[idx].value;
    if (!map->borrowed) map->key_bytes -= map->entries[idx].length + 1;
    map_free_key(map, &map->entries[idx]);

    size_t empty = idx;
    size_t next  = map_next(idx, map->capacity);
    while (map->entries[next].key != NULL && map_distance(map->entries, next, map->capacity) > 0) {
        map->entries[empty] = map->entries[next];
        empty = next;
        next = map_next(next, map->capacity);
    }
    map->entries[empty].key    = NULL;
    map->entries[empty].value  = NULL;
    map->entries[empty].hash   = 0;
    map->entries[empty].length = 0;

    map->count--;
    return removed_value;
}

/* Remove the length bytes at key, or the C string key with text. */
[[gnu::always_inline]]
static inline bool map_remove(ld_bytemap *map, const void *key, size_t length, void **value, bool text) {
    size_t idx = map_slot_of(map, key, length, text);
    if (idx == SIZE_MAX) {
        if (value != NULL) *value = NULL;
        return false;
    }

    if (map->passes == 0) {
        map->generation++;
    } else {
        /* The one removal a pass allows: the function of the one pass of
         * iterate removes the key it was given, or a cursor's loop the key
         * next gave last. The removal does not move the generation, and
         * tells the pass it was made. */
        if (map->passes != 1 || idx != map->pass_slot) MAP_TRAP_P(text, "remove", MAP_IN_A_PASS);
        map->pass_slot = SIZE_MAX;
    }
    void *removed = map_remove_slot(map, idx);
    if (value != NULL) *value = removed;
    return true;
}

/* --- The passes --- */

/* The caller's function of a pass: of ld_hashmap_'s kind when text, of a
 * C string and a value, else of ld_bytemap_'s, of bytes, a length and a
 * value. */
typedef bool (*map_text_func)(const char *key, void *value, void *user_data);
typedef bool (*map_bytes_func)(const void *key, size_t length, void *value, void *user_data);

/* Call the caller's function of a pass for the entry in slot i. */
static bool map_call(const ld_bytemap_entry *entry, map_bytes_func bytes_func, map_text_func text_func,
                     void *user_data) {
    if (text_func != NULL) return text_func(entry->key, entry->value, user_data);
    return bytes_func(entry->key, entry->length, entry->value, user_data);
}

/*
 * The pass starts after an empty slot, start, and ends when it comes back
 * to it. No run of entries crosses start: a run ends at an empty slot.
 * Nor does a removal, the one change of the table the pass allows, fill
 * start, or move an entry the pass gave: it moves back only the entries
 * of the run after the slot removed, which the pass has not reached, and
 * stops at an empty slot, start at the latest. One of those moves into the
 * slot removed, which the pass then looks at again. So it gives each entry
 * it started with once. A new value for a key the map holds, the other
 * change the pass allows, moves no entry at all. A pass inside another
 * leaves pass_slot to the outer one, and remove refuses every removal
 * while two are going on.
 */
static void map_iterate(ld_bytemap *map, map_bytes_func bytes_func, map_text_func text_func, void *user_data,
                        bool text) {
    if (map->count == 0) return;
    size_t start = map_first_empty(map);
    bool inner = map->passes != 0;
    uint64_t generation = map->generation;
    size_t passes = ++map->passes;

    size_t i = map_next(start, map->capacity);
    while (i != start) {
        const ld_bytemap_entry *entry = &map->entries[i];
        if (entry->key == NULL) {
            i = map_next(i, map->capacity);
            continue;
        }
        if (!inner) map->pass_slot = i;
        bool go_on = map_call(entry, bytes_func, text_func, user_data);
        if (map->generation != generation)
            MAP_TRAP(text, "iterate", "the map changed inside the pass, other than by a new "
                                      "value for a key it holds or the removal of the key "
                                      "it gave its function");
        if (map->passes != passes) MAP_TRAP(text, "iterate", MAP_PASS_LEFT);
        bool removed = !inner && map->pass_slot == SIZE_MAX;
        if (!go_on) break;
        if (!removed) i = map_next(i, map->capacity);
    }

    map->passes--;
    if (!inner) map->pass_slot = SIZE_MAX;
}

/* Like iterate's pass, from an empty slot, but the removals are its own,
 * and none of predicate's. A new value that predicate gives the key of
 * slot i stays in slot i, so the removal of slot i takes it. */
static size_t map_remove_if(ld_bytemap *map, map_bytes_func bytes_func, map_text_func text_func, void *context,
                            bool text) {
    if (map->passes != 0) MAP_TRAP_P(text, "remove_if", MAP_IN_A_PASS);
    if (map->count == 0) return 0;
    size_t start = map_first_empty(map), removed = 0;
    uint64_t generation = map->generation;
    map->passes = 1;
    map->pass_slot = SIZE_MAX;     /* so remove refuses every key */

    size_t i = map_next(start, map->capacity);
    while (i != start) {
        const ld_bytemap_entry *entry = &map->entries[i];
        if (entry->key == NULL) {
            i = map_next(i, map->capacity);
            continue;
        }
        bool goes = map_call(entry, bytes_func, text_func, context);
        if (map->generation != generation) MAP_TRAP(text, "remove_if", "the map changed inside the pass");
        if (map->passes != 1) MAP_TRAP(text, "remove_if", MAP_PASS_LEFT);
        if (goes) {
            (void)map_remove_slot(map, i);
            removed++;              /* and look at slot i again */
        } else {
            i = map_next(i, map->capacity);
        }
    }

    map->passes = 0;
    if (removed != 0) map->generation++;
    return removed;
}

/* value_free sees every entry before any is removed; then every slot is
 * emptied, with no entry to move. While it runs, clearing makes set and
 * insert refuse even a key the map holds, so each value value_free is
 * given is one the map held when the call began, and each of those is
 * given. */
static void map_clear(ld_bytemap *map, void (*value_free)(void *value), bool text) {
    if (map->passes != 0) MAP_TRAP_P(text, "clear", MAP_IN_A_PASS);
    if (map->count == 0) {
        map->longest = 0;   /* no entry: the table's own, as below */
        return;
    }

    if (value_free != NULL) {
        uint64_t generation = map->generation;
        map->passes = 1;
        map->pass_slot = SIZE_MAX;
        map->clearing = true;
        for (size_t i = 0; i < map->capacity; i++) {
            if (map->entries[i].key == NULL) continue;
            value_free(map->entries[i].value);
            if (map->generation != generation) MAP_TRAP(text, "clear", "the map changed inside the pass");
            if (map->passes != 1) MAP_TRAP(text, "clear", MAP_PASS_LEFT);
        }
        map->clearing = false;
        map->passes = 0;
    }

    for (size_t i = 0; i < map->capacity; i++) {
        if (map->entries[i].key != NULL) map_free_key(map, &map->entries[i]);
        map->entries[i].key    = NULL;
        map->entries[i].value  = NULL;
        map->entries[i].hash   = 0;
        map->entries[i].length = 0;
    }
    map->count = 0;
    map->key_bytes = 0;
    map->longest = 0;      /* the table's own; its rekey stays as it was */
    map->generation++;
}

/* ------------------------------------------------------------------------
 * The cursor. Its pass is iterate's, from an empty slot round to it, cut
 * into calls: the first next that finds an entry begins it, in the map's
 * passes as iterate's is, and the one that comes back to the empty slot,
 * or stop, ends it. Between the calls the caller does what iterate's
 * function may, under the same rules, as the map counts the pass: a pass
 * begun outside any other is the one whose slot pass_slot holds, so the
 * removal of the key it gave last is the one it allows, and that removal
 * tells it to look at the slot again. Its phase says which it is:
 *
 *   CURSOR_NEW     all zero: no pass begun
 *   CURSOR_ALONE   a pass begun outside any other, that marks its slot
 *   CURSOR_INSIDE  a pass begun inside another, that marks none
 *   CURSOR_OVER    the pass ended, or none was begun over an empty map
 *
 * A pass of a cursor may end before or after the passes around it, as the
 * caller ends it, where iterate's ends inside the one that called its
 * function: so the passes that call a function of the caller's check, as
 * it returns, that it left as many passes going on as it found
 * (MAP_PASS_LEFT), so that a cursor begun inside remove_if's predicate is
 * over before remove_if moves an entry. Passes begun outside them may end
 * in any order: none but the one alone marks a slot, and while a pass is
 * going on no other begins alone, so the slot is that one's.
 * ------------------------------------------------------------------------ */

enum { CURSOR_NEW = 0, CURSOR_ALONE = 1, CURSOR_INSIDE = 2, CURSOR_OVER = 3 };

/* What next and stop say, after their names, of a cursor that is not one
 * of these phases, or whose pass is not over the map they are given. */
#define CURSOR_NOT_THE_MAPS                                                       \
    "the cursor's pass is not over this map: a cursor of another map, one "     \
    "never set to zero, or a map made again during the pass"
#define CURSOR_CHANGED                                                            \
    "the map changed during the cursor's pass, other than by a new value for "  \
    "a key it holds or the removal of the key the cursor gave last"

/* The cursor's pass going on over map, as each call on it checks: its
 * map, a pass going on and the generation it began with. CALL is a string
 * literal, the public function's name after its prefix. */
#define MAP_CURSOR_GOING_ON(text, map, cursor, CALL)                                         \
    do {                                                                                     \
        if ((cursor)->map != (map) || (map)->passes == 0 || (cursor)->slot >= (map)->capacity) \
            MAP_TRAP(text, CALL, CURSOR_NOT_THE_MAPS);                                       \
        if ((map)->generation != (cursor)->generation) MAP_TRAP(text, CALL, CURSOR_CHANGED); \
    } while (0)

static void map_cursor_end(ld_bytemap *map, ld_bytemap_cursor *cursor) {
    map->passes--;
    if (cursor->phase == CURSOR_ALONE) map->pass_slot = SIZE_MAX;
    cursor->phase = CURSOR_OVER;
}

/* The entry the cursor gives next: its slot, or SIZE_MAX once its pass is
 * over. Inlined in each of the two next functions, as a call cost a pass
 * of ld_hashmap_next some 20 per cent more than the code before it
 * (bench_containers' next rows). */
[[gnu::always_inline]]
static inline size_t map_cursor_next(ld_bytemap *map, ld_bytemap_cursor *cursor, bool text) {
    size_t i;
    switch (cursor->phase) {
    case CURSOR_NEW:
        if (map->count == 0) {
            cursor->phase = CURSOR_OVER;   /* no entry to give, and no pass, as iterate */
            return SIZE_MAX;
        }
        cursor->map        = map;
        cursor->start      = map_first_empty(map);
        cursor->slot       = cursor->start;
        cursor->generation = map->generation;
        cursor->phase      = map->passes == 0 ? CURSOR_ALONE : CURSOR_INSIDE;
        map->passes++;
        i = map_next(cursor->start, map->capacity);
        break;
    case CURSOR_ALONE:
    case CURSOR_INSIDE:
        MAP_CURSOR_GOING_ON(text, map, cursor, "next");
        i = cursor->slot;
        /* The removal of the key given last empties its slot, or moves the
         * next entry of its run into it: look at it again. */
        if (cursor->phase != CURSOR_ALONE || map->pass_slot != SIZE_MAX) i = map_next(i, map->capacity);
        break;
    case CURSOR_OVER:
        return SIZE_MAX;
    default:
        MAP_TRAP(text, "next", CURSOR_NOT_THE_MAPS);
    }

    for (; i != cursor->start; i = map_next(i, map->capacity)) {
        if (map->entries[i].key == NULL) continue;
        cursor->slot = i;
        if (cursor->phase == CURSOR_ALONE) map->pass_slot = i;
        return i;
    }
    map_cursor_end(map, cursor);
    return SIZE_MAX;
}

static void map_cursor_stop(ld_bytemap *map, ld_bytemap_cursor *cursor, bool text) {
    switch (cursor->phase) {
    case CURSOR_NEW:
    case CURSOR_OVER:
        cursor->phase = CURSOR_OVER;
        return;
    case CURSOR_ALONE:
    case CURSOR_INSIDE:
        MAP_CURSOR_GOING_ON(text, map, cursor, "stop");
        map_cursor_end(map, cursor);
        return;
    default:
        MAP_TRAP(text, "stop", CURSOR_NOT_THE_MAPS);
    }
}

/* ------------------------------------------------------------------------
 * The shrink, and the reserve. Each makes a table of its own size and
 * moves every entry to it by the hash each holds, under the map's key, as
 * a growth does, and nothing moves until the table is had: one that
 * cannot have it leaves the map as it was.
 *
 * The shrink's table is the smallest that holds the entries, no more than
 * 3/4 full, a power of two of at least 16, or none for no entries: so its
 * slots are fewer than 8/3 for each entry, or 16, as just after a growth.
 * A growth needs no look at its new table's stretches while the old
 * table's rekey was not spent, but a shrink folds several slots of the old
 * table onto one of the new, and so may make an entry lie further from
 * home, or a stretch longer, than any of the old: it measures both, as its
 * walk of every slot costs what its placement does. The new table has a
 * rekey of its own, not spent, as a growth's has; one that passes either
 * bound spends it at once, by map_bound_passed, as a set of a new key
 * would: a map of ld_bytemap_create rekeys, and one of the caller's key
 * counts it skipped. Keys placed at random pass with the chance a set
 * has, below 2^-50, as a table holds the same keys alike however it came
 * by them.
 *
 * A shrink begins the count of rekeys anew, as destroy does: rekeys and
 * rekeys_skipped count those of the tables since the map was made,
 * destroyed or shrunk, which are of 16 slots or more up to its capacity,
 * one of each size, so their count stays within what the checker allows,
 * and below 2^8.
 *
 * The reserve's table is the smallest that holds count + n entries, no
 * more than 3/4 full, when the one the map has does not: larger, so it is
 * a growth by one doubling or several, which "The stretches" above covers,
 * and keeps the count of rekeys, as a growth does. Its limits are a set's,
 * with count + n entries.
 * ------------------------------------------------------------------------ */

static lc_result map_shrink(ld_bytemap *map, bool text) {
    if (map->passes != 0) MAP_TRAP_P(text, "shrink", MAP_IN_A_PASS);
    size_t slots = 0, bytes = 0;
    /* count is at most 3/4 of a table the map has, so the table that holds
     * it is no larger, and its size fits. */
    if (map->count != 0) (void)map_room_for(map->count, &slots, &bytes);
    if (slots >= map->capacity) return lc_ok(0);   /* no smaller table, or no table */

    ld_bytemap_entry *table = NULL;
    size_t longest = 0;
    if (slots != 0) {
        table = map_allocate_table(map, bytes);
        if (table == NULL) return lc_err(LC_ERR_NOMEM);
        longest = map_place_all(map, table, slots, NULL);
    }
    map_free_table(map, map->entries, map->capacity);
    map->entries        = table;
    map->capacity       = slots;
    map->longest        = longest;
    map->rekey_spent    = false;
    map->rekeys         = 0;
    map->rekeys_skipped = 0;
    map->generation++;
    if (slots != 0 && (longest > map_probe_bound(slots) || map_has_stretch_past(map))) map_bound_passed(map);
    return lc_ok(0);
}

static lc_result map_reserve(ld_bytemap *map, size_t n, bool text) {
    if (map->passes != 0) MAP_TRAP_P(text, "reserve", MAP_IN_A_PASS);
    if (n == 0) return lc_ok(0);
    size_t want, slots, bytes;
    if (__builtin_add_overflow(map->count, n, &want) || !map_room_for(want, &slots, &bytes))
        return lc_err(LC_ERR_NOMEM);
    if (slots <= map->capacity) return lc_ok(0);   /* the table holds them already */
    if (map->max_count == 0 || map->max_bytes == 0) return lc_err(LC_ERR_INVAL);
    size_t held;
    if (want > map->max_count || __builtin_add_overflow(bytes, map->key_bytes, &held) || held > map->max_bytes)
        return lc_err(LC_ERR_NOSPC);
    ld_bytemap_entry *table = map_allocate_table(map, bytes);
    if (table == NULL) return lc_err(LC_ERR_NOMEM);
    if (!map->keyed) {
        lc_result drawn = map_take_key(map);
        if (lc_is_err(drawn)) {
            map_free_table(map, table, slots);
            return drawn;
        }
    }
    bool inherited = map_move_to(map, table, slots);
    map->generation++;
    if (!map->rekey_spent && (map->longest > map_probe_bound(map->capacity) || inherited)) map_bound_passed(map);
    return lc_ok(0);
}

/* No entry moves and no value changes, so a pass allows it, and the
 * generation stays. */
static lc_result map_set_limits(ld_bytemap *map, ld_limits limits) {
    if (limits.max_count == 0 || limits.max_bytes == 0) return lc_err(LC_ERR_INVAL);
    if (map->count > limits.max_count || map_held_bytes(map) > limits.max_bytes) return lc_err(LC_ERR_NOSPC);
    map->max_count = limits.max_count;
    map->max_bytes = limits.max_bytes;
    return lc_ok(0);
}

/* --- The checker --- */

#define MAP_KEY_BYTES "a count of the keys' copies' bytes that is not the sum of their lengths and NULs"
#define MAP_CLEAR_MARKED(P) P "clear's pass marked, with no pass going on"
#define MAP_CLEAR_SLOT(P) "a pass slot inside " P "clear's pass, which sets none"

/* The invariants of the section's comment, in the order
 * <lightdata/hashmap.h> lists them, with what <lightdata/bytemap.h> says
 * of a key's bytes. The table is read only once its capacity, its pointer
 * and pass_slot are known to agree, so a broken field of the map stops the
 * program before a read past the table; and in a map of copied keys of
 * ld_bytemap_check, the lengths are summed against key_bytes before any
 * key's bytes are read, so a length broken alone stops it before a read
 * past its copy. ld_hashmap_check reads a copy only up to its first NUL,
 * which stops a read past it as well, and keeps the order its messages
 * have always come in. */
static void map_check(const ld_bytemap *map, bool text) {
    size_t capacity = map->capacity;
    size_t counted = (size_t)map->rekeys + map->rekeys_skipped;
    if (!ld_allocator_sound(map->allocator))
        MAP_TRAP(text, "check", "an allocator that is none of lightc's: a kind it does not have, or a context that does not fit its kind");
    if (capacity == 0) {
        if (map->entries != NULL) MAP_TRAP(text, "check", "a capacity of 0, but a table");
        if (map->count != 0) MAP_TRAP(text, "check", "no table, but a count of entries");
        if (map->passes != 0) MAP_TRAP(text, "check", "a pass going on over a map with no table");
        if (map->longest != 0) MAP_TRAP(text, "check", "no table, but a longest distance");
        if (map->rekey_spent || counted != 0) MAP_TRAP(text, "check", "no table, but a rekey spent or counted");
    } else {
        if (map->entries == NULL) MAP_TRAP(text, "check", "a capacity, but no table");
        if (!map->keyed) MAP_TRAP(text, "check", "a table, but no key");
        if (capacity < MAP_INITIAL_CAPACITY || (capacity & (capacity - 1)) != 0)
            MAP_TRAP(text, "check", "a capacity that is not a power of two of at least 16");
        if (capacity > SIZE_MAX / sizeof(ld_bytemap_entry))
            MAP_TRAP(text, "check", "a capacity whose table's size in bytes does not fit in a size_t");
        if (map->count > map_limit(capacity)) MAP_TRAP(text, "check", "more entries than 3/4 of the slots");
        if (map->longest >= capacity) MAP_TRAP(text, "check", "a longest distance not below the capacity");

        /* The probe bound: a set that takes longest past it spends the
         * table's rekey, and each table spends at most one. The tables
         * before this one, since the map was made, destroyed or shrunk,
         * are of 16 slots up to half the capacity, one of each size at
         * most. */
        if (map->longest > map_probe_bound(capacity) && !map->rekey_spent)
            MAP_TRAP(text, "check", "a longest distance past the probe bound, with the table's rekey not spent");
        if (map->rekey_spent && counted == 0)
            MAP_TRAP(text, "check", "the table's rekey spent, but no rekey made or skipped");
        size_t tables_before = (size_t)__builtin_ctzll((unsigned long long)capacity) - 4;
        if (counted > tables_before + map->rekey_spent)
            MAP_TRAP(text, "check", "more rekeys made and skipped than tables that spent their rekey");
    }
    if (!map->keyed) {
        uint8_t any = 0;
        for (size_t i = 0; i < sizeof map->hash_key; i++) any |= map->hash_key[i];
        if (any != 0) MAP_TRAP(text, "check", "no key, but a key that is not all zero");
        if (map->callers_key) MAP_TRAP(text, "check", "the caller's key, but no key");
    }
    if (map->callers_key && map->rekeys != 0)
        MAP_TRAP(text, "check", "a rekey made with the caller's key, which the map never replaces");

    if (map->passes == 0 && map->pass_slot != SIZE_MAX) MAP_TRAP(text, "check", "a pass slot, with no pass going on");
    if (map->passes == 0 && map->clearing) MAP_TRAP_P(text, "check", MAP_CLEAR_MARKED);
    if (map->clearing && map->pass_slot != SIZE_MAX) MAP_TRAP_P(text, "check", MAP_CLEAR_SLOT);
    if (map->pass_slot != SIZE_MAX) {
        if (map->pass_slot >= capacity) MAP_TRAP(text, "check", "a pass slot past the table");
        if (map->entries[map->pass_slot].key == NULL) MAP_TRAP(text, "check", "a pass slot that holds no entry");
    }

    /* A map of copied keys of ld_bytemap_check: the lengths, and their
     * NULs, sum to key_bytes, before any key's bytes are read below. */
    size_t copied = 0;
    if (!text && !map->borrowed) {
        for (size_t i = 0; i < capacity; i++) {
            const ld_bytemap_entry *entry = &map->entries[i];
            if (entry->key == NULL) continue;
            if (entry->length > LD_BYTEMAP_KEY_MAX) MAP_TRAP(text, "check", "an entry's length past LD_BYTEMAP_KEY_MAX");
            if (__builtin_add_overflow(copied, entry->length + 1, &copied)) MAP_TRAP(text, "check", MAP_KEY_BYTES);
        }
        if (copied != map->key_bytes) MAP_TRAP(text, "check", MAP_KEY_BYTES);
        copied = 0;
    }

    /* Each slot in turn: an empty one is all zero; an entry's length and
     * hash are its key's; and it lies no further from its home slot than
     * longest, nor than one past the entry before it, which with the empty
     * slot before each run gives Robin Hood's order, on which a probe's
     * early stop relies. stretch counts the entries past their home slots
     * up to slot i, longest_stretch the most it has counted, and leading
     * those from slot 0 on, set at the first slot that ends a stretch: a
     * stretch at the end of the table goes on into the one at its start. */
    size_t occupied = 0, stretch = 0, longest_stretch = 0, leading = SIZE_MAX;
    for (size_t i = 0; i < capacity; i++) {
        const ld_bytemap_entry *entry = &map->entries[i];
        if (entry->key == NULL) {
            if (entry->value != NULL || entry->hash != 0 || entry->length != 0)
                MAP_TRAP(text, "check", "an empty slot that is not all zero");
            if (leading == SIZE_MAX) leading = stretch;
            stretch = 0;
            continue;
        }
        occupied++;
        size_t length = entry->length;
        if (map->borrowed) {
            if (length > LD_BYTEMAP_KEY_MAX) MAP_TRAP(text, "check", "an entry's length past LD_BYTEMAP_KEY_MAX");
        } else if (text) {
            /* Reads no more than length + 1 bytes of the key, nor past its
             * NUL: a C string's copy holds no NUL but its last. */
            if (length == SIZE_MAX || lc_string_find_byte(entry->key, length + 1, '\0') != (int64_t)length)
                MAP_TRAP(text, "check", "an entry's length is not its key's");
            /* A sum past SIZE_MAX is no size_t's, so not key_bytes. */
            if (__builtin_add_overflow(copied, length + 1, &copied)) MAP_TRAP(text, "check", MAP_KEY_BYTES);
        } else {
            /* The lengths sum to key_bytes, above, so this byte is the
             * copy's own. */
            if (entry->key[length] != '\0') MAP_TRAP(text, "check", "an entry's length is not its key's");
            copied += length + 1;
        }
        if (entry->hash != map_hash(map, entry->key, length))
            MAP_TRAP(text, "check", "an entry's hash is not its key's SipHash-1-3 under the map's key");
        size_t distance = map_distance(map->entries, i, capacity);
        if (distance > map->longest)
            MAP_TRAP(text, "check", "an entry further from its home slot than the map's longest distance");
        if (distance == 0) {
            if (leading == SIZE_MAX) leading = stretch;
            stretch = 0;
            continue;
        }
        size_t before = (i - 1) & (capacity - 1);
        if (map->entries[before].key == NULL)
            MAP_TRAP(text, "check", "an entry past its home slot, after an empty slot, where a probe for its key stops");
        if (distance > map_distance(map->entries, before, capacity) + 1)
            MAP_TRAP(text, "check", "an entry further from its home slot than one past the entry before it, "
                                    "where a probe for its key stops");
        if (++stretch > longest_stretch) longest_stretch = stretch;
    }
    if (occupied != map->count) MAP_TRAP(text, "check", "a count that is not the number of entries");
    if (copied != map->key_bytes) MAP_TRAP(text, "check", MAP_KEY_BYTES);
    if (map->count > map->max_count) MAP_TRAP(text, "check", "more entries than the limit on the count, max_count");
    size_t held;
    if (__builtin_add_overflow(capacity * sizeof(ld_bytemap_entry), copied, &held) || held > map->max_bytes)
        MAP_TRAP(text, "check", "more bytes, the table's and the keys' copies', than the limit, max_bytes");

    /* The shift bound: a set of a new key that leaves a stretch past it
     * spends the table's rekey, and a removal or a growth from a table
     * whose rekey is not spent never makes one. The count holds, so some
     * slot ended a stretch, and leading is set. */
    if (capacity != 0 && stretch + leading > longest_stretch) longest_stretch = stretch + leading;
    if (longest_stretch > LD_HASHMAP_SHIFT_BOUND && !map->rekey_spent)
        MAP_TRAP(text, "check", "a stretch of entries past their home slots longer than the shift bound, "
                                "with the table's rekey not spent");
}

/* ========================================================================
 * ld_bytemap: keys of bytes, with their length
 * ======================================================================== */

ld_bytemap ld_bytemap_create_with(lc_allocator allocator, ld_limits limits, unsigned flags) {
    if (!ld_bytemap_flags_known(flags)) ld_trap("ld_bytemap_create_with", MAP_FLAGS_UNKNOWN);
    return map_create(allocator, limits, (flags & LD_KEYS_BORROWED) != 0);
}

ld_bytemap ld_bytemap_create_keyed_with(const uint8_t key[16], lc_allocator allocator, ld_limits limits,
                                        unsigned flags) {
    if (!ld_bytemap_flags_known(flags)) ld_trap("ld_bytemap_create_keyed_with", MAP_FLAGS_UNKNOWN);
    return map_keyed(map_create(allocator, limits, (flags & LD_KEYS_BORROWED) != 0), key);
}

void ld_bytemap_destroy(ld_bytemap *map) {
    BYTEMAP_PARANOID(map);
    map_destroy(map, false);
}

lc_result ld_bytemap_set(ld_bytemap *map, const void *key, size_t length, void *value) {
    BYTEMAP_PARANOID(map);
    key = map_span(key, length);
    if (key == NULL) return lc_err(LC_ERR_INVAL);
    return map_put(map, key, length, value, false, false).result;
}

lc_result_ptr ld_bytemap_insert(ld_bytemap *map, const void *key, size_t length, bool *added) {
    BYTEMAP_PARANOID(map);
    key = map_span(key, length);
    if (key == NULL) {
        *added = false;
        return lc_err_ptr(LC_ERR_INVAL);
    }
    map_put_result put = map_put(map, key, length, NULL, true, false);
    *added = lc_is_ok(put.result) && put.added;
    if (lc_is_err(put.result)) return lc_err_ptr(put.result.error);
    return lc_ok_ptr(&map->entries[put.slot].value);
}

bool ld_bytemap_find(const ld_bytemap *map, const void *key, size_t length, void **value) {
    key = map_span(key, length);
    size_t slot = key == NULL ? SIZE_MAX : map_slot_of(map, key, length, false);
    *value = slot == SIZE_MAX ? NULL : map->entries[slot].value;
    return slot != SIZE_MAX;
}

bool ld_bytemap_contains(const ld_bytemap *map, const void *key, size_t length) {
    key = map_span(key, length);
    return key != NULL && map_slot_of(map, key, length, false) != SIZE_MAX;
}

bool ld_bytemap_remove(ld_bytemap *map, const void *key, size_t length, void **value) {
    BYTEMAP_PARANOID(map);
    key = map_span(key, length);
    if (key == NULL) {
        if (value != NULL) *value = NULL;
        return false;
    }
    return map_remove(map, key, length, value, false);
}

size_t ld_bytemap_count(const ld_bytemap *map) {
    return map->count;
}

lc_result ld_bytemap_reserve(ld_bytemap *map, size_t n) {
    BYTEMAP_PARANOID(map);
    return map_reserve(map, n, false);
}

void ld_bytemap_iterate(ld_bytemap *map, bool (*func)(const void *key, size_t length, void *value, void *user_data),
                        void *user_data) {
    BYTEMAP_PARANOID(map);
    map_iterate(map, func, NULL, user_data, false);
}

size_t ld_bytemap_remove_if(ld_bytemap *map,
                            bool (*predicate)(const void *key, size_t length, void *value, void *context),
                            void *context) {
    BYTEMAP_PARANOID(map);
    return map_remove_if(map, predicate, NULL, context, false);
}

void ld_bytemap_clear(ld_bytemap *map, void (*value_free)(void *value)) {
    BYTEMAP_PARANOID(map);
    map_clear(map, value_free, false);
}

bool ld_bytemap_next(ld_bytemap *map, ld_bytemap_cursor *cursor, const void **key, size_t *length, void **value) {
    BYTEMAP_PARANOID(map);
    size_t slot = map_cursor_next(map, cursor, false);
    if (slot == SIZE_MAX) {
        *key = NULL;
        *length = 0;
        if (value != NULL) *value = NULL;
        return false;
    }
    *key = map->entries[slot].key;
    *length = map->entries[slot].length;
    if (value != NULL) *value = map->entries[slot].value;
    return true;
}

void ld_bytemap_stop(ld_bytemap *map, ld_bytemap_cursor *cursor) {
    BYTEMAP_PARANOID(map);
    map_cursor_stop(map, cursor, false);
}

lc_result ld_bytemap_shrink(ld_bytemap *map) {
    BYTEMAP_PARANOID(map);
    return map_shrink(map, false);
}

lc_result ld_bytemap_set_limits(ld_bytemap *map, ld_limits limits) {
    BYTEMAP_PARANOID(map);
    return map_set_limits(map, limits);
}

void ld_bytemap_check(const ld_bytemap *map) {
    map_check(map, false);
}

/* ========================================================================
 * ld_hashmap: the same map, with keys as C strings
 *
 * Each function takes the key's length with lc_string_length and calls the
 * map's own code with text set, so its traps name it and its checker is
 * ld_hashmap_check. A C string is never longer than LD_BYTEMAP_KEY_MAX but
 * in a block of 4 GiB or more, which a set refuses as ld_bytemap_set does.
 * ======================================================================== */

ld_hashmap ld_hashmap_create_with(lc_allocator allocator, ld_limits limits) {
    return map_create(allocator, limits, false);
}

ld_hashmap ld_hashmap_create_keyed_with(const uint8_t key[16], lc_allocator allocator, ld_limits limits) {
    return map_keyed(map_create(allocator, limits, false), key);
}

void ld_hashmap_destroy(ld_hashmap *map) {
    HASHMAP_PARANOID(map);
    map_destroy(map, true);
}

lc_result ld_hashmap_set(ld_hashmap *map, const char *key, void *value) {
    HASHMAP_PARANOID(map);
    return map_put(map, key, lc_string_length(key), value, false, true).result;
}

bool ld_hashmap_find(const ld_hashmap *map, const char *key, void **value) {
    size_t slot = map_slot_of(map, key, 0, true);
    *value = slot == SIZE_MAX ? NULL : map->entries[slot].value;
    return slot != SIZE_MAX;
}

bool ld_hashmap_remove(ld_hashmap *map, const char *key, void **value) {
    HASHMAP_PARANOID(map);
    return map_remove(map, key, 0, value, true);
}

bool ld_hashmap_contains(const ld_hashmap *map, const char *key) {
    return map_slot_of(map, key, 0, true) != SIZE_MAX;
}

size_t ld_hashmap_count(const ld_hashmap *map) {
    return map->count;
}

void ld_hashmap_iterate(ld_hashmap *map, bool (*func)(const char *key, void *value, void *user_data),
                        void *user_data) {
    HASHMAP_PARANOID(map);
    map_iterate(map, NULL, func, user_data, true);
}

size_t ld_hashmap_remove_if(ld_hashmap *map, bool (*predicate)(const char *key, void *value, void *context),
                            void *context) {
    HASHMAP_PARANOID(map);
    return map_remove_if(map, NULL, predicate, context, true);
}

void ld_hashmap_clear(ld_hashmap *map, void (*value_free)(void *value)) {
    HASHMAP_PARANOID(map);
    map_clear(map, value_free, true);
}

bool ld_hashmap_next(ld_hashmap *map, ld_hashmap_cursor *cursor, const char **key, void **value) {
    HASHMAP_PARANOID(map);
    size_t slot = map_cursor_next(map, cursor, true);
    *key = slot == SIZE_MAX ? NULL : map->entries[slot].key;
    if (value != NULL) *value = slot == SIZE_MAX ? NULL : map->entries[slot].value;
    return slot != SIZE_MAX;
}

void ld_hashmap_stop(ld_hashmap *map, ld_hashmap_cursor *cursor) {
    HASHMAP_PARANOID(map);
    map_cursor_stop(map, cursor, true);
}

lc_result ld_hashmap_shrink(ld_hashmap *map) {
    HASHMAP_PARANOID(map);
    return map_shrink(map, true);
}

lc_result ld_hashmap_set_limits(ld_hashmap *map, ld_limits limits) {
    HASHMAP_PARANOID(map);
    return map_set_limits(map, limits);
}

void ld_hashmap_check(const ld_hashmap *map) {
    map_check(map, true);
}
