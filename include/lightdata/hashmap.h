#ifndef LIGHTDATA_HASHMAP_H
#define LIGHTDATA_HASHMAP_H

#include <lightc/types.h>

/*
 * Hash map — open addressing with Robin Hood hashing.
 * Cache-friendly: entries stored in a flat array (no pointer chasing).
 * Keys are strings (null-terminated). Values are void* (user-managed).
 *
 *   ld_hashmap map = ld_hashmap_create();
 *   ld_hashmap_set(&map, "name", "lightc");
 *   void *val = ld_hashmap_get(&map, "name");  // → "lightc"
 *   if (ld_hashmap_find(&map, "name", &val)) { ... }  // a NULL value too
 *   ld_hashmap_destroy(&map);
 *
 * A key the map holds keeps its entry: ld_hashmap_set of it replaces the
 * value in place, so it copies nothing, allocates nothing, grows nothing
 * and cannot fail. Only a key the map does not hold is copied, and only it
 * may grow the table. A value may be NULL: ld_hashmap_find and
 * ld_hashmap_remove say whether the map held the key, apart from the
 * value, where ld_hashmap_get gives NULL for both.
 *
 * Each map hashes its keys with SipHash-1-3 under a 16-byte key of its
 * own: one from the kernel's random pool, which a map of
 * ld_hashmap_create takes when its first ld_hashmap_set allocates, or the
 * caller's, given to ld_hashmap_create_keyed. To whoever does not know
 * that key, the slot each string lands in looks random. So, as long as the
 * key is secret, each operation costs near its expected number of probes,
 * a few at the map's load of at most 3/4, whatever keys the program is
 * given; and two maps place the same keys differently, so copying one map
 * into another by iterating it costs what inserting its keys in random
 * order does.
 *
 * The probe bound. Should the key become known to whoever chooses the
 * keys, as through the time its operations take, that one could choose
 * keys that pile up in a few slots. So a map keeps the longest distance of
 * its entries past their home slots, and when ld_hashmap_set of a new key
 * makes it pass a bound, 2 log2(capacity) + 64 slots, which keys placed at
 * random do not reach (its reason is beside it in src/containers.c), it
 * takes the key as known: a map of ld_hashmap_create takes a new key from
 * the kernel's random pool, wipes the old one, and moves every entry to a
 * new table of the same size, where the new key places it. It does so at
 * most once for each table, from the growth that made the table to the
 * next, so no keys can make it rehash again and again; a table that passes
 * the bound again after its rekey goes on as it is, longer probes and all,
 * until it grows. A rekey that cannot have its table or its key is
 * skipped, and spends the table's rekey all the same; the set that called
 * for it succeeds either way. A map of ld_hashmap_create_keyed never takes
 * a new key, as its caller chose it: it only notes that the bound was
 * passed.
 *
 * Passes. ld_hashmap_iterate, ld_hashmap_remove_if and ld_hashmap_clear
 * each call a function of the caller's for the map's entries: while one
 * of them runs, a pass is going on over the map. Inside a pass, the
 * caller's function may read the map, with ld_hashmap_get,
 * ld_hashmap_find, ld_hashmap_contains, ld_hashmap_count, ld_hashmap_check
 * and a pass of ld_hashmap_iterate of its own, and it may make two
 * changes. In a pass
 * of ld_hashmap_iterate or ld_hashmap_remove_if, it may give a key the
 * map holds a new value, with ld_hashmap_set, which moves no entry. And
 * ld_hashmap_iterate's function may remove the key it was given, with
 * ld_hashmap_remove, when no other pass over the map is going on. The
 * pass of ld_hashmap_clear allows neither, nor any other change, through
 * every pass its value_free makes inside it: value_free would never be
 * given a new value set for an entry it was given, nor the value replaced
 * for one it was not given yet. Any change a pass does not allow stops
 * the program with lc_panic, which names the call that would make it,
 * before that call changes anything, in every build: ld_hashmap_set of a
 * key the map does not hold, the key iterate's function has just removed
 * among them, and inside clear's pass of any key; ld_hashmap_remove of
 * any other key the map holds; ld_hashmap_remove_if; ld_hashmap_clear;
 * and ld_hashmap_destroy. Only a mistake of the program makes such a
 * change: an insert may grow the table, and a removal moves the entries
 * after it back a slot, so the pass would skip entries or give some
 * twice. A new value moves nothing, so the pass still gives each entry
 * once, with the value it holds when the pass reaches it.
 * ld_hashmap_remove of a key the map does not hold changes nothing, and
 * returns false, in a pass as outside one. Each pass also checks, after
 * each call of the caller's function, that the map's generation, which
 * each entry added or removed moves on, but for the removal the pass
 * allows, has not moved, and stops the program with lc_panic, naming the
 * pass's own function, if it has.
 *
 * The fields of both structs are the map's own: a program reads and
 * writes none of them but through these functions, and ld_hashmap_check
 * finds what a stray write into them breaks, as far as it can tell. An
 * entry is 32 bytes
 * on x86_64 and aarch64, as each field is 8: its key's copy and the
 * caller's value, two pointers, then the key's hash and its length, which
 * a probe compares, in that order, before it compares any of the key's
 * bytes. How far an entry lies past its home slot, which Robin Hood
 * hashing compares, is not kept, as its slot and its hash give it. The
 * map is 80 bytes on both: seven fields of 8, its 16-byte key, then four
 * flags and two counts of a byte each in the 8 bytes after it: whether it
 * holds its key, whether ld_hashmap_clear's pass is going on, whether its
 * key is the caller's, whether its table's rekey is spent, and the rekeys
 * it made and skipped.
 *
 * Misuse, and the answer each function gives it, the same in every build
 * but for what LD_PARANOID adds; README.md's "Misuse" gives the rule. An
 * error is an lc_result's .error; a trap is lc_panic, which names the call
 * and ends the process.
 *
 *   A NULL map, key, func or     Undefined: each is declared nonnull. A
 *   predicate, find's value,     value to set, remove's value,
 *   or a NULL key for            user_data, context and value_free may
 *   create_keyed                 be NULL.
 *   A size that does not fit     set of a key the map does not hold:
 *                                LC_ERR_NOMEM, when a larger table's size
 *                                in bytes would not fit in a size_t; the
 *                                map is as it was. A set of a key it holds
 *                                never grows the table.
 *   No memory                    set of a key the map does not hold:
 *                                LC_ERR_NOMEM; the map is as it was. A set
 *                                of a key it holds allocates nothing. A
 *                                rekey's table: none; the rekey is
 *                                skipped, and the set succeeds.
 *   No key from the kernel       set, on a map of ld_hashmap_create with no
 *                                table yet: lc_random_bytes's error; the
 *                                map is as it was. A rekey's key: none;
 *                                the rekey is skipped, and the set
 *                                succeeds.
 *   A full map                   None: a set of a key the map does not
 *                                hold grows it, or fails as above.
 *   A key the map does not hold  find and remove: false, with *value NULL.
 *                                contains: false. get: NULL, as for a key
 *                                it holds with a NULL value.
 *   A change during a pass       A trap, before the call changes anything,
 *                                naming it: set of a key the map does not
 *                                hold, remove of any key but the one
 *                                iterate's function was given, remove_if,
 *                                clear and destroy (Passes, above); and
 *                                inside clear's pass, a set of any key. A
 *                                set of a key it holds is no misuse in
 *                                the passes of iterate and remove_if.
 *   A broken map, such as a      check: a trap, which names the
 *   count that is not the        invariant that broke. Each pass: a trap,
 *   number of entries            naming its function, when the generation
 *                                moved during it. The other functions do
 *                                not look for one: undefined. In a build
 *                                with LD_PARANOID each that may change the
 *                                map checks it as it returns, and traps
 *                                so.
 *   Threads                      One thread at a time, or any number that
 *                                only read, with get, find, contains,
 *                                count and check; iterate is no read, as
 *                                it records its pass in the map. Calls
 *                                that overlap otherwise are a data race:
 *                                undefined, and not detected.
 *   After destroy                Empty, as ld_hashmap_create makes it: it
 *                                may be used, and destroyed, again.
 *   Never made                   Undefined.
 */

