/*
 * containers.c — implementations for array, hashmap, ringbuf, list.
 */

#include <lightdata/array.h>
#include <lightdata/hashmap.h>
#include <lightdata/ringbuf.h>
#include <lightdata/list.h>
#include <lightc/heap.h>
#include <lightc/random.h>
#include <lightc/string.h>
#include <stdatomic.h>

#include "internal.h"

/* ========================================================================
 * Helpers
 * ======================================================================== */

static size_t next_power_of_2(size_t n) {
    if (n == 0) return 1;
    n--;
    n |= n >> 1;
    n |= n >> 2;
    n |= n >> 4;
    n |= n >> 8;
    n |= n >> 16;
#if __SIZE_MAX__ > 0xffffffffu
    n |= n >> 32;   /* only on a 64-bit size_t; `>> 32` would be UB on 32-bit */
#endif
    return n + 1;
}

/* ========================================================================
 * ld_array — Dynamic growable array
 *
 * An array of element_size 0 never gets a buffer: push, insert and
 * reserve refuse it before they size one. Once an array has a buffer, it
 * holds capacity elements, capacity * element_size bytes, a product that
 * ld_array_reserve checked before it allocated them. So that product,
 * and each count * element_size and index * element_size below, with
 * index <= count <= capacity, fits in a size_t.
 * ======================================================================== */

#define ARRAY_INITIAL_CAPACITY 8

ld_array ld_array_create(size_t element_size) {
    /* create cannot fail, so it keeps an element_size of 0, and the first
     * call that would size a buffer for it refuses it. */
    return (ld_array){
        .data         = NULL,
        .element_size = element_size,
        .count        = 0,
        .capacity     = 0,
    };
}

void ld_array_destroy(ld_array *arr) {
    lc_heap_free(arr->data);
    arr->data     = NULL;
    arr->count    = 0;
    arr->capacity = 0;
}

lc_result ld_array_reserve(ld_array *arr, size_t min_capacity) {
    /* Elements of 0 bytes need a buffer of 0 bytes, and lc_heap_reallocate
     * to a size of 0 is a free: the buffer would go, and capacity would
     * still claim room in it. */
    if (arr->element_size == 0) return lc_err(LC_ERR_INVAL);
    if (min_capacity <= arr->capacity) return lc_ok(0);

    size_t new_cap = arr->capacity ? arr->capacity : ARRAY_INITIAL_CAPACITY;
    while (new_cap < min_capacity) {
        /* Doubling past SIZE_MAX/2 would wrap to 0 and loop forever — clamp to
         * the requested capacity and let the allocation decide. */
        if (new_cap > SIZE_MAX / 2) { new_cap = min_capacity; break; }
        new_cap *= 2;
    }

    /* new_cap * element_size wrapping would under-allocate while reporting a
     * huge capacity, making every subsequent push an out-of-bounds write. */
    size_t new_size;
    if (__builtin_mul_overflow(new_cap, arr->element_size, &new_size))
        return lc_err(LC_ERR_NOMEM);
    lc_result_ptr alloc = lc_heap_reallocate(arr->data, new_size);
    if (lc_ptr_is_err(alloc)) return lc_err(LC_ERR_NOMEM);

    arr->data     = alloc.value;
    arr->capacity = new_cap;
    return lc_ok(0);
}

/* Byte offset of `p` inside the array's buffer, its spare capacity
 * included, or SIZE_MAX if `p` does not point into it. Lets push and
 * insert copy the right bytes from an `element` in the buffer: a live one,
 * as in ld_array_push(&a, ld_array_get(&a, 0)), which a growth can move,
 * or one past the count, such as an element just popped, which an
 * insert's shift can overwrite. */
static size_t array_alias_offset(const ld_array *arr, const void *p) {
    if (arr->data == NULL) return SIZE_MAX;
    uintptr_t base = (uintptr_t)arr->data, q = (uintptr_t)p;
    if (q < base || q - base >= arr->capacity * arr->element_size) return SIZE_MAX;
    return (size_t)(q - base);
}

/* Swap the size bytes at a with the size bytes at b, which do not overlap,
 * a piece at a time through the stack. */
static void array_swap_bytes(uint8_t *a, uint8_t *b, size_t size) {
    uint8_t piece[64];
    while (size > 0) {
        size_t n = size < sizeof piece ? size : sizeof piece;
        lc_bytes_copy(piece, a, n);
        lc_bytes_copy(a, b, n);
        lc_bytes_copy(b, piece, n);
        a += n;
        b += n;
        size -= n;
    }
}

lc_result_ptr ld_array_push(ld_array *arr, const void *element) {
    if (arr->element_size == 0) return lc_err_ptr(LC_ERR_INVAL);
    size_t off = array_alias_offset(arr, element);
    if (arr->count == arr->capacity) {
        lc_result r = ld_array_reserve(arr, arr->count + 1);
        if (lc_is_err(r)) return lc_err_ptr(r.error);
        /* The growth may have moved the buffer, and the element with it. */
        if (off != SIZE_MAX) element = arr->data + off;
    }
    uint8_t *dst = arr->data + arr->count * arr->element_size;
    /* An element in the buffer may overlap the slot it goes to: an element
     * just popped is that slot. */
    if (off != SIZE_MAX)
        lc_bytes_move(dst, element, arr->element_size);
    else
        lc_bytes_copy(dst, element, arr->element_size);
    arr->count++;
    return lc_ok_ptr(dst);
}

