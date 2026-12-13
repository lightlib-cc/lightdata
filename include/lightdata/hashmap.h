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
 */

typedef struct {
    char    *key;       /* heap-allocated copy of key string, or NULL if empty */
    void    *value;     /* user pointer */
    uint32_t hash;      /* cached hash */
    uint32_t distance;  /* Robin Hood: probe distance from ideal position */
} ld_hashmap_entry;

typedef struct {
    ld_hashmap_entry *entries;   /* flat array of entries */
    size_t            capacity;  /* total slots */
    size_t            count;     /* occupied slots */
} ld_hashmap;

/* An empty map. It allocates nothing yet. */
ld_hashmap ld_hashmap_create(void);

/* Free the map's entries. */
void ld_hashmap_destroy(ld_hashmap *map);

/* Set a key-value pair. Overwrites if key exists. */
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