typedef struct {
    char    *key;       /* the map's copy of the key, with its NUL, or NULL: an empty slot */
    void    *value;     /* the caller's pointer */
    uint64_t hash;      /* the key's SipHash-1-3 under the map's key: its low bits pick its home slot */
    size_t   length;    /* the key's length in bytes, its NUL not counted */
} ld_hashmap_entry;

typedef struct {
    ld_hashmap_entry *entries;      /* flat array of entries, or NULL */
    size_t            capacity;     /* total slots: 0, or a power of two of at least 16 */
    size_t            count;        /* occupied slots */
    uint64_t          generation;   /* moves on with each entry added or removed, but the
                                       removal a pass allows; a new value does not move it */
    size_t            passes;       /* the passes going on over the map, one inside another */
    size_t            pass_slot;    /* the slot of the entry the one pass of ld_hashmap_iterate
                                       gave its function, or SIZE_MAX: none, or it was removed */
    size_t            longest;      /* no entry lies more slots past its home slot: the most any
                                       did since the table was filled, by a growth or a rekey,
                                       or emptied, by ld_hashmap_clear; 0 with no table */
    uint8_t           hash_key[16]; /* the SipHash key when keyed, else zeros */
    bool              keyed;        /* hash_key is the map's key; always so with entries */
    bool              clearing;     /* ld_hashmap_clear's pass is going on: no change at all */
    bool              callers_key;  /* hash_key is the caller's, of ld_hashmap_create_keyed,
                                       which the map never replaces */
    bool              rekey_spent;  /* the table passed the probe bound, and had its one rekey,
                                       made or skipped */
    uint8_t           rekeys;       /* rekeys made since the map was made or destroyed */
    uint8_t           rekeys_skipped; /* rekeys the probe bound called for and the map did not
                                       make: their table or key could not be had, or the key
                                       is the caller's */
} ld_hashmap;