bool ld_array_pop(ld_array *arr, void *out) {
    if (arr->count == 0) return false;
    arr->count--;
    uint8_t *src = arr->data + arr->count * arr->element_size;
    /* out may be in the buffer, the slot popped included. */
    lc_bytes_move(out, src, arr->element_size);
    return true;
}

void *ld_array_get(const ld_array *arr, size_t index) {
    if (index >= arr->count) return NULL;
    return arr->data + index * arr->element_size;
}

size_t ld_array_count(const ld_array *arr) {
    return arr->count;
}

bool ld_array_is_empty(const ld_array *arr) {
    return arr->count == 0;
}

void ld_array_clear(ld_array *arr) {
    arr->count = 0;
}

lc_result_ptr ld_array_insert(ld_array *arr, size_t index, const void *element) {
    if (arr->element_size == 0 || index > arr->count) return lc_err_ptr(LC_ERR_INVAL);
    size_t off = array_alias_offset(arr, element);
    if (arr->count == arr->capacity) {
        lc_result r = ld_array_reserve(arr, arr->count + 1);
        if (lc_is_err(r)) return lc_err_ptr(r.error);
    }
    /* The tail, the bytes [start, end), moves right by size, into the
     * slot at end, which the reserve made sure of. */
    size_t size = arr->element_size;
    size_t start = index * size, end = arr->count * size;
    uint8_t *slot = arr->data + start;
    if (off != SIZE_MAX) {
        /* The element is in the buffer, which the growth may have moved.
         * Each comparison below is of offsets in it, so none wraps. */
        bool in_tail = off >= start && off < end && end - off >= size;
        bool before  = off < start && start - off >= size;
        bool past    = off >= end && off - end >= size;
        if (!in_tail && !before && !past) {
            /* It lies across start or end, or in the slot at end: the
             * shift would overwrite some of its bytes before the copy read
             * them. So move it into the slot at end first, and carry it
             * down to index, swapping it with each element before it. */
            lc_bytes_move(arr->data + end, arr->data + off, size);
            for (size_t at = end; at > start; at -= size)
                array_swap_bytes(arr->data + at - size, arr->data + at, size);
            arr->count++;
            return lc_ok_ptr(slot);
        }
        /* In the tail, the shift moves it with the rest, to off + size,
         * below end + size, the buffer's size or less. Before the slot,
         * or past the slot at end, the shift does not touch it. Either way
         * it no longer overlaps the slot it is copied to. */
        if (in_tail) off += size;
        element = arr->data + off;
    }
    if (end > start) lc_bytes_move(slot + size, slot, end - start);
    lc_bytes_copy(slot, element, size);
    arr->count++;
    return lc_ok_ptr(slot);
}

lc_result ld_array_remove(ld_array *arr, size_t index) {
    if (index >= arr->count) return lc_err(LC_ERR_INVAL);
    uint8_t *slot = arr->data + index * arr->element_size;
    size_t tail_bytes = (arr->count - index - 1) * arr->element_size;
    if (tail_bytes > 0) {
        lc_bytes_move(slot, slot + arr->element_size, tail_bytes);
    }
    arr->count--;
    return lc_ok(0);
}

void *ld_array_data(const ld_array *arr) {
    return arr->data;
}

/* ========================================================================
 * ld_hashmap — Hash map with Robin Hood open addressing
 *
 * Each map hashes its keys with SipHash-1-3 under a key of its own, for
 * the reasons <lightdata/hashmap.h> gives: where a key lands looks random
 * to whoever does not know the map's key, so the cost of an operation
 * does not depend on the keys chosen, and two maps place the same keys
 * differently. The hash is 64 bits, and each entry caches it, with its
 * key's length. A key's home slot is the hash's low bits, as many as the
 * table has slots, a power of two; slot indexes and distances are size_t.
 * An entry's distance, how many slots past its home slot it lies, is not
 * stored: it is its slot's index less its hash, modulo the capacity
 * (hashmap_distance), so an entry moved back a slot is one nearer home
 * with no field to change.
 *
 * A probe compares an entry's hash with the key's, then its length, then
 * its bytes: so no probe scans a key for its end, and only an entry of
 * the same 64-bit hash and length has its bytes read.
 *
 * Two invariants bound the arithmetic below, beside the checks in
 * ld_hashmap_grown_size:
 *   - A table of capacity slots was allocated, so capacity * sizeof an
 *     entry fits in a size_t, and capacity is far below SIZE_MAX.
 *   - count stays at most 3/4 of capacity, as only a set of a key the map
 *     does not hold adds an entry, and it grows the table first when it
 *     must. So count + 1 does not wrap, every table has an empty slot, and
 *     each walk along the slots below meets one, or stops sooner, within
 *     capacity steps: a distance is below capacity.
 *
 * A set of a key the map holds looks for it before anything else, and
 * replaces its value in its slot: it copies, allocates and moves nothing,
 * so it cannot fail, and leaves the generation where it was. A set of a
 * key the map does not hold makes each allocation it needs, and takes the
 * map's key when it has none, before it changes the map, so a failure of
 * any of them leaves the map as it was.
 *
 * A pass, <lightdata/hashmap.h> says, is ld_hashmap_iterate,
 * ld_hashmap_remove_if or ld_hashmap_clear while it calls the caller's
 * function. passes counts those going on, one inside another, and each
 * call that would add or remove an entry refuses, by ld_trap, while it is
 * not 0, but one: ld_hashmap_remove of the slot in pass_slot, which the
 * one pass of ld_hashmap_iterate sets before each call of its function,
 * and the removal then sets to SIZE_MAX, so the pass knows to look at that
 * slot again. A new value for a key the map holds moves no entry, so the
 * passes of ld_hashmap_iterate and ld_hashmap_remove_if allow it. That of
 * ld_hashmap_clear allows no change at all, a new value among them, while
 * clearing is set, which is from its first call of value_free to its last,
 * and so through any pass value_free makes inside it: value_free would
 * never be given a value set for an entry it was given, nor the value
 * replaced for one it was not given yet. clearing is a flag, not a count,
 * as ld_hashmap_clear is refused inside any other pass, its own among
 * them. generation moves on with each entry added or removed but that one
 * removal, so a pass that finds it moved after its function returned
 * knows the map changed by a path that did not check passes, and stops
 * the program too.
 * ======================================================================== */

