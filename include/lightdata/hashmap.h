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
 * The fields of both structs are the map's own: a program reads and
 * writes none of them but through these functions.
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
 * fail.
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
ld_hashmap ld_hashmap_create_keyed(const uint8_t key[16]);

/*
 * Free the map's entries and its keys' copies, and wipe its key, with
 * stores that the compiler keeps. The map is then empty, as
 * ld_hashmap_create makes it: its next ld_hashmap_set takes a new key from
 * the kernel's random pool, even when ld_hashmap_create_keyed made it.
 * It makes no system call but the heap's.
 */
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
 * On an error the map holds the keys and values it held before.
 */
[[nodiscard]] lc_result ld_hashmap_set(ld_hashmap *map, const char *key, void *value);

/* Get value by key. Returns NULL if not found. */
void *ld_hashmap_get(const ld_hashmap *map, const char *key);

/* Remove a key. Returns the removed value, or NULL if not found. */
void *ld_hashmap_remove(ld_hashmap *map, const char *key);

/* Check if key exists. */
bool ld_hashmap_contains(const ld_hashmap *map, const char *key);

/* Get number of entries. */
size_t ld_hashmap_count(const ld_hashmap *map);

/* Iterate: call func(key, value, user_data) for each entry.
 * Return false from func to stop early. */
void ld_hashmap_iterate(const ld_hashmap *map,
                        bool (*func)(const char *key, void *value, void *user_data),
                        void *user_data);

#endif