/*
 * An empty map, which takes its key from the kernel's random pool, with
 * lc_random_bytes, when its first ld_hashmap_set allocates its table.
 * It allocates nothing and makes no system call, and it cannot fail.
 */
ld_hashmap ld_hashmap_create(void);

/*
 * An empty map that hashes with the caller's 16-byte key, which it copies:
 * for tests that must place keys the same way on every run, and for
 * programs that cannot make the getrandom system call, as under a seccomp
 * filter. It allocates nothing and makes no system call, and it cannot
 * fail. A NULL key is undefined.
 *
 * The map never replaces the key: where a map of ld_hashmap_create would
 * take a new one, when a probe passes the bound (see "The probe bound"
 * above), it only notes that it passed, so its keys stay where the
 * caller's key places them, and its sets never call getrandom.
 *
 * Give each map a key of its own, as secret and as random as one of
 * lc_random_bytes. The cost of the map's operations stays near its
 * expected value only while no one who chooses its keys knows the key.
 * And two maps of the same key place the same keys alike: iterating one
 * gives its keys in the order of their slots in the other, so copying the
 * one into the other by iterating it fills the second's table from one
 * end, and its inserts cost many times what inserting the keys in random
 * order does, at a load of the table near 0.6.
 */
[[gnu::nonnull(1)]]
ld_hashmap ld_hashmap_create_keyed(const uint8_t key[16]);

/*
 * Free the map's entries and its keys' copies, and wipe its key, with
 * stores that the compiler keeps. The map is then empty, as
 * ld_hashmap_create makes it: its next ld_hashmap_set takes a new key from
 * the kernel's random pool, even when ld_hashmap_create_keyed made it.
 * It makes no system call but the heap's. Inside a pass over the map it
 * stops the program with lc_panic, and frees nothing (see Passes above).
 * A NULL map is undefined.
 */
[[gnu::nonnull(1)]]
void ld_hashmap_destroy(ld_hashmap *map);

/*
 * Map key to value: give a key the map holds a new value, or add a key it
 * does not hold.
 *
 * A key the map holds keeps its entry, its copy of the key and its place:
 * set replaces the value in place. It copies nothing, allocates nothing,
 * grows nothing, makes no system call and moves no entry, so it cannot
 * fail, and the passes of ld_hashmap_iterate and ld_hashmap_remove_if
 * allow it (see Passes above).
 *
 * A key the map does not hold is copied, and may first make the map
 * allocate a larger table, which it does when one more entry would fill
 * more than 3/4 of the slots. A map of ld_hashmap_create with no table yet
 * also takes its key from the kernel's random pool, with lc_random_bytes.
 *
 * When the new entry, or one it moves on, then lies further past its home
 * slot than the probe bound, for the first time since the table was made,
 * a map of ld_hashmap_create rekeys, after the key is added (see "The
 * probe bound" above): it allocates a second table of the same size, takes
 * a new key with lc_random_bytes, so a set may call getrandom at any time,
 * and takes time in proportion to the capacity and to the keys' lengths.
 * Keys chosen by one who does not know the map's key make a set do so with
 * a chance below 2^-50. A rekey that cannot be done is skipped, and
 * changes nothing; the set returns error 0 all the same. A program that a
 * filter would kill for calling getrandom makes its maps with
 * ld_hashmap_create_keyed, whose sets never call it.
 *
 * Returns error 0, or:
 *
 *   LC_ERR_NOMEM  the key's copy or the larger table could not be
 *                 allocated, or the size of a larger table does not fit
 *                 in a size_t
 *   lc_random_bytes's error, as LC_ERR_PERM or LC_ERR_NOSYS when a
 *                 seccomp filter refuses getrandom
 *
 * On an error the map is as it was: the same table, keys and values, and
 * no key taken. Inside a pass over the map, a set of a key the map does
 * not hold stops the program with lc_panic, and changes nothing, and so
 * does a set of any key inside the pass of ld_hashmap_clear (see Passes
 * above). A NULL map or key is undefined; value may be NULL.
 */