#define HASHMAP_INITIAL_CAPACITY 16

/* What a call that changes the map says, after its name, when it is made
 * inside a pass over the map, which it refuses with ld_trap. */
#define HASHMAP_IN_A_PASS                                                          \
    "called inside a pass over the same map, of ld_hashmap_iterate, "              \
    "ld_hashmap_remove_if or ld_hashmap_clear, which allows no change but a new "  \
    "value for a key the map holds, outside ld_hashmap_clear's pass, and the "     \
    "removal of the key ld_hashmap_iterate gave its function"

/* What ld_hashmap_set says, after its name, inside ld_hashmap_clear's pass,
 * which allows no change at all, a new value for a key the map holds
 * among them. */
#define HASHMAP_IN_CLEAR                                                           \
    "called inside ld_hashmap_clear's pass over the same map, which allows no "    \
    "change at all: value_free would never be given a new value set for an "       \
    "entry it was given, nor the value replaced for one it was not given yet"

/* The most entries a table of capacity slots holds: 3/4 of them, exactly,
 * as capacity is a power of two of at least 16. */
static size_t hashmap_limit(size_t capacity) {
    return capacity - capacity / 4;
}

/* The home slot of hash in a table of capacity slots: its low bits. */
static size_t hashmap_home(uint64_t hash, size_t capacity) {
    return (size_t)hash & (capacity - 1);
}

/* The slot after slot i, the first after the last. i < capacity. */
static size_t hashmap_next(size_t i, size_t capacity) {
    return (i + 1) & (capacity - 1);
}

/* How many slots past its home slot the entry in slot i lies, counting on
 * from the home slot and round the end of the table: below capacity. */
static size_t hashmap_distance(const ld_hashmap_entry *entries, size_t i, size_t capacity) {
    return (i - (size_t)entries[i].hash) & (capacity - 1);
}

/* The hash of the length bytes of key, under the map's key. */
static uint64_t hashmap_hash(const ld_hashmap *map, const char *key, size_t length) {
    return ld_siphash13(map->hash_key, key, length);
}

/* A heap copy of key, its length bytes and its NUL, or NULL. Those bytes
 * are in memory, so length + 1 does not wrap. */
static char *hashmap_copy_key(const char *key, size_t length) {
    lc_result_ptr alloc = lc_heap_allocate(length + 1);
    if (lc_ptr_is_err(alloc)) return NULL;
    char *copy = alloc.value;
    lc_bytes_copy(copy, key, length + 1);
    return copy;
}

/* Where a probe for a key stopped: at the key's slot, when found, or else
 * at the slot a new key of its hash goes to, an empty slot or an entry
 * nearer its home than the key would be, with the key's distance there. */
typedef struct {
    size_t slot;
    size_t distance;
    bool   found;
} hashmap_probe;

/* Look for key, of length bytes and hash hash, in the map's table, which
 * it has. The walk from its home slot stops at an empty slot or at an
 * entry nearer its own home than key would be to its: Robin Hood would
 * have put key before that entry.
 *
 * This, hashmap_slot_of and hashmap_remove_slot are always inlined: called,
 * with the probe returned through memory, they cost a set and a removal
 * about 8 ns more than the code before them did (bench_containers'
 * set+remove), where inlined they cost about what it did. */
[[gnu::always_inline]]
static inline hashmap_probe hashmap_look(const ld_hashmap *map, const char *key, size_t length,
                                         uint64_t hash) {
    size_t capacity = map->capacity;
    size_t i = hashmap_home(hash, capacity);
    for (size_t distance = 0;; distance++) {
        const ld_hashmap_entry *entry = &map->entries[i];
        if (entry->key == NULL || distance > hashmap_distance(map->entries, i, capacity))
            return (hashmap_probe){ .slot = i, .distance = distance, .found = false };
        if (entry->hash == hash && entry->length == length &&
            lc_bytes_compare(entry->key, key, length) == 0)
            return (hashmap_probe){ .slot = i, .distance = distance, .found = true };
        i = hashmap_next(i, capacity);
    }
}

/* The slot that holds key, or SIZE_MAX, which is no slot, when the map
 * does not hold it. */
[[gnu::always_inline]]
static inline size_t hashmap_slot_of(const ld_hashmap *map, const char *key) {
    if (map->count == 0) return SIZE_MAX;
    size_t length = lc_string_length(key);
    hashmap_probe at = hashmap_look(map, key, length, hashmap_hash(map, key, length));
    return at.found ? at.slot : SIZE_MAX;
}

