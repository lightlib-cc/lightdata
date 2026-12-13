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
 *   ld_hashmap_destroy(&map);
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
 * Passes. ld_hashmap_iterate, ld_hashmap_remove_if and ld_hashmap_clear
 * each call a function of the caller's for the map's entries: while one
 * of them runs, a pass is going on over the map. Inside a pass, the
 * caller's function may read the map, with ld_hashmap_get,
 * ld_hashmap_contains, ld_hashmap_count and a pass of ld_hashmap_iterate
 * of its own, and it may make one change: ld_hashmap_iterate's function
 * may remove the key it was given, with ld_hashmap_remove, when no other
 * pass over the map is going on. Any other change stops the program with
 * lc_panic, which names the call that would make it, before that call
 * changes anything, in every build: ld_hashmap_set, of a new key or of
 * one the map holds; ld_hashmap_remove of any other key the map holds;
 * ld_hashmap_remove_if; ld_hashmap_clear; and ld_hashmap_destroy. Only a
 * mistake of the program makes such a change: an insert may grow the
 * table, and a removal moves the entries after it back a slot, so the
 * pass would skip entries or give some twice. ld_hashmap_remove of a key
 * the map does not hold changes nothing, and returns NULL, in a pass as
 * outside one. Each pass also checks, after each call of the caller's
 * function, that the map's generation, which every other change moves
 * on, has not moved, and stops the program with lc_panic, naming the
 * pass's own function, if it has.
 *
 * The fields of both structs are the map's own: a program reads and
 * writes none of them but through these functions.
 *
 * Misuse, and the answer each function gives it, the same in every build;
 * README.md's "Misuse" gives the rule. An error is an lc_result's .error;
 * a trap is lc_panic, which names the call and ends the process.
 *
 *   A NULL map, key, func or     Undefined: each is declared nonnull.
 *   predicate, or a NULL key     value, user_data, context and
 *   for create_keyed             value_free may be NULL.
 *   A size that does not fit     set: LC_ERR_NOMEM, when a larger table's
 *                                size in bytes would not fit in a size_t;
 *                                the map is as it was.
 *   No memory                    set: LC_ERR_NOMEM; the map holds the keys
 *                                and values it held.
 *   No key from the kernel       set, on a map of ld_hashmap_create with no
 *                                table yet: lc_random_bytes's error; the
 *                                map is as it was.
 *   A full map                   None: it grows, or fails as above.
 *   A key the map does not hold  get and remove: NULL. contains: false.
 *   A change during a pass       A trap, before the call changes anything,
 *                                naming it: set, remove of any key but the
 *                                one iterate's function was given,
 *                                remove_if, clear and destroy (Passes,
 *                                above).
 *   A broken count found         A generation that moved during a pass: a
 *                                trap, naming the pass's function. The
 *                                rest is not looked for: undefined.
 *   Threads                      One thread at a time, or any number that
 *                                only read, with get, contains and count;
 *                                iterate is no read, as it records its
 *                                pass in the map. Calls that overlap
 *                                otherwise are a data race: undefined, and
 *                                not detected.
 *   After destroy                Empty, as ld_hashmap_create makes it: it
 *                                may be used, and destroyed, again.
 *   Never made                   Undefined.
 */

typedef struct {
    char    *key;       /* heap-allocated copy of key string, or NULL if empty */
    void    *value;     /* user pointer */
    uint64_t hash;      /* the key's SipHash-1-3 under the map's key */
    size_t   distance;  /* Robin Hood: slots past the one its hash picks */
} ld_hashmap_entry;

typedef struct {
    ld_hashmap_entry *entries;      /* flat array of entries, or NULL */
    size_t            capacity;     /* total slots: 0, or a power of two of at least 16 */
    size_t            count;        /* occupied slots */
    uint64_t          generation;   /* moves on with each change, but the removal a pass allows */
    size_t            passes;       /* the passes going on over the map, one inside another */
    size_t            pass_slot;    /* the slot of the entry the one pass of ld_hashmap_iterate
                                       gave its function, or SIZE_MAX: none, or it was removed */
    uint8_t           hash_key[16]; /* the SipHash key when keyed, else zeros */
    bool              keyed;        /* hash_key is the map's key; always so with entries */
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
 * Set a key-value pair. Overwrites if key exists.
 *
 * It copies key, and may allocate a larger table. A map of
 * ld_hashmap_create with no table yet first takes its key from the
 * kernel's random pool, with lc_random_bytes. Returns error 0, or:
 *
 *   LC_ERR_NOMEM  the table or the key's copy could not be allocated, or
 *                 the size of a larger table does not fit in a size_t
 *   lc_random_bytes's error, as LC_ERR_PERM or LC_ERR_NOSYS when a
 *                 seccomp filter refuses getrandom: the map is left with
 *                 no key and no table, as it was
 *
 * On an error the map holds the keys and values it held before. Inside a
 * pass over the map it stops the program with lc_panic, whether key is new
 * or not, and changes nothing (see Passes above). A NULL map or key is
 * undefined; value may be NULL.
 */
[[nodiscard, gnu::nonnull(1, 2)]]
lc_result ld_hashmap_set(ld_hashmap *map, const char *key, void *value);

/* Get value by key. Returns NULL if not found. A NULL map or key is
 * undefined. */
[[gnu::nonnull(1, 2)]]
void *ld_hashmap_get(const ld_hashmap *map, const char *key);

/*
 * Remove a key, and free the map's copy of it. Returns the removed value,
 * or NULL if not found.
 *
 * Inside a pass over the map, the function of ld_hashmap_iterate may
 * remove the key it was given, when that pass is the only one going on
 * over the map; the pass then goes on as ld_hashmap_iterate says. Removing
 * any other key the map holds inside a pass stops the program with
 * lc_panic, and removes nothing (see Passes above). It allocates nothing,
 * and makes no system call but the heap's and lc_panic's. A NULL map or
 * key is undefined.
 */
[[gnu::nonnull(1, 2)]]
void *ld_hashmap_remove(ld_hashmap *map, const char *key);

/* Check if key exists. A NULL map or key is undefined. */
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
 * That is the one change it allows; any other stops the program (see
 * Passes above).
 *
 * A pass inside another over the same map, as func may make, gives the
 * entries in the same way, and its own function may change nothing. An
 * empty map has no entry to give, and the pass returns at once. It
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
 * change nothing, not even remove the key it was given: any change stops
 * the program with lc_panic. Called inside another pass over the map, it
 * stops the program too, and removes nothing.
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
 * ld_hashmap_destroy frees the one and wipes the other. value_free is
 * called before any entry is removed, so the map it may read holds every
 * entry still. The call is a pass over the map (see Passes above), and
 * value_free may change nothing: any change stops the program with
 * lc_panic. Called inside another pass over the map, it stops the program
 * too, and removes nothing.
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

#endif