[[nodiscard, gnu::nonnull(1, 2)]]
lc_result ld_hashmap_set(ld_hashmap *map, const char *key, void *value);

/*
 * The value the map holds for key, or NULL when it does not hold key. A
 * key held with a NULL value gives NULL too: a map whose values may be
 * NULL tells the two apart with ld_hashmap_find. It allocates nothing and
 * makes no system call. A NULL map or key is undefined.
 */
[[gnu::nonnull(1, 2)]]
void *ld_hashmap_get(const ld_hashmap *map, const char *key);

/*
 * Look key up: true, with the value the map holds for it, NULL or not, in
 * *value, when the map holds key; false, with NULL in *value, when it does
 * not. It allocates nothing and makes no system call. A NULL map, key or
 * value is undefined.
 */
[[nodiscard, gnu::nonnull(1, 2, 3)]]
bool ld_hashmap_find(const ld_hashmap *map, const char *key, void **value);

/*
 * Remove key, and free the map's copy of it: true, with the value the map
 * held for it in *value, when the map held key; false, with NULL in
 * *value, when it did not, and then it changes nothing. value may be NULL,
 * when the caller needs no value: then it writes none.
 *
 * Inside a pass over the map, the function of ld_hashmap_iterate may
 * remove the key it was given, when that pass is the only one going on
 * over the map; the pass then goes on as ld_hashmap_iterate says. Removing
 * any other key the map holds inside a pass stops the program with
 * lc_panic, and removes nothing (see Passes above). It allocates nothing,
 * and makes no system call but the heap's and lc_panic's. A NULL map or
 * key is undefined. value is checked for NULL, so it is not declared
 * nonnull: that would let the compiler drop the check.
 */
[[gnu::nonnull(1, 2)]]
bool ld_hashmap_remove(ld_hashmap *map, const char *key, void **value);

/* Whether the map holds key, whatever its value. It allocates nothing and
 * makes no system call. A NULL map or key is undefined. */
[[gnu::nonnull(1, 2)]]
bool ld_hashmap_contains(const ld_hashmap *map, const char *key);

/* Get number of entries. A NULL map is undefined. */
[[gnu::nonnull(1)]]
size_t ld_hashmap_count(const ld_hashmap *map);

/*
 * Call func(key, value, user_data) for each entry the map holds when the
 * pass starts, once each, until func returns false. key is the map's own
 * copy of the entry's key. The order is that of the slots, from the one
 * after the table's first empty slot.
 *
 * func may remove the key it was given, with ld_hashmap_remove, which
 * frees the map's copy, so func must not use key after it: the pass then
 * still gives every other entry it started with once, and none twice.
 * func may also give any key the map holds a new value, with
 * ld_hashmap_set: an entry the pass has not reached yet is then given with
 * its new value. Those are the changes it allows; any other stops the
 * program (see Passes above).
 *
 * A pass inside another over the same map, as func may make, gives the
 * entries in the same way, and its own function may change no more than
 * the values of keys the map holds; inside ld_hashmap_clear's pass, as its
 * value_free may make, nothing at all. An empty map has no entry to give,
 * and the pass returns at once. It
 * allocates nothing and makes no system call but lc_panic's, and takes
 * time in proportion to the table's capacity. A NULL map or func is
 * undefined; user_data may be NULL.
 */
[[gnu::nonnull(1, 2)]]
void ld_hashmap_iterate(ld_hashmap *map,
                        bool (*func)(const char *key, void *value, void *user_data),
                        void *user_data);

/*
 * Remove each entry for which predicate(key, value, context) returns
 * true, and return how many it removed. predicate is given each entry the
 * map holds when the call starts, once each, in the order
 * ld_hashmap_iterate would give them. key is the map's own copy, which
 * the map frees once predicate returns true, so predicate must not keep
 * it; value is the caller's, and predicate may free what it points to
 * before it returns true, as the map then forgets it.
 *
 * The call is a pass over the map (see Passes above), and predicate may
 * make one change: give a key the map holds a new value, with
 * ld_hashmap_set. A new value for the key it was given goes with the
 * entry when predicate returns true. Any other change, even the removal
 * of the key it was given, stops the program with lc_panic. Called inside
 * another pass over the map, it stops the program too, and removes
 * nothing.
 *
 * The map keeps its table, which does not shrink, and its key. It
 * allocates nothing, and makes no system call but the heap's, as it frees
 * the keys' copies, and lc_panic's. It takes time in proportion to the
 * table's capacity. It returns the count, and not an error, because it
 * cannot fail: the count tells the caller how many values it gave up,
 * without counting them in predicate. A NULL map or predicate is
 * undefined; context may be NULL.
 */