/* Put incoming, which no entry of the table has the key of, in slot i,
 * where its distance is distance: its home slot with 0, or where a probe
 * for its key stopped. Each entry from there on that lies nearer its home
 * than the one carried does gives its slot up to it and is carried on, as
 * Robin Hood places them, up to the first empty slot. */
static void hashmap_place(ld_hashmap_entry *entries, size_t capacity, size_t i,
                          size_t distance, ld_hashmap_entry incoming) {
    while (entries[i].key != NULL) {
        size_t resident = hashmap_distance(entries, i, capacity);
        if (distance > resident) {
            ld_hashmap_entry carried = entries[i];
            entries[i] = incoming;
            incoming = carried;
            distance = resident;
        }
        distance++;
        i = hashmap_next(i, capacity);
    }
    entries[i] = incoming;
}

bool ld_hashmap_grown_size(size_t capacity, size_t *slots, size_t *bytes) {
    size_t grown = HASHMAP_INITIAL_CAPACITY, size;
    if (capacity != 0 && __builtin_mul_overflow(capacity, (size_t)2, &grown)) return false;
    if (__builtin_mul_overflow(grown, sizeof(ld_hashmap_entry), &size)) return false;
    *slots = grown;
    *bytes = size;
    return true;
}

/* The table a map of capacity slots grows to, all its slots empty, and
 * its count of slots in *slots; NULL when its size does not fit in a
 * size_t, or the heap cannot give it. */
static ld_hashmap_entry *hashmap_new_table(size_t capacity, size_t *slots) {
    size_t bytes;
    if (!ld_hashmap_grown_size(capacity, slots, &bytes)) return NULL;
    lc_result_ptr alloc = lc_heap_allocate_zeroed(bytes);
    return lc_ptr_is_err(alloc) ? NULL : alloc.value;
}

/* Move each entry of the map to its place in table, of slots slots, which
 * hashmap_new_table made for it, then free the old table. It cannot fail. */
static void hashmap_move_to(ld_hashmap *map, ld_hashmap_entry *table, size_t slots) {
    if (map->entries) {
        for (size_t i = 0; i < map->capacity; i++) {
            const ld_hashmap_entry *entry = &map->entries[i];
            if (entry->key != NULL) hashmap_place(table, slots, hashmap_home(entry->hash, slots), 0, *entry);
        }
        lc_heap_free(map->entries);
    }
    map->entries  = table;
    map->capacity = slots;
}

ld_hashmap ld_hashmap_create(void) {
    ld_hashmap map = {
        .entries    = NULL,
        .capacity   = 0,
        .count      = 0,
        .generation = 0,
        .passes     = 0,
        .pass_slot  = SIZE_MAX,
        .hash_key   = {0},
        .keyed      = false,
        .clearing   = false,
    };
    return map;
}

ld_hashmap ld_hashmap_create_keyed(const uint8_t key[16]) {
    ld_hashmap map = ld_hashmap_create();
    lc_bytes_copy(map.hash_key, key, sizeof map.hash_key);
    map.keyed = true;
    return map;
}

/* The generation goes on counting, and is not set back to 0, so that what
 * held the map's generation before sees a change. */
void ld_hashmap_destroy(ld_hashmap *map) {
    if (map->passes != 0) ld_trap("ld_hashmap_destroy", HASHMAP_IN_A_PASS);
    if (map->entries) {
        for (size_t i = 0; i < map->capacity; i++) {
            lc_heap_free(map->entries[i].key);
        }
        lc_heap_free(map->entries);
    }
    map->entries  = NULL;
    map->capacity = 0;
    map->count    = 0;
    map->generation++;
    map->pass_slot = SIZE_MAX;
    ld_wipe(map->hash_key, sizeof map->hash_key);
    map->keyed    = false;
}

lc_result ld_hashmap_set(ld_hashmap *map, const char *key, void *value) {
    size_t length = lc_string_length(key);

    /* A key the map holds: its value is replaced in its slot, and nothing
     * else changes, so this is no change the passes of ld_hashmap_iterate
     * and ld_hashmap_remove_if forbid; ld_hashmap_clear's allows none. A
     * map with a table has its key. Each check of clearing is on a path of
     * its own, so a set outside a pass pays for one test of it at most. */
    bool hashed = map->capacity != 0;
    uint64_t hash = 0;
    hashmap_probe at = { .slot = 0, .distance = 0, .found = false };
    if (hashed) {
        hash = hashmap_hash(map, key, length);
        at = hashmap_look(map, key, length, hash);
        if (at.found) {
            if (map->clearing) ld_trap("ld_hashmap_set", HASHMAP_IN_CLEAR);
            map->entries[at.slot].value = value;
            return lc_ok(0);
        }
    }

    /* A new key, which every pass forbids. */
    if (map->passes != 0) {
        if (map->clearing) ld_trap("ld_hashmap_set", HASHMAP_IN_CLEAR);
        ld_trap("ld_hashmap_set", HASHMAP_IN_A_PASS);
    }

    /* What can fail comes first, before the map changes: the key's copy,
     * a larger table when one more entry would fill more than 3/4 of the
     * slots, and, for a map of ld_hashmap_create with no table yet, its
     * key. Each failure gives back what came before it. */
    char *copy = hashmap_copy_key(key, length);
    if (copy == NULL) return lc_err(LC_ERR_NOMEM);
    ld_hashmap_entry *table = NULL;
    size_t slots = 0;
    if (map->capacity == 0 || map->count + 1 > hashmap_limit(map->capacity)) {
        table = hashmap_new_table(map->capacity, &slots);
        if (table == NULL) {
            lc_heap_free(copy);
            return lc_err(LC_ERR_NOMEM);
        }
    }
    if (!map->keyed) {
        lc_result drawn = lc_random_bytes(map->hash_key, sizeof map->hash_key);
        if (lc_is_err(drawn)) {
            ld_wipe(map->hash_key, sizeof map->hash_key);   /* none of it is to be used */
            lc_heap_free(table);
            lc_heap_free(copy);
            return drawn;
        }
        map->keyed = true;
    }

    /* Nothing fails from here. */
    if (!hashed) hash = hashmap_hash(map, key, length);
    ld_hashmap_entry incoming = { .key = copy, .value = value, .hash = hash, .length = length };
    if (table != NULL) {
        hashmap_move_to(map, table, slots);
        hashmap_place(map->entries, map->capacity, hashmap_home(hash, map->capacity), 0, incoming);
    } else {
        hashmap_place(map->entries, map->capacity, at.slot, at.distance, incoming);
    }
    map->count++;
    map->generation++;
    return lc_ok(0);
}

void *ld_hashmap_get(const ld_hashmap *map, const char *key) {
    size_t slot = hashmap_slot_of(map, key);
    return slot == SIZE_MAX ? NULL : map->entries[slot].value;
}

bool ld_hashmap_find(const ld_hashmap *map, const char *key, void **value) {
    size_t slot = hashmap_slot_of(map, key);
    *value = slot == SIZE_MAX ? NULL : map->entries[slot].value;
    return slot != SIZE_MAX;
}

/* Remove the entry in slot idx, free its key's copy, and give its value.
 * The entries after it, up to an empty slot or one in its home slot, move
 * back a slot each, as Robin Hood keeps them, each one slot nearer its
 * home: so none moves past an empty slot, and no empty slot is filled. */
[[gnu::always_inline]]
static inline void *hashmap_remove_slot(ld_hashmap *map, size_t idx) {
    void *removed_value = map->entries[idx].value;
    lc_heap_free(map->entries[idx].key);

    size_t empty = idx;
    size_t next  = hashmap_next(idx, map->capacity);
    while (map->entries[next].key != NULL && hashmap_distance(map->entries, next, map->capacity) > 0) {
        map->entries[empty] = map->entries[next];
        empty = next;
        next = hashmap_next(next, map->capacity);
    }
    map->entries[empty].key    = NULL;
    map->entries[empty].value  = NULL;
    map->entries[empty].hash   = 0;
    map->entries[empty].length = 0;

    map->count--;
    return removed_value;
}

bool ld_hashmap_remove(ld_hashmap *map, const char *key, void **value) {
    size_t idx = hashmap_slot_of(map, key);
    if (idx == SIZE_MAX) {
        if (value != NULL) *value = NULL;
        return false;
    }

    if (map->passes == 0) {
        map->generation++;
    } else {
        /* The one removal a pass allows: the function of the one pass of
         * ld_hashmap_iterate removes the key it was given. The removal
         * does not move the generation, and tells the pass it was made. */
        if (map->passes != 1 || idx != map->pass_slot)
            ld_trap("ld_hashmap_remove", HASHMAP_IN_A_PASS);
        map->pass_slot = SIZE_MAX;
    }
    void *removed = hashmap_remove_slot(map, idx);
    if (value != NULL) *value = removed;
    return true;
}

bool ld_hashmap_contains(const ld_hashmap *map, const char *key) {
    return hashmap_slot_of(map, key) != SIZE_MAX;
}

size_t ld_hashmap_count(const ld_hashmap *map) {
    return map->count;
}

/* The first empty slot of a table that holds an entry. There is one, as
 * count stays below capacity. */