[[gnu::nonnull(1, 2)]]
size_t ld_hashmap_remove_if(ld_hashmap *map,
                            bool (*predicate)(const char *key, void *value, void *context),
                            void *context);

/*
 * Remove every entry: call value_free(value) once for each entry, NULL
 * values too, when value_free is not NULL, then free each key's copy.
 * lc_heap_free is such a value_free, for values of the heap.
 *
 * The map keeps its table, its slots all empty, and its key, so the sets
 * that follow allocate no table until it fills again and take no new key;
 * ld_hashmap_destroy frees the one and wipes the other. The table keeps
 * its rekey too, spent or not: only a growth gives a new one (see "The
 * probe bound" above). value_free is called before any entry is removed,
 * so the map it may read holds every entry still. The call is a pass over
 * the map (see Passes above), which allows no change: value_free, and the
 * function of any pass of ld_hashmap_iterate it makes, may not even give
 * a key the map holds a new value, as value_free would then never be
 * given the new value of an entry it was given, nor the old value of one
 * it was not given yet. So value_free is given each value the map holds
 * when the call starts. A change, a set of any key among them, stops the
 * program with lc_panic. Called inside another pass over the map, it
 * stops the program too, and removes nothing.
 *
 * It allocates nothing, and makes no system call but the heap's, as it
 * frees the keys' copies, and lc_panic's. It takes time in proportion to
 * the table's capacity. It returns nothing, as it cannot fail and
 * ld_hashmap_count before it tells how many entries it removed. A NULL map
 * is undefined. value_free may be NULL, which it checks, so it is not
 * declared nonnull: that would let the compiler drop the check.
 */
[[gnu::nonnull(1)]]
void ld_hashmap_clear(ld_hashmap *map, void (*value_free)(void *value));

/*
 * Check the map's invariants: return when each holds, and stop the
 * program with lc_panic, naming ld_hashmap_check and the invariant that
 * does not, when one does not, as a stray write into the map or its table
 * can make. They are, in the order it checks them:
 *
 *   - A map of capacity 0 has no table, no entries and no pass going on
 *     over it, a longest distance of 0, and no rekey spent or counted. One
 *     of a capacity above 0 has a table and its key; the capacity is a
 *     power of two of at least 16, whose table's size in bytes fits in a
 *     size_t; the count is at most 3/4 of it; and the longest distance is
 *     below it.
 *   - The probe bound (see above): a longest distance past it only once
 *     the table's rekey is spent; and the rekeys made and skipped count
 *     one for each table that spent its rekey, so at least 1 when this
 *     one has, and at most one for each table the map has had since it
 *     was made or destroyed, of 16 slots up to its capacity.
 *   - A map with no key has 16 zeros for one, as made and as destroy
 *     wipes it. A map with the caller's key has a key, and made no rekey.
 *   - The passes' marks (see Passes above): the slot of the entry
 *     ld_hashmap_iterate gave its function, and the mark of
 *     ld_hashmap_clear's pass, are set only while a pass goes on, never
 *     both, and that slot is one of the table that holds an entry.
 *   - Each slot of the table, in turn. An empty one is all zero. An
 *     entry's length is that of its key's copy, and its hash that key's
 *     SipHash-1-3 under the map's key. It lies no further from its home
 *     slot, which its hash picks, than the map's longest distance, nor
 *     than one past the entry before it, nor past its home slot after an
 *     empty slot: Robin Hood's order, by which a probe for a key stops
 *     early.
 *   - The count is the number of entries.
 *
 * It does not look for two entries of one key, which takes more than time
 * in proportion to the table in the worst case, with no memory of its
 * own; nor at the generation, which only moves on, and which a check has
 * no earlier value of to compare with, where each pass has.
 *
 * It takes time in proportion to the capacity and to the keys' lengths,
 * as it hashes each key once, allocates nothing, changes nothing and makes
 * no system call but lc_panic's. It may be called whenever
 * ld_hashmap_count may: from the one thread that uses the map, or from any
 * of the threads that only read it, and inside a pass over the map, by
 * the caller's function, as it only reads. A build with LD_PARANOID
 * defined calls it as each function that may change the map returns,
 * inside a pass too, as README.md says. A NULL map is undefined.
 */
[[gnu::nonnull(1)]]
void ld_hashmap_check(const ld_hashmap *map);

#endif