static size_t hashmap_first_empty(const ld_hashmap *map) {
    size_t slot = 0;
    while (map->entries[slot].key != NULL) slot++;
    return slot;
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
 * leaves pass_slot to the outer one, and ld_hashmap_remove refuses every
 * removal while two are going on.
 */
void ld_hashmap_iterate(ld_hashmap *map,
                        bool (*func)(const char *key, void *value, void *user_data),
                        void *user_data) {
    if (map->count == 0) return;
    size_t start = hashmap_first_empty(map);
    bool inner = map->passes != 0;
    uint64_t generation = map->generation;
    map->passes++;

    size_t i = hashmap_next(start, map->capacity);
    while (i != start) {
        const ld_hashmap_entry *entry = &map->entries[i];
        if (entry->key == NULL) {
            i = hashmap_next(i, map->capacity);
            continue;
        }
        if (!inner) map->pass_slot = i;
        bool go_on = func(entry->key, entry->value, user_data);
        if (map->generation != generation)
            ld_trap("ld_hashmap_iterate", "the map changed inside the pass, other than by a new "
                                          "value for a key it holds or the removal of the key "
                                          "it gave its function");
        bool removed = !inner && map->pass_slot == SIZE_MAX;
        if (!go_on) break;
        if (!removed) i = hashmap_next(i, map->capacity);
    }

    map->passes--;
    if (!inner) map->pass_slot = SIZE_MAX;
}

/* Like ld_hashmap_iterate's pass, from an empty slot, but the removals are
 * its own, and none of predicate's. A new value that predicate gives the
 * key of slot i stays in slot i, so the removal of slot i takes it. */
size_t ld_hashmap_remove_if(ld_hashmap *map,
                            bool (*predicate)(const char *key, void *value, void *context),
                            void *context) {
    if (map->passes != 0) ld_trap("ld_hashmap_remove_if", HASHMAP_IN_A_PASS);
    if (map->count == 0) return 0;
    size_t start = hashmap_first_empty(map), removed = 0;
    uint64_t generation = map->generation;
    map->passes = 1;
    map->pass_slot = SIZE_MAX;     /* so ld_hashmap_remove refuses every key */

    size_t i = hashmap_next(start, map->capacity);
    while (i != start) {
        const ld_hashmap_entry *entry = &map->entries[i];
        if (entry->key == NULL) {
            i = hashmap_next(i, map->capacity);
            continue;
        }
        bool goes = predicate(entry->key, entry->value, context);
        if (map->generation != generation)
            ld_trap("ld_hashmap_remove_if", "the map changed inside the pass");
        if (goes) {
            (void)hashmap_remove_slot(map, i);
            removed++;              /* and look at slot i again */
        } else {
            i = hashmap_next(i, map->capacity);
        }
    }

    map->passes = 0;
    if (removed != 0) map->generation++;
    return removed;
}

/* value_free sees every entry before any is removed; then every slot is
 * emptied, with no entry to move. While it runs, clearing makes
 * ld_hashmap_set refuse even a new value, so each value value_free is
 * given is one the map held when the call began, and each of those is
 * given. */
void ld_hashmap_clear(ld_hashmap *map, void (*value_free)(void *value)) {
    if (map->passes != 0) ld_trap("ld_hashmap_clear", HASHMAP_IN_A_PASS);
    if (map->count == 0) return;

    if (value_free != NULL) {
        uint64_t generation = map->generation;
        map->passes = 1;
        map->pass_slot = SIZE_MAX;
        map->clearing = true;
        for (size_t i = 0; i < map->capacity; i++) {
            if (map->entries[i].key == NULL) continue;
            value_free(map->entries[i].value);
            if (map->generation != generation)
                ld_trap("ld_hashmap_clear", "the map changed inside the pass");
        }
        map->clearing = false;
        map->passes = 0;
    }

    for (size_t i = 0; i < map->capacity; i++) {
        lc_heap_free(map->entries[i].key);
        map->entries[i].key    = NULL;
        map->entries[i].value  = NULL;
        map->entries[i].hash   = 0;
        map->entries[i].length = 0;
    }
    map->count = 0;
    map->generation++;
}

/* ========================================================================
 * ld_ringbuf — Fixed-size ring buffer
 *
 * A ring has a buffer, or none. With one, made by an init that succeeded,
 * it holds capacity slots of element_size bytes, capacity * element_size
 * bytes in all: capacity is a power of 2, mask is capacity - 1, and init
 * checked, before it allocated them, that the product fits in a size_t.
 * So each offset below, (index & mask) * element_size, at most
 * (capacity - 1) * element_size, fits as well, and lies in the buffer.
 *
 * With none, as destroy and an init that fails leave a ring, and as a
 * zeroed one is, every field is 0. head and tail are equal, so pop and
 * peek find the ring empty and never reach data, and the observers count
 * 0. Push, which would write through data, stops the program.
 * ======================================================================== */

/* Leave the ring with no buffer: every field 0, as a zeroed ring has
 * them. Relaxed, as destroy and init need every other thread out of the
 * ring, and whatever lets one in later orders these stores before it. */
static void ringbuf_set_none(ld_ringbuf *ring) {
    ring->data         = NULL;
    ring->element_size = 0;
    ring->capacity     = 0;
    ring->mask         = 0;
    atomic_store_explicit(&ring->head, 0, memory_order_relaxed);
    atomic_store_explicit(&ring->tail, 0, memory_order_relaxed);
}

lc_result ld_ringbuf_init(ld_ringbuf *ring, size_t element_size, size_t min_capacity) {
    /* First, so that each failure below leaves a ring that destroy
     * accepts. init reads nothing of what the ring held. */
    ringbuf_set_none(ring);

    /* Elements of 0 bytes would need a buffer of 0 bytes, which no
     * element is in, and peek would point at no element. */
    if (element_size == 0) return lc_err(LC_ERR_INVAL);

    /* next_power_of_2 wraps to 0 above SIZE_MAX / 2 + 1, and capacity *
     * element_size can wrap, which would put a small buffer behind a ring
     * that claims a large capacity: no buffer has either size. */
    if (min_capacity > SIZE_MAX / 2 + 1) return lc_err(LC_ERR_INVAL);
    size_t capacity = next_power_of_2(min_capacity);
    size_t bytes;
    if (__builtin_mul_overflow(capacity, element_size, &bytes)) return lc_err(LC_ERR_INVAL);

    lc_result_ptr alloc = lc_heap_allocate(bytes);
    if (lc_ptr_is_err(alloc)) return lc_err(LC_ERR_NOMEM);

    ring->data         = alloc.value;
    ring->element_size = element_size;
    ring->capacity     = capacity;
    ring->mask         = capacity - 1;
    return lc_ok(0);
}

void ld_ringbuf_destroy(ld_ringbuf *ring) {
    lc_heap_free(ring->data);
    ringbuf_set_none(ring);
}

lc_result ld_ringbuf_push(ld_ringbuf *ring, const void *element) {
    /* A ring with no buffer was destroyed, or never made: only a mistake
     * of the program pushes onto one. LC_ERR_FULL, the answer of a ring of
     * capacity 0, would have its producer wait for room that never comes.
     * push promises to make no system call, so the trap is
     * __builtin_trap(). */
    if (ring->data == NULL)
        ld_trap_no_syscall("ld_ringbuf_push", "the ring has no buffer: destroyed, or not made by an init that succeeded");

    /* Producer owns `tail` (relaxed); it needs an acquire view of the
     * consumer's `head` to know whether a slot is free. */
    size_t tail = atomic_load_explicit(&ring->tail, memory_order_relaxed);
    size_t head = atomic_load_explicit(&ring->head, memory_order_acquire);
    if (tail - head == ring->capacity) return lc_err(LC_ERR_FULL);

    size_t offset = (tail & ring->mask) * ring->element_size;
    lc_bytes_copy(ring->data + offset, element, ring->element_size);
    /* Release: the slot write above must be visible before the consumer sees
     * the bumped tail. */
    atomic_store_explicit(&ring->tail, tail + 1, memory_order_release);
    return lc_ok(0);
}

bool ld_ringbuf_pop(ld_ringbuf *ring, void *out) {
    /* Consumer owns `head` (relaxed); acquire on `tail` pairs with the
     * producer's release so both the count and the slot data are visible. */
    size_t head = atomic_load_explicit(&ring->head, memory_order_relaxed);
    size_t tail = atomic_load_explicit(&ring->tail, memory_order_acquire);
    if (head == tail) return false;

    size_t offset = (head & ring->mask) * ring->element_size;
    lc_bytes_copy(out, ring->data + offset, ring->element_size);
    /* Release: signal the slot is free only after the read completes, so the
     * producer does not overwrite it early. */
    atomic_store_explicit(&ring->head, head + 1, memory_order_release);
    return true;
}

void *ld_ringbuf_peek(const ld_ringbuf *ring) {
    /* The consumer's own call, as pop's: head is its own, so relaxed. */
    size_t head = atomic_load_explicit(&ring->head, memory_order_relaxed);
    size_t tail = atomic_load_explicit(&ring->tail, memory_order_acquire);
    if (head == tail) return NULL;

    size_t offset = (head & ring->mask) * ring->element_size;
    return ring->data + offset;
}

/*
 * The observers, count, is_empty and is_full, read head, then tail, each
 * with acquire, in two statements, so that neither the compiler nor the
 * machine reads tail first. What that order gives a third thread:
 *
 * - The difference never wraps. The consumer stores head = h only after
 *   its acquire load of tail, in pop, read at least h. An observer's
 *   acquire load of head that reads h synchronizes with that release
 *   store, so its later load of tail reads at least as much, by the
 *   coherence of tail, which only grows between clears: tail - head >= 0.
 *   This needs the acquire on head: on aarch64 it is an LDAR, which keeps
 *   the later load after it; on x86_64 no load passes an earlier one.
 * - The difference is never less than what the buffer held at any moment
 *   between the two loads, since head, read first, can only have grown by
 *   then, and tail, read second, can only have been smaller: a floor that
 *   the producer and the consumer keep is a floor for every observer.
 *   Both arches make a store visible to every other thread at once, so
 *   such a moment is well defined; the floor alone follows from C11's
 *   orders, as the first point does.
 * - It can be more than the buffer ever held at once: pushes made between
 *   the loads count, and pops made between them do not. A head read long
 *   before tail can put the difference far above the capacity, so count
 *   clamps it there.
 *
 * To the producer and the consumer one of the two indices is their own,
 * which no other thread moves, so for them the order changes nothing.
 * is_empty once compared the two loads in one ==, which leaves their order
 * to the compiler; read tail first, it told a third thread that a buffer
 * was empty when it never was.
 */
size_t ld_ringbuf_count(const ld_ringbuf *ring) {
    size_t head = atomic_load_explicit(&ring->head, memory_order_acquire);
    size_t tail = atomic_load_explicit(&ring->tail, memory_order_acquire);
    size_t n = tail - head;
    return n > ring->capacity ? ring->capacity : n;
}

bool ld_ringbuf_is_empty(const ld_ringbuf *ring) {
    size_t head = atomic_load_explicit(&ring->head, memory_order_acquire);
    size_t tail = atomic_load_explicit(&ring->tail, memory_order_acquire);
    return tail == head;
}

bool ld_ringbuf_is_full(const ld_ringbuf *ring) {
    return ld_ringbuf_count(ring) == ring->capacity;
}

/* Both sides are quiet, as ringbuf.h requires, and whatever orders them
 * after this call orders these stores too, so relaxed is enough. */
void ld_ringbuf_clear(ld_ringbuf *ring) {
    atomic_store_explicit(&ring->head, 0, memory_order_relaxed);
    atomic_store_explicit(&ring->tail, 0, memory_order_relaxed);
}

/* ========================================================================
 * ld_list — Intrusive doubly-linked list
 * ======================================================================== */

/*
 * The list's links live in the caller's memory, where a stray write can
 * reach them, so each call that writes through a link checks it first, as
 * glibc's "corrupted double-linked list" check does: a linked node's
 * previous node links forward to it and its next node back to it, and the
 * head is linked as a node is, in the same cycle. A push checks the link
 * of the neighbour it writes through, a remove and a pop the links of
 * both of the node's neighbours, and each traps before it writes anything
 * when one does not point back. The traps are in the public functions,
 * not in a helper, so that each names the call the program made.
 *
 * A node is not linked when both its links are NULL: ld_list_node_init
 * and zeroing set them so, and an unlink leaves them so. A push takes only
 * such a node. The count cannot overflow: each node it counts is a
 * distinct ld_list_node in memory, as a push of a linked one traps, so
 * there are fewer than SIZE_MAX / sizeof(ld_list_node).
 */

void ld_list_init(ld_list *list) {
    list->head.prev = &list->head;
    list->head.next = &list->head;
    list->count     = 0;
}

void ld_list_node_init(ld_list_node *node) {
    node->prev = NULL;
    node->next = NULL;
}

/* Link node, which is not linked, between prev and next, which the caller
 * has checked link to each other. */
static void list_link(ld_list *list, ld_list_node *node,
                      ld_list_node *prev, ld_list_node *next) {
    node->prev = prev;
    node->next = next;
    prev->next = node;
    next->prev = node;
    list->count++;
}

/* Unlink node from between prev and next, its neighbours, which the
 * caller has checked link back to it, and leave it not linked. */
static void list_unlink(ld_list *list, ld_list_node *node,
                        ld_list_node *prev, ld_list_node *next) {
    prev->next = next;
    next->prev = prev;
    node->prev = NULL;
    node->next = NULL;
    list->count--;
}

#define LIST_NODE_LINKED "the node is linked, or was never initialized: its links are not both NULL"
#define LIST_COPIED      "the list was copied or moved, or a link overwritten"

void ld_list_push_front(ld_list *list, ld_list_node *node) {
    if (node->prev != NULL || node->next != NULL) ld_trap("ld_list_push_front", LIST_NODE_LINKED);
    ld_list_node *next = list->head.next;
    if (next->prev != &list->head)
        ld_trap("ld_list_push_front", "the list's first node does not link back to its head: " LIST_COPIED);
    list_link(list, node, &list->head, next);
}

void ld_list_push_back(ld_list *list, ld_list_node *node) {
    if (node->prev != NULL || node->next != NULL) ld_trap("ld_list_push_back", LIST_NODE_LINKED);
    ld_list_node *prev = list->head.prev;
    if (prev->next != &list->head)
        ld_trap("ld_list_push_back", "the list's last node does not link back to its head: " LIST_COPIED);
    list_link(list, node, prev, &list->head);
}

/*
 * Whether list may hold a node whose neighbours, prev and next, link back
 * to it, when neither of them is list's head: whether the node may be in
 * the middle of list, which only a walk could tell. In a list of fewer
 * than 3 nodes, each node is the first or the last, next to that list's
 * head. So the node is not in list when list has fewer than 3 nodes; nor
 * when its own list has fewer than 3, as one of its neighbours is then its
 * own list's head, which is not list's. Its own list has 1 node when its
 * two neighbours are one, that list's head, and 2 when they link to each
 * other, next->next == prev: prev, the node and next are then the whole
 * cycle of that list, its head and its 2 nodes.
 */
static bool list_may_hold(const ld_list *list, const ld_list_node *prev, const ld_list_node *next) {
    if (list->count < 3) return false;
    if (prev == next) return false;
    if (next->next == prev) return false;
    return true;
}

void ld_list_remove(ld_list *list, ld_list_node *node) {
    ld_list_node *prev = node->prev;
    ld_list_node *next = node->next;
    if (prev == NULL && next == NULL) return;       /* not linked: nothing to do */
    if (node == &list->head) ld_trap("ld_list_remove", "the node is the list's own head");
    if (prev == NULL || prev->next != node)
        ld_trap("ld_list_remove", "the node's previous node does not link back to it, or is NULL");
    if (next == NULL || next->prev != node)
        ld_trap("ld_list_remove", "the node's next node does not link back to it, or is NULL");
    if (prev != &list->head && next != &list->head && !list_may_hold(list, prev, next))
        ld_trap("ld_list_remove", "the node is not in this list");
    list_unlink(list, node, prev, next);
}

ld_list_node *ld_list_pop_front(ld_list *list) {
    if (list->count == 0) return NULL;
    ld_list_node *node = list->head.next;
    if (node == &list->head)
        ld_trap("ld_list_pop_front", "the count says the list has nodes, but its head links to itself");
    if (node->prev != &list->head)
        ld_trap("ld_list_pop_front", "the list's first node does not link back to its head: " LIST_COPIED);
    ld_list_node *next = node->next;
    if (next == NULL || next->prev != node)
        ld_trap("ld_list_pop_front", "the first node's next node does not link back to it, or is NULL");
    list_unlink(list, node, &list->head, next);
    return node;
}

ld_list_node *ld_list_pop_back(ld_list *list) {
    if (list->count == 0) return NULL;
    ld_list_node *node = list->head.prev;
    if (node == &list->head)
        ld_trap("ld_list_pop_back", "the count says the list has nodes, but its head links to itself");
    if (node->next != &list->head)
        ld_trap("ld_list_pop_back", "the list's last node does not link back to its head: " LIST_COPIED);
    ld_list_node *prev = node->prev;
    if (prev == NULL || prev->next != node)
        ld_trap("ld_list_pop_back", "the last node's previous node does not link back to it, or is NULL");
    list_unlink(list, node, prev, &list->head);
    return node;
}

ld_list_node *ld_list_front(const ld_list *list) {
    if (ld_list_is_empty(list)) return NULL;
    return list->head.next;
}

ld_list_node *ld_list_back(const ld_list *list) {
    if (ld_list_is_empty(list)) return NULL;
    return list->head.prev;
}

bool ld_list_is_empty(const ld_list *list) {
    return list->count == 0;
}

size_t ld_list_count(const ld_list *list) {
    return list->count;
}
