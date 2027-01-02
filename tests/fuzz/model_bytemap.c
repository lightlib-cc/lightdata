/*
 * model_bytemap — ld_bytemap, the byte-keyed map, against a plain model.
 *
 * The model is a list of the keys and values the map should hold, keys of
 * bytes with their lengths, found by a hash of its own (djb2 over the
 * bytes and the length) through chains, so it shares nothing with the
 * map's Robin Hood table but the keys. It is model_hashmap's, for keys of
 * any bytes, with the calls ld_hashmap lacks: insert, reserve and keys
 * borrowed. The input is a list of operations, each run on both:
 *
 *   SET             ld_bytemap_set of a key and a value, which may be
 *                   NULL; a key already there takes the new value, which
 *                   must succeed, allocate nothing, free nothing, and
 *                   leave the table, the count and the generation as they
 *                   were (overwrite), and in a map of borrowed keys must
 *                   hold the new pointer. When the input says so, the heap
 *                   refuses the set's first allocation or its second
 *                   (put_refused): a set of a new key then fails with
 *                   LC_ERR_NOMEM, with the map as it was and every block
 *                   it allocated freed, but where the refusal fell on a
 *                   rekey's table, which the map skips, and succeeds then
 *   INSERT          ld_bytemap_insert of a key: for a key the model holds,
 *                   not added, the place of its value, which holds it, no
 *                   heap call and no change, and in a map of borrowed keys
 *                   the pointer it held; for one it lacks, added, a place
 *                   that holds NULL, as a set of a new key otherwise, the
 *                   heap's refusals and the limits among them. Through the
 *                   place it then writes a new value, which find must give
 *   FIND, CONTAINS  ld_bytemap_find and ld_bytemap_contains, of the key at
 *                   an address of its own: for a key the model holds, find
 *                   true and the model's value, NULL or not, and contains
 *                   true; for a key it lacks, find false and NULL, and
 *                   contains false
 *   TEXT            ld_hashmap_find and ld_hashmap_contains of a key with
 *                   no NUL, as a C string, on the same map: what the byte
 *                   map gives for its bytes without the NUL
 *   REMOVE          ld_bytemap_remove: true and the value removed, or
 *                   false and NULL; for a key of odd length, with no
 *                   pointer for the value
 *   ITERATE         ld_bytemap_iterate, whose function stops it after as
 *                   many entries as the input says, or none: each key it
 *                   is given is in the model with its length and value,
 *                   at the pointer the map holds, and is given once, and a
 *                   whole pass gives every key
 *   ITERATE_REMOVE  ld_bytemap_iterate whose function removes the key it
 *                   is given when the input says so, then again, which
 *                   must give false; and otherwise gives a new value to the
 *                   key it is given and to another key the model holds, by
 *                   a set or by an insert that finds it, as an overwrite
 *                   above: the pass must still give every key it started
 *                   with once, with the value it holds when it is reached
 *   FILL            up to 255 keys set in a row, so the table grows
 *   DESTROY         ld_bytemap_destroy, which keeps the limits and the
 *                   kind of keys, then a new map of the kind the input
 *                   says, copied or borrowed, keyed or not, with none
 *   REMOVE_IF       ld_bytemap_remove_if, whose predicate says to remove
 *                   the keys the input says, and gives each other key it
 *                   is given, and another, a new value, as ITERATE_REMOVE
 *   CLEAR           ld_bytemap_clear, with a value_free or none: value_free
 *                   is given each value once, while the map holds every
 *                   entry still, and the map keeps its table and its key
 *   NEXT            a cursor's pass: ld_bytemap_next until it gives false,
 *                   or ld_bytemap_stop after as many keys as the input
 *                   says, or as it can still pay for (model_hashmap's
 *                   "The cursors' work"); for each key, as the input says,
 *                   its removal, a whole cursor's pass inside this one, or
 *                   new values, as model_hashmap's NEXT
 *   SHRINK          ld_bytemap_shrink, the heap refusing its first or its
 *                   second allocation when the input says, as
 *                   model_hashmap's SHRINK
 *   LIMITS          ld_bytemap_set_limits, as model_hashmap's LIMITS
 *   CREATE_WITH     DESTROY, of the _with make functions, with limits
 *   RESERVE         ld_bytemap_reserve of up to 4,095 more keys, which may
 *                   refuse it as <lightdata/bytemap.h> says: nothing for 0
 *                   or a table that holds them already; LC_ERR_INVAL for a
 *                   limit of 0, LC_ERR_NOSPC past the limits, with no heap
 *                   call; LC_ERR_NOMEM when the heap refuses the table, the
 *                   first allocation, when the input says; and otherwise
 *                   the smallest table whose 3/4 holds count + n
 *
 * Reserve, and no rehash. After every set or insert of a new key that the
 * model says needs no growth, the map's table must be the one it had,
 * unless the map counted a rekey, made or skipped, in that call: so after
 * RESERVE, the keys it made room for are added with no rehash but a rekey
 * (<lightdata/bytemap.h>, "Reserve"), which weak_bytemap's hash brings on.
 * The capacity must be the model's after every operation.
 *
 * The limits are model_hashmap's, but that a map of borrowed keys counts
 * no bytes for them: its count of its keys' bytes must stay 0.
 *
 * Keys. A key is one of: up to 16 bytes of the input, NULs among them,
 * none among them too; "k" and a byte, which may be a NUL; up to 3 NUL
 * bytes; or a long key of 64 to 568 bytes, all 'L' but its last, a byte of
 * the input, so that long keys are equal up to their last byte. A lookup
 * passes its key from a block of malloc's that is freed after the call,
 * so ASan stops a map that keeps a lookup's pointer, or a copying map
 * that keeps the caller's pointer instead of its own copy. A map of
 * borrowed keys is given, by each set and insert, a block of its own for
 * the key, which the model keeps while the map holds that pointer, and
 * frees once it holds it no more: after a removal, a set that gave a new
 * pointer, a clear or a destroy, at the end of the operation. So ASan
 * stops a map that reads a borrowed key it no longer holds; and each block
 * is compared, as it is freed, with the bytes it was given, so a map that
 * wrote into a borrowed key is found. Each set of a key held, in a map of
 * borrowed keys, is of the same bytes at another address.
 *
 * After each operation the count, the limits, the bytes of the keys'
 * copies, the capacity and the passes must be the model's, and after each
 * that can change the table, ld_bytemap_check must return: the lane builds
 * the library with LD_PARANOID, so each call that may change the map also
 * checks it as it returns. And the map's key: the caller's, for a keyed
 * map; one no earlier map of ld_bytemap_create in the input took, for one
 * of those. At the end every key of the model must be found with its
 * value, and destroy must free every block, which LeakSanitizer checks.
 *
 * Known defects of lightdata it allows, by their ids: none.
 *
 * tests/fuzz/weak_bytemap.c is this target again, over the same corpus,
 * with a hash that piles keys up or lays them out along a run, so that its
 * maps pass the probe bound or the shift bound and rekey.
 *
 * Input, read with tests/fuzz/fuzz.h: operations until the input ends,
 * each a byte whose value modulo MAP_KINDS is its kind, then its
 * arguments, as the functions below read them. A key is a byte, whose
 * low 2 bits pick its form: 0 for (byte >> 2) % 17 bytes of the input, 1
 * for "k" and the next byte, 2 for a long key of 64 + 8 * (byte >> 2)
 * bytes, its last the next byte, 3 for (byte >> 2) % 4 NULs, which, when
 * there are none and bit 4 is set, it gives at a NULL pointer, which is
 * the empty key as any pointer of length 0 is. A value byte
 * is 0 modulo 8 for a NULL value, and from 0xF8 up has the heap refuse the
 * set's first allocation, when its bit 1 is clear, or its second.
 * DESTROY's a byte: bit 0 for a map of the caller's key, then the 16 bytes
 * of its key, bit 1 for borrowed keys. RESERVE's a u16, whose low 12 bits
 * are n, and a byte, from 0xC0 up for the heap refusing the reserve's
 * first allocation. The others' are model_hashmap's. tests/fuzz/seeds.sh
 * writes inputs of this form.
 *
 * lightc's heap is wrapped by tests/fuzz/heap.h, through -Wl,--wrap on
 * the target's hosted_target line, for those refusals and to count each
 * call's allocations and frees; its budget is lifted.
 */
#define _GNU_SOURCE
#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <lightc/assert.h>
#include <lightdata/bytemap.h>
#include <lightdata/hashmap.h>

#include "fuzz.h"

#define HEAP_BUDGET SIZE_MAX
#include "heap.h"

/* The name failures give: tests/fuzz/weak_bytemap.c gives its own. */
#ifndef TARGET
#define TARGET "model_bytemap"
#endif

/* The operation going on, or the last one, for lc_panic_at. */
static const char *operation = "the start";

/* The map stops the program with lc_panic when ld_bytemap_check finds an
 * invariant broken, or a pass's function changes the map as the pass
 * forbids, which this target never does: a failure here. */
void lc_panic_at(const char *file, int line, const char *message) {
    fuzz_fail(TARGET, "lc_panic at %s:%d, in or after %s: %s", file ? file : "?", line, operation,
              message ? message : "panic");
}

#define MAX_OPS 2000
#define MAX_SHORT 16
#define MAX_LONG (64 + 8 * 63)
#define MAX_FILLS 8
#define MAX_PASS_SETS 4096
#define MAX_CURSOR_WORK ((size_t)1 << 22)
#define MODEL_MAX 4096
#define MODEL_BUCKETS 1024
#define VALUE_MAX (2 * MAX_OPS + MAX_FILLS * 255 + MAX_PASS_SETS + 2)

enum kind {
    MAP_SET, MAP_INSERT, MAP_FIND, MAP_CONTAINS, MAP_TEXT, MAP_REMOVE, MAP_ITERATE,
    MAP_ITERATE_REMOVE, MAP_FILL, MAP_DESTROY, MAP_REMOVE_IF, MAP_CLEAR,
    MAP_NEXT, MAP_SHRINK, MAP_LIMITS, MAP_CREATE_WITH, MAP_RESERVE,
    MAP_KINDS
};

/* --- A key: its bytes and length --- */

typedef struct {
    uint8_t bytes[MAX_LONG];
    size_t length;
    bool at_null;   /* of length 0, and given to the map as NULL */
} key_text;

/* The pointer the model gives the map for k, whose bytes block holds:
 * block, or NULL for a key of length 0 taken so; at_null is kept by a
 * key_text the model reuses, so the length is looked at too. */
static const void *given_at(const key_text *k, const uint8_t *block) {
    return k->at_null && k->length == 0 ? NULL : block;
}

/* --- Borrowed blocks --- */

/* A block given a map of borrowed keys as a key: freed at the end of the
 * operation in which the map stopped holding it, after a check that its
 * bytes are those it was given. */
typedef struct {
    uint8_t *block;
    size_t length;
} borrowed_block;

#define MAX_LETGO (MODEL_MAX + MAX_PASS_SETS + 512)
static borrowed_block let_go[MAX_LETGO];
static size_t let_go_count;

static uint8_t *block_of(const key_text *k) {
    uint8_t *block = malloc(k->length == 0 ? 1 : k->length);
    if (block == NULL) abort();
    memcpy(block, k->bytes, k->length);
    return block;
}

/* The map holds block no more: free it once the operation is over. */
static void let_go_of(uint8_t *block, size_t length) {
    if (block == NULL) return;
    if (let_go_count == MAX_LETGO) abort();
    let_go[let_go_count++] = (borrowed_block){ block, length };
}

/* --- The model: entries in chains of a djb2 hash --- */

typedef struct {
    key_text key;
    void *value;
    uint8_t *held;     /* a map of borrowed keys: the pointer it holds */
    int next;
    bool live;
    uint32_t visits;
} model_entry;

static model_entry model[MODEL_MAX];
static int buckets[MODEL_BUCKETS];
static int free_list;
static size_t model_count;
static int model_top;
static size_t model_max_count, model_max_bytes, model_key_bytes, model_capacity;
static bool model_borrowed;

/* Each block the model frees is checked against its entry's bytes. */
static void free_checked(uint8_t *block, const uint8_t *bytes, size_t length) {
    if (memcmp(block, bytes, length) != 0)
        fuzz_fail(TARGET, "in or after %s: a borrowed key of %zu bytes was written", operation, length);
    free(block);
}

static void release_let_go(void) {
    for (size_t i = 0; i < let_go_count; i++) {
        /* Its bytes were a copy of its key's, which the entry may no longer
         * have: the block keeps them, as only the map could change it. A
         * block is compared with itself copied when let go. */
        free(let_go[i].block);
    }
    let_go_count = 0;
}

static uint32_t model_hash(const key_text *k) {
    uint32_t h = 5381;
    for (size_t i = 0; i < k->length; i++) h = h * 33 + k->bytes[i];
    return (h ^ (uint32_t)k->length * 2654435761u) % MODEL_BUCKETS;
}

static bool same_key(const key_text *a, const uint8_t *bytes, size_t length) {
    return a->length == length && memcmp(a->bytes, bytes, length) == 0;
}

static void model_clear(void) {
    for (int i = 0; i < MODEL_BUCKETS; i++) buckets[i] = -1;
    for (int i = 0; i < model_top; i++) {
        if (model[i].live && model[i].held != NULL) {
            free_checked(model[i].held, model[i].key.bytes, model[i].key.length);
        }
        model[i].held = NULL;
        model[i].live = false;
    }
    free_list = -1;
    model_count = 0;
    model_top = 0;
    model_key_bytes = 0;
}

static model_entry *model_find(const key_text *k) {
    for (int i = buckets[model_hash(k)]; i >= 0; i = model[i].next)
        if (same_key(&model[i].key, k->bytes, k->length)) return &model[i];
    return NULL;
}

/* Add k with value, held at block in a map of borrowed keys; false when
 * the model is full. k is not in the model. */
static bool model_add_entry(const key_text *k, void *value, uint8_t *block) {
    int i;
    if (free_list >= 0) {
        i = free_list;
        free_list = model[i].next;
    } else if (model_top < MODEL_MAX) {
        i = model_top++;
    } else {
        return false;
    }
    uint32_t h = model_hash(k);
    model[i].key = *k;
    model[i].value = value;
    model[i].held = block;
    model[i].live = true;
    model[i].visits = 0;
    model[i].next = buckets[h];
    buckets[h] = i;
    model_count++;
    if (!model_borrowed) model_key_bytes += k->length + 1;
    return true;
}

static void model_remove(const key_text *k) {
    int *link = &buckets[model_hash(k)];
    for (int i = *link; i >= 0; link = &model[i].next, i = *link) {
        if (!same_key(&model[i].key, k->bytes, k->length)) continue;
        *link = model[i].next;
        model[i].live = false;
        if (model[i].held != NULL) {
            uint8_t *copy = block_of(&model[i].key);   /* its bytes, to compare */
            if (memcmp(copy, model[i].held, model[i].key.length) != 0)
                fuzz_fail(TARGET, "in or after %s: a borrowed key of %zu bytes was written", operation,
                          model[i].key.length);
            free(copy);
            let_go_of(model[i].held, model[i].key.length);
            model[i].held = NULL;
        }
        model[i].next = free_list;
        free_list = i;
        model_count--;
        if (!model_borrowed) model_key_bytes -= k->length + 1;
        return;
    }
}

/* --- The map's key --- */

static const uint8_t first_key[16] = { 0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15 };
static bool keyed_by_caller;
static uint8_t caller_key[16];

#define MAX_RANDOM_KEYS (MAX_OPS + 1)
static uint8_t random_keys[MAX_RANDOM_KEYS][16];
static size_t random_key_count;
static bool random_key_seen;

static void check_key(const ld_bytemap *map, const char *after) {
    if (keyed_by_caller) {
        if (!map->keyed || memcmp(map->hash_key, caller_key, 16) != 0)
            fuzz_fail(TARGET, "after %s: a map of ld_bytemap_create_keyed does not hold the caller's key", after);
        return;
    }
    if (!map->keyed || random_key_seen) return;
    for (size_t i = 0; i < random_key_count; i++)
        if (memcmp(random_keys[i], map->hash_key, 16) == 0)
            fuzz_fail(TARGET, "after %s: a map of ld_bytemap_create took the key of map %zu of its kind before it", after, i);
    if (random_key_count < MAX_RANDOM_KEYS) memcpy(random_keys[random_key_count++], map->hash_key, 16);
    random_key_seen = true;
}

static ld_limits take_limits(fuzz_input *in);

static ld_bytemap new_map(fuzz_input *in, bool with_limits) {
    uint8_t kind = fuzz_take_u8(in);
    keyed_by_caller = kind & 1;
    random_key_seen = false;
    if (keyed_by_caller) {
        size_t got;
        const uint8_t *bytes = fuzz_take_bytes(in, 16, &got);
        memset(caller_key, 0, sizeof caller_key);
        memcpy(caller_key, bytes, got);
    }
    model_borrowed = (kind & 2) != 0;
    unsigned flags = model_borrowed ? LD_KEYS_BORROWED : LD_KEYS_COPIED;
    if (!with_limits) {
        model_max_count = model_max_bytes = LD_NO_LIMIT;
        return keyed_by_caller ? ld_bytemap_create_keyed(caller_key, flags) : ld_bytemap_create(flags);
    }
    ld_limits limits = take_limits(in);
    model_max_count = limits.max_count;
    model_max_bytes = limits.max_bytes;
    return keyed_by_caller ? ld_bytemap_create_keyed_with(caller_key, lc_allocator_heap(), limits, flags)
                           : ld_bytemap_create_with(lc_allocator_heap(), limits, flags);
}

/* --- Checks --- */

static void check_table(const ld_bytemap *map, const char *after) {
    ld_bytemap_check(map);
    check_key(map, after);
}

static void check_count(const ld_bytemap *map, const char *after) {
    if (ld_bytemap_count(map) != model_count)
        fuzz_fail(TARGET, "after %s: ld_bytemap_count is %zu, the model holds %zu", after, ld_bytemap_count(map), model_count);
    if (map->max_count != model_max_count || map->max_bytes != model_max_bytes)
        fuzz_fail(TARGET, "after %s: the limits are %zu entries and %zu bytes, not %zu and %zu", after, map->max_count,
                  map->max_bytes, model_max_count, model_max_bytes);
    if (map->key_bytes != model_key_bytes)
        fuzz_fail(TARGET, "after %s: the map counts %zu bytes of keys' copies, not %zu", after, map->key_bytes,
                  model_key_bytes);
    if (map->capacity != model_capacity)
        fuzz_fail(TARGET, "after %s: the table has %zu slots, not %zu", after, map->capacity, model_capacity);
    if (map->borrowed != model_borrowed)
        fuzz_fail(TARGET, "after %s: the map %s its keys", after, map->borrowed ? "borrows" : "copies");
    if (map->passes != 0 || map->pass_slot != SIZE_MAX)
        fuzz_fail(TARGET, "after %s: %zu passes left going on, at slot %zu", after, map->passes, map->pass_slot);
}

/* The key of length bytes at key, as the map gives it: the bytes of e, at
 * the pointer it holds in a map of borrowed keys, or a copy with a NUL
 * after it in a map of copied keys. */
static void check_pointer(const model_entry *e, const void *key, size_t length, const char *what) {
    if (model_borrowed && length == 0) {
        /* The empty key: the library's pointer, never NULL nor the caller's. */
        if (key == NULL || key == e->held)
            fuzz_fail(TARGET, "%s gave the empty key of a map of borrowed keys at %p, the caller's or NULL", what, key);
    } else if (model_borrowed) {
        if (key != e->held)
            fuzz_fail(TARGET, "%s gave a borrowed key of %zu bytes at %p, the map was last given %p", what, length,
                      key, (const void *)e->held);
    } else if (((const uint8_t *)key)[length] != 0) {
        fuzz_fail(TARGET, "%s gave a copied key of %zu bytes with no NUL after it", what, length);
    }
}

static void check_contents(const ld_bytemap *map, const char *after) {
    for (int i = 0; i < model_top; i++) {
        if (!model[i].live) continue;
        uint8_t *block = block_of(&model[i].key);
        void *value = (void *)1;
        bool ok = ld_bytemap_contains(map, block, model[i].key.length) &&
                  ld_bytemap_find(map, block, model[i].key.length, &value) && value == model[i].value;
        free(block);
        if (!ok) fuzz_fail(TARGET, "after %s: a key of %zu bytes is not found with its value", after, model[i].key.length);
    }
}

/* --- Set and insert --- */

static size_t rekeys_counted(const ld_bytemap *map) {
    return (size_t)map->rekeys + map->rekeys_skipped;
}

/* Set k, which the model holds as e, to value, or find it by insert: it
 * must succeed, call the heap not once, and leave the table, the count
 * and the generation as they were; a set in a map of borrowed keys holds
 * the new block, the same bytes at another address, and the model lets the
 * old one go; an insert keeps the one held, and gives the place of the
 * value, through which it writes value. */
static void overwrite(ld_bytemap *map, model_entry *e, void *value, bool by_insert, const char *where) {
    const ld_bytemap_entry *entries = map->entries;
    size_t capacity = map->capacity, count = map->count;
    uint64_t generation = map->generation;
    uint8_t *block = block_of(&e->key);
    heap_count_from();
    if (by_insert) {
        bool added = true;
        lc_result_ptr place = ld_bytemap_insert(map, given_at(&e->key, block), e->key.length, &added);
        if (lc_ptr_is_err(place) || added)
            fuzz_fail(TARGET, "%s: ld_bytemap_insert of a key the map holds gave %d, added %d", where, (int)place.error,
                      added);
        if (*(void **)place.value != e->value)
            fuzz_fail(TARGET, "%s: ld_bytemap_insert of a key the map holds gave a place that holds %p, not %p", where,
                      *(void **)place.value, e->value);
        *(void **)place.value = value;
        free(block);
    } else {
        lc_result r = ld_bytemap_set(map, given_at(&e->key, block), e->key.length, value);
        if (lc_is_err(r)) fuzz_fail(TARGET, "%s: ld_bytemap_set of a key the map holds failed with %d", where, (int)r.error);
        if (model_borrowed) {
            let_go_of(e->held, e->key.length);
            e->held = block;
        } else {
            free(block);
        }
    }
    if (heap_calls() != 0)
        fuzz_fail(TARGET, "%s: a %s of a key the map holds made %zu heap calls", where, by_insert ? "insert" : "set",
                  heap_calls());
    if (map->entries != entries || map->capacity != capacity || map->count != count || map->generation != generation)
        fuzz_fail(TARGET, "%s: a %s of a key the map holds moved the table, the count or the generation", where,
                  by_insert ? "insert" : "set");
    e->value = value;
}

static size_t capacity_after_a_new_key(void) {
    if (model_capacity == 0) return 16;
    return model_count + 1 > model_capacity / 4 * 3 ? model_capacity * 2 : model_capacity;
}

static int32_t limit_refusal(const key_text *k) {
    if (model_max_count == 0 || model_max_bytes == 0) return LC_ERR_INVAL;
    if (model_count >= model_max_count) return LC_ERR_NOSPC;
    size_t bytes;
    size_t copy = model_borrowed ? 0 : k->length + 1;
    if (__builtin_add_overflow(model_key_bytes, copy, &bytes) ||
        __builtin_add_overflow(bytes, capacity_after_a_new_key() * sizeof(ld_bytemap_entry), &bytes))
        bytes = SIZE_MAX;
    return bytes > model_max_bytes ? LC_ERR_NOSPC : 0;
}

/* A set or an insert of k, which the model lacks, of value: with the heap
 * refusing its allocation of number refuse, 1 or 2, or none for 0. It
 * must give the limits' refusal with no heap call and the map as it was;
 * else, refused one of the copy and the table, LC_ERR_NOMEM with the map
 * as it was and each block freed; refused a rekey's table, success with
 * the rekey skipped; and otherwise success. A success that grows no table
 * keeps the one the map had, unless it counted a rekey. */
static void put_new(ld_bytemap *map, const key_text *k, void *value, bool by_insert, unsigned refuse, const char *where) {
    if (model_count >= MODEL_MAX) return;
    const char *call = by_insert ? "ld_bytemap_insert" : "ld_bytemap_set";
    const ld_bytemap_entry *entries = map->entries;
    size_t capacity = map->capacity, count = map->count, key_bytes = map->key_bytes, skipped = map->rekeys_skipped;
    size_t rekeys = rekeys_counted(map);
    uint64_t generation = map->generation;
    bool keyed = map->keyed;
    uint8_t hash_key[16];
    memcpy(hash_key, map->hash_key, 16);
    int32_t refusal = limit_refusal(k);
    uint8_t *block = block_of(k);
    heap_count_from();
    if (refusal == 0 && refuse != 0) heap_fail_after(refuse - 1);
    lc_result r;
    lc_result_ptr place = { 0 };
    bool added = false;
    if (by_insert) {
        place = ld_bytemap_insert(map, given_at(k, block), k->length, &added);
        r = lc_ptr_is_err(place) ? lc_err(place.error) : lc_ok(0);
    } else {
        r = ld_bytemap_set(map, given_at(k, block), k->length, value);
    }
    bool met = heap.refused != 0;
    heap.fail_armed = false;
    bool as_was = map->entries == entries && map->capacity == capacity && map->count == count &&
                  map->key_bytes == key_bytes && map->generation == generation && map->keyed == keyed &&
                  memcmp(map->hash_key, hash_key, 16) == 0;
    if (refusal != 0) {
        if (r.error != refusal || heap_calls() != 0 || !as_was || added)
            fuzz_fail(TARGET, "%s: %s of a key of %zu bytes, past the limits of %zu entries and %zu bytes, with %zu "
                      "entries in %zu slots and %zu bytes of keys, gave %d with %zu heap calls, not %d with none, or "
                      "changed the map", where, call, k->length, model_max_count, model_max_bytes, model_count,
                      model_capacity, model_key_bytes, (int)r.error, heap_calls(), (int)refusal);
        free(block);
        return;
    }
    if (lc_is_err(r)) {
        if (r.error != LC_ERR_NOMEM || !met)
            fuzz_fail(TARGET, "%s: %s of a key of %zu bytes failed with %d, %s the heap's refusal of allocation %u", where,
                      call, k->length, (int)r.error, met ? "having met" : "without meeting", refuse);
        if (!as_was || added || ld_bytemap_contains(map, k->bytes, k->length))
            fuzz_fail(TARGET, "%s: %s failed, and did not leave the map as it was", where, call);
        if (heap.allocates - heap.refused != heap.frees)
            fuzz_fail(TARGET, "%s: %s failed, having allocated %zu blocks and freed %zu", where, call,
                      heap.allocates - heap.refused, heap.frees);
        free(block);
        return;
    }
    /* A success that met the refusal met it at a rekey's table, which a map
     * of copied keys asks for after the key's copy, never first. */
    if (met && refuse == 1 && !model_borrowed)
        fuzz_fail(TARGET, "%s: %s, whose first allocation the heap refused, succeeded with no copy of the key", where, call);
    if (met && map->rekeys_skipped != skipped + 1)
        fuzz_fail(TARGET, "%s: %s, whose allocation %u the heap refused, succeeded but for a rekey's table, and skipped "
                  "no rekey", where, call, refuse);
    size_t grown = capacity_after_a_new_key();
    if (grown == model_capacity && map->entries != entries && rekeys_counted(map) == rekeys)
        fuzz_fail(TARGET, "%s: %s of a new key, with room in the table, moved the table with no rekey: a rehash", where,
                  call);
    if (by_insert) {
        if (!added || *(void **)place.value != NULL)
            fuzz_fail(TARGET, "%s: ld_bytemap_insert of a new key gave added %d and a place that holds %p", where, added,
                      *(void **)place.value);
        *(void **)place.value = value;
    }
    if (!model_add_entry(k, value, model_borrowed ? block : NULL)) abort();   /* not full, checked above */
    if (!model_borrowed) free(block);
    model_capacity = grown;
}

/* A set or an insert of k to value, as the model holds it or not. */
static void put_key(ld_bytemap *map, const key_text *k, void *value, bool by_insert, unsigned refuse, const char *where) {
    model_entry *e = model_find(k);
    if (e != NULL) {
        if (refuse != 0) heap_fail_after(refuse - 1);
        overwrite(map, e, value, by_insert, where);
        if (refuse != 0) {
            if (!heap.fail_armed) fuzz_fail(TARGET, "%s: an overwrite met the heap's refusal", where);
            heap.fail_armed = false;
        }
        return;
    }
    put_new(map, k, value, by_insert, refuse, where);
}

/* --- Keys --- */

static void take_key(fuzz_input *in, key_text *k) {
    uint8_t spec = fuzz_take_u8(in);
    k->at_null = false;
    switch (spec & 3) {
    case 0: {
        size_t got;
        const uint8_t *bytes = fuzz_take_bytes(in, (spec >> 2) % (MAX_SHORT + 1), &got);
        memcpy(k->bytes, bytes, got);
        k->length = got;
        break;
    }
    case 1:
        k->bytes[0] = 'k';
        k->bytes[1] = fuzz_take_u8(in);
        k->length = 2;
        break;
    case 2:
        k->length = 64 + 8 * (size_t)(spec >> 2);
        memset(k->bytes, 'L', k->length - 1);
        k->bytes[k->length - 1] = fuzz_take_u8(in);
        break;
    default:
        k->length = (spec >> 2) % 4;
        memset(k->bytes, 0, k->length);
        k->at_null = k->length == 0 && (spec & 0x10) != 0;
        break;
    }
}

static uintptr_t next_value = 1;

static void *take_value(fuzz_input *in, unsigned *refuse) {
    uint8_t byte = fuzz_take_u8(in);
    *refuse = byte >= 0xF8 ? 1 + ((byte >> 1) & 1) : 0;
    if (byte % 8 == 0) return NULL;
    return (void *)(next_value++ * 16);
}

/* --- Passes --- */

typedef struct {
    ld_bytemap *map;
    size_t given;
    size_t stop_after;
    uint64_t remove_mask;
    bool removing;
    size_t chosen;
} pass;

static model_entry *given(pass *p, const char *what, const void *key, size_t length, void *value) {
    key_text k;
    if (length > MAX_LONG) fuzz_fail(TARGET, "%s gave a key of %zu bytes, longer than any set", what, length);
    memcpy(k.bytes, key, length);
    k.length = length;
    model_entry *e = model_find(&k);
    if (e == NULL) fuzz_fail(TARGET, "%s gave a key of %zu bytes that the map should not hold", what, length);
    if (e->value != value)
        fuzz_fail(TARGET, "%s gave a key of %zu bytes with value %p, not %p", what, length, value, e->value);
    check_pointer(e, key, length, what);
    void *found = (void *)1;
    if (!ld_bytemap_contains(p->map, key, length) || !ld_bytemap_find(p->map, key, length, &found) || found != value)
        fuzz_fail(TARGET, "inside %s, a key of %zu bytes is not found with its value", what, length);
    e->visits++;
    p->given++;
    return e;
}

static size_t pass_sets;

/* Inside a pass, a new value for e's key: by a set, every third by an
 * insert that finds it and writes through its place. */
static void set_inside(pass *p, model_entry *e, const char *what) {
    if (pass_sets >= MAX_PASS_SETS) return;
    pass_sets++;
    void *value = pass_sets % 8 == 0 ? NULL : (void *)(next_value++ * 16);
    overwrite(p->map, e, value, pass_sets % 3 == 0, what);
}

static void set_two_inside(pass *p, model_entry *e, size_t n, const char *what) {
    set_inside(p, e, what);
    if (model_top == 0) return;
    model_entry *other = &model[(n * 7 + 3) % (size_t)model_top];
    if (other->live) set_inside(p, other, what);
}

/* Remove the key of e inside a pass, by its bytes at an address of the
 * model's, then again, which finds nothing. */
static void remove_inside(ld_bytemap *map, model_entry *e, const char *what) {
    key_text k = e->key;
    void *want = e->value;
    uint8_t *block = block_of(&k);
    void *removed = (void *)1;
    if (!ld_bytemap_remove(map, given_at(&k, block), k.length, &removed) || removed != want)
        fuzz_fail(TARGET, "ld_bytemap_remove of a key of %zu bytes inside %s gave %p, not %p", k.length, what, removed, want);
    if (ld_bytemap_remove(map, given_at(&k, block), k.length, &removed) || removed != NULL)
        fuzz_fail(TARGET, "ld_bytemap_remove of a key of %zu bytes again, inside %s, did not give false and NULL", k.length,
                  what);
    free(block);
    model_remove(&k);
}

static bool visit(const void *key, size_t length, void *value, void *user_data) {
    pass *p = user_data;
    model_entry *e = given(p, "ld_bytemap_iterate", key, length, value);
    size_t n = p->given - 1;
    if (p->removing && (p->remove_mask >> (n % 64) & 1)) remove_inside(p->map, e, "ld_bytemap_iterate");
    else if (p->removing) set_two_inside(p, e, n, "inside ld_bytemap_iterate");
    return p->stop_after == 0 || p->given < p->stop_after;
}

static bool choose(const void *key, size_t length, void *value, void *context) {
    pass *p = context;
    model_entry *e = given(p, "ld_bytemap_remove_if", key, length, value);
    size_t n = p->given - 1;
    if (!(p->remove_mask >> (n % 64) & 1)) {
        set_two_inside(p, e, n, "inside ld_bytemap_remove_if");
        return false;
    }
    key_text k = e->key;
    model_remove(&k);   /* the map removes it once this returns; its block is let go after the operation */
    p->chosen++;
    return true;
}

static void run_pass(fuzz_input *in, ld_bytemap *map, enum kind kind) {
    pass p = { .map = map, .removing = kind == MAP_ITERATE_REMOVE };
    if (kind == MAP_ITERATE) p.stop_after = fuzz_take_u8(in);
    else p.remove_mask = fuzz_take_u64(in);
    static bool live_before[MODEL_MAX];
    size_t count_before = model_count;
    int top = model_top;
    for (int i = 0; i < top; i++) {
        model[i].visits = 0;
        live_before[i] = model[i].live;
    }
    const char *what = "ld_bytemap_iterate";
    if (kind == MAP_REMOVE_IF) {
        what = "ld_bytemap_remove_if";
        size_t removed = ld_bytemap_remove_if(map, choose, &p);
        if (removed != p.chosen) fuzz_fail(TARGET, "ld_bytemap_remove_if gave %zu, its predicate chose %zu", removed, p.chosen);
    } else {
        ld_bytemap_iterate(map, visit, &p);
    }
    size_t want = p.stop_after != 0 && p.stop_after < count_before ? p.stop_after : count_before;
    if (p.given != want) fuzz_fail(TARGET, "%s gave %zu keys of %zu, stopping after %zu", what, p.given, count_before, p.stop_after);
    for (int i = 0; i < top; i++) {
        if (!live_before[i]) continue;
        if (model[i].visits > 1 || (want == count_before && model[i].visits != 1))
            fuzz_fail(TARGET, "%s gave a key of %zu bytes %" PRIu32 " times", what, model[i].key.length, model[i].visits);
    }
}

/* --- Cursors: model_hashmap's, with lengths --- */

static size_t cursor_work;
static uint32_t inner_visits[MODEL_MAX];

static void inner_pass(ld_bytemap *map) {
    for (int i = 0; i < model_top; i++) inner_visits[i] = 0;
    ld_bytemap_cursor cursor = {};
    const void *key;
    size_t length, given_keys = 0;
    void *value;
    while (ld_bytemap_next(map, &cursor, &key, &length, &value)) {
        key_text k;
        if (length > MAX_LONG) fuzz_fail(TARGET, "a cursor's pass inside another gave a key of %zu bytes", length);
        memcpy(k.bytes, key, length);
        k.length = length;
        model_entry *e = model_find(&k);
        if (e == NULL || e->value != value)
            fuzz_fail(TARGET, "a cursor's pass inside another gave a key of %zu bytes with value %p, which the model %s",
                      length, value, e == NULL ? "does not hold" : "holds with another");
        check_pointer(e, key, length, "a cursor's pass inside another");
        inner_visits[e - model]++;
        given_keys++;
    }
    if (given_keys != model_count)
        fuzz_fail(TARGET, "a cursor's pass inside another gave %zu keys, not %zu", given_keys, model_count);
    for (int i = 0; i < model_top; i++)
        if (model[i].live && inner_visits[i] != 1)
            fuzz_fail(TARGET, "a cursor's pass inside another gave a key %" PRIu32 " times", inner_visits[i]);
    if (map->passes != 1)
        fuzz_fail(TARGET, "a cursor's pass inside another left %zu passes going on, not the outer one", map->passes);
}

static void cursor_pass(fuzz_input *in, ld_bytemap *map) {
    pass p = { .map = map, .removing = true };
    p.stop_after = fuzz_take_u8(in);
    p.remove_mask = fuzz_take_u64(in);
    static bool live_before[MODEL_MAX];
    size_t count_before = model_count;
    if (count_before != 0) {
        size_t calls = (MAX_CURSOR_WORK - cursor_work) / count_before;
        if (calls < 4) return;
        if (calls - 3 < count_before && (p.stop_after == 0 || p.stop_after > calls - 3)) p.stop_after = calls - 3;
        size_t keys = p.stop_after != 0 && p.stop_after < count_before ? p.stop_after : count_before;
        cursor_work += (keys + 3) * count_before;
    }
    int top = model_top;
    for (int i = 0; i < top; i++) {
        model[i].visits = 0;
        live_before[i] = model[i].live;
    }
    ld_bytemap_cursor cursor = {};
    const void *key;
    size_t length;
    void *value;
    while (ld_bytemap_next(map, &cursor, &key, &length, &value)) {
        if (map->passes != 1) fuzz_fail(TARGET, "ld_bytemap_next's pass is not the one going on: %zu", map->passes);
        model_entry *e = given(&p, "ld_bytemap_next", key, length, value);
        size_t n = p.given - 1;
        if (p.remove_mask >> (n % 64) & 1) {
            remove_inside(map, e, "a cursor's pass");
        } else if (n % 4 == 3) {
            size_t cost = (model_count + 1) * model_count;
            if (cost <= MAX_CURSOR_WORK - cursor_work) {
                cursor_work += cost;
                inner_pass(map);
            }
        } else {
            set_two_inside(&p, e, n, "inside a cursor's pass");
        }
        if (p.stop_after != 0 && p.given >= p.stop_after) {
            ld_bytemap_stop(map, &cursor);
            break;
        }
    }
    key = "";
    length = 1;
    value = (void *)1;
    if (ld_bytemap_next(map, &cursor, &key, &length, &value) || key != NULL || length != 0 || value != NULL)
        fuzz_fail(TARGET, "ld_bytemap_next after its pass ended did not give false, with a NULL key, 0 and NULL");
    ld_bytemap_stop(map, &cursor);
    size_t want = p.stop_after != 0 && p.stop_after < count_before ? p.stop_after : count_before;
    if (p.given != want)
        fuzz_fail(TARGET, "ld_bytemap_next gave %zu keys of %zu, stopping after %zu", p.given, count_before, p.stop_after);
    for (int i = 0; i < top; i++) {
        if (!live_before[i]) continue;
        if (model[i].visits > 1 || (want == count_before && model[i].visits != 1))
            fuzz_fail(TARGET, "ld_bytemap_next gave a key %" PRIu32 " times", model[i].visits);
    }
}

/* --- SHRINK and RESERVE --- */

/* The smallest table whose 3/4 holds count entries: none for none, else a
 * power of two of at least 16; 0 too when it would not fit in memory. */
static size_t fitted_capacity(size_t count) {
    if (count == 0) return 0;
    size_t c = 16;
    while (count > c / 4 * 3) {
        if (c > SIZE_MAX / 2 / sizeof(ld_bytemap_entry)) return 0;
        c *= 2;
    }
    return c;
}

static void shrink(fuzz_input *in, ld_bytemap *map) {
    uint8_t byte = fuzz_take_u8(in);
    unsigned refuse = byte >= 0xC0 ? 1 + (byte & 1) : 0;
    const ld_bytemap_entry *entries = map->entries;
    size_t capacity = map->capacity, fitted = fitted_capacity(model_count);
    uint64_t generation = map->generation;
    bool keyed = map->keyed;
    uint8_t hash_key[16];
    memcpy(hash_key, map->hash_key, 16);
    heap_count_from();
    if (refuse != 0) heap_fail_after(refuse - 1);
    lc_result r = ld_bytemap_shrink(map);
    bool met = heap.refused != 0;
    heap.fail_armed = false;
    if (fitted >= capacity) {
        if (lc_is_err(r) || heap_calls() != 0 || map->entries != entries || map->generation != generation)
            fuzz_fail(TARGET, "SHRINK: ld_bytemap_shrink of a table of %zu slots, with %zu entries, changed the map",
                      capacity, model_count);
        return;
    }
    if (fitted == 0) {
        if (lc_is_err(r) || heap.allocates != 0 || heap.frees != 1 || map->entries != NULL || map->capacity != 0 ||
            map->keyed != keyed || memcmp(map->hash_key, hash_key, 16) != 0 || map->generation == generation)
            fuzz_fail(TARGET, "SHRINK: ld_bytemap_shrink of no entries did not free the table alone, keeping the key");
        model_capacity = 0;
        return;
    }
    if (heap.allocates - heap.refused != heap.frees)
        fuzz_fail(TARGET, "SHRINK: ld_bytemap_shrink allocated %zu blocks and freed %zu", heap.allocates - heap.refused,
                  heap.frees);
    if (lc_is_err(r)) {
        if (r.error != LC_ERR_NOMEM || !met || refuse != 1)
            fuzz_fail(TARGET, "SHRINK: ld_bytemap_shrink failed with %d, %s the heap's refusal of allocation %u",
                      (int)r.error, met ? "having met" : "without meeting", refuse);
        if (map->entries != entries || map->capacity != capacity || map->generation != generation)
            fuzz_fail(TARGET, "SHRINK: ld_bytemap_shrink failed, and did not leave the map as it was");
        return;
    }
    if (met && (refuse == 1 || map->rekeys_skipped != 1))
        fuzz_fail(TARGET, "SHRINK: ld_bytemap_shrink, whose allocation %u the heap refused, succeeded", refuse);
    if (map->capacity != fitted || map->generation == generation)
        fuzz_fail(TARGET, "SHRINK: ld_bytemap_shrink of %zu entries gave %zu slots, not %zu", model_count, map->capacity, fitted);
    model_capacity = fitted;
}

static void reserve(fuzz_input *in, ld_bytemap *map) {
    size_t n = fuzz_take_u16(in) & 0xfff;
    uint8_t byte = fuzz_take_u8(in);
    bool refuse = byte >= 0xC0;
    const ld_bytemap_entry *entries = map->entries;
    size_t capacity = map->capacity, rekeys = rekeys_counted(map);
    uint64_t generation = map->generation;
    bool keyed = map->keyed;
    uint8_t hash_key[16];
    memcpy(hash_key, map->hash_key, 16);

    size_t want = model_count + n, fitted = fitted_capacity(want);
    int32_t expect = 0;
    bool grows = n != 0 && fitted > model_capacity;
    if (grows) {
        size_t held;
        if (model_max_count == 0 || model_max_bytes == 0) expect = LC_ERR_INVAL;
        else if (want > model_max_count ||
                 __builtin_add_overflow(fitted * sizeof(ld_bytemap_entry), model_key_bytes, &held) ||
                 held > model_max_bytes)
            expect = LC_ERR_NOSPC;
    }
    heap_count_from();
    if (grows && expect == 0 && refuse) heap_fail_after(0);
    lc_result r = ld_bytemap_reserve(map, n);
    bool met = heap.refused != 0;
    heap.fail_armed = false;
    if (!grows || expect != 0) {
        if (r.error != expect || heap_calls() != 0 || map->entries != entries || map->generation != generation)
            fuzz_fail(TARGET, "RESERVE: ld_bytemap_reserve of %zu more than %zu in %zu slots, with limits of %zu entries "
                      "and %zu bytes, gave %d with %zu heap calls, not %d with none, or changed the map", n, model_count,
                      model_capacity, model_max_count, model_max_bytes, (int)r.error, heap_calls(), (int)expect);
        return;
    }
    if (refuse) {
        if (r.error != LC_ERR_NOMEM || !met || map->entries != entries || map->capacity != capacity ||
            map->generation != generation || map->keyed != keyed || memcmp(map->hash_key, hash_key, 16) != 0)
            fuzz_fail(TARGET, "RESERVE: ld_bytemap_reserve, its table refused, gave %d and did not leave the map as it was",
                      (int)r.error);
        if (heap.allocates - heap.refused != heap.frees)
            fuzz_fail(TARGET, "RESERVE: a refused reserve allocated %zu blocks and freed %zu", heap.allocates - heap.refused,
                      heap.frees);
        return;
    }
    if (lc_is_err(r) || map->capacity != fitted || map->generation == generation)
        fuzz_fail(TARGET, "RESERVE: ld_bytemap_reserve of %zu more than %zu gave %d and %zu slots, not %zu", n, model_count,
                  (int)r.error, map->capacity, fitted);
    /* Its table, and the rekey's when the new table passes a bound; and the
     * old table freed, and the rekey's old one. */
    size_t made = rekeys_counted(map) - rekeys;
    if (heap.allocates > 1 + made || heap.frees != heap.allocates - (capacity == 0 ? 1 : 0))
        fuzz_fail(TARGET, "RESERVE: ld_bytemap_reserve allocated %zu blocks and freed %zu", heap.allocates, heap.frees);
    model_capacity = fitted;
}

/* --- LIMITS --- */

static size_t near(size_t at, uint32_t v) {
    return at >= 2 ? at - 2 + v % 5 : v % 3;
}

static ld_limits take_limits(fuzz_input *in) {
    uint8_t mode = fuzz_take_u8(in);
    uint32_t v = fuzz_take_u32(in);
    size_t held = model_capacity * sizeof(ld_bytemap_entry) + model_key_bytes;
    ld_limits l;
    switch (mode % 8) {
    case 0:  l.max_count = 0; break;
    case 1:  l.max_count = 1 + v % 16; break;
    case 2:  l.max_count = near(model_count, v); break;
    case 3:  l.max_count = v % 512; break;
    case 4:  l.max_count = LD_NO_LIMIT - 1 - v % 2; break;
    default: l.max_count = LD_NO_LIMIT; break;
    }
    v >>= 8;
    switch (mode / 8 % 8) {
    case 0:  l.max_bytes = 0; break;
    case 1:  l.max_bytes = 1 + v % 1024; break;
    case 2:  l.max_bytes = near(held, v); break;
    case 3:  l.max_bytes = held + v % 4096; break;
    case 4:  l.max_bytes = (1 + v % 64) * 1024; break;
    case 5:  l.max_bytes = LD_NO_LIMIT - 1 - v % 2; break;
    default: l.max_bytes = LD_NO_LIMIT; break;
    }
    return l;
}

static void set_limits(fuzz_input *in, ld_bytemap *map) {
    ld_limits l = take_limits(in);
    uint64_t generation = map->generation;
    heap_count_from();
    lc_result r = ld_bytemap_set_limits(map, l);
    int32_t want = 0;
    if (l.max_count == 0 || l.max_bytes == 0) want = LC_ERR_INVAL;
    else if (model_count > l.max_count || model_capacity * sizeof(ld_bytemap_entry) + model_key_bytes > l.max_bytes)
        want = LC_ERR_NOSPC;
    if (r.error != want || heap_calls() != 0 || map->generation != generation)
        fuzz_fail(TARGET, "ld_bytemap_set_limits of %zu entries and %zu bytes gave %d with %zu heap calls, not %d with none",
                  l.max_count, l.max_bytes, (int)r.error, heap_calls(), (int)want);
    if (want == 0) {
        model_max_count = l.max_count;
        model_max_bytes = l.max_bytes;
    }
}

/* --- CLEAR --- */

static ld_bytemap *clearing;
static size_t freed_count, freed_null, clear_count_before;
static bool value_freed[VALUE_MAX];

static void record_freed(void *value) {
    if (ld_bytemap_count(clearing) != clear_count_before)
        fuzz_fail(TARGET, "inside ld_bytemap_clear, value_free sees %zu entries, not %zu", ld_bytemap_count(clearing),
                  clear_count_before);
    freed_count++;
    if (value == NULL) {
        freed_null++;
        return;
    }
    uintptr_t n = (uintptr_t)value / 16;
    if (n == 0 || n >= VALUE_MAX || (uintptr_t)value % 16 != 0)
        fuzz_fail(TARGET, "ld_bytemap_clear gave value_free %p, which no set gave", value);
    if (value_freed[n]) fuzz_fail(TARGET, "ld_bytemap_clear gave value_free %p twice", value);
    value_freed[n] = true;
}

static void clear(fuzz_input *in, ld_bytemap *map) {
    bool with_value_free = fuzz_take_u8(in) & 1;
    ld_bytemap_entry *entries = map->entries;
    size_t capacity = map->capacity;
    bool keyed = map->keyed;
    uint8_t key[16];
    memcpy(key, map->hash_key, 16);
    clearing = map;
    freed_count = freed_null = 0;
    clear_count_before = model_count;
    ld_bytemap_clear(map, with_value_free ? record_freed : NULL);
    if (map->entries != entries || map->capacity != capacity || map->keyed != keyed || memcmp(map->hash_key, key, 16) != 0)
        fuzz_fail(TARGET, "ld_bytemap_clear did not keep the table and the key");
    if (with_value_free) {
        size_t null_values = 0;
        for (int i = 0; i < model_top; i++) {
            if (!model[i].live) continue;
            if (model[i].value == NULL) {
                null_values++;
                continue;
            }
            uintptr_t n = (uintptr_t)model[i].value / 16;
            if (!value_freed[n]) fuzz_fail(TARGET, "ld_bytemap_clear did not give value_free the value %p", model[i].value);
            value_freed[n] = false;
        }
        if (freed_count != model_count || freed_null != null_values)
            fuzz_fail(TARGET, "ld_bytemap_clear called value_free %zu times, %zu with NULL, for %zu entries, %zu NULL",
                      freed_count, freed_null, model_count, null_values);
    }
    model_clear();
}

/* --- The run --- */

/* The number of operations run, for a driver that counts them. */
size_t model_bytemap_operations;

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size) {
    fuzz_input in = fuzz_input_of(data, size);
    operation = "the start";
    model_borrowed = false;
    model_clear();
    let_go_count = 0;
    next_value = 1;
    pass_sets = 0;
    cursor_work = 0;
    random_key_count = 0;
    random_key_seen = false;
    keyed_by_caller = true;
    memcpy(caller_key, first_key, sizeof caller_key);
    model_max_count = model_max_bytes = LD_NO_LIMIT;
    model_capacity = 0;
    ld_bytemap map = ld_bytemap_create_keyed(first_key, LD_KEYS_COPIED);
    int fills = 0;
    static const char *const names[MAP_KINDS] = {
        "SET", "INSERT", "FIND", "CONTAINS", "TEXT", "REMOVE", "ITERATE", "ITERATE_REMOVE", "FILL", "DESTROY",
        "REMOVE_IF", "CLEAR", "NEXT", "SHRINK", "LIMITS", "CREATE_WITH", "RESERVE",
    };
    static key_text k;

    for (size_t op = 0; op < MAX_OPS && !fuzz_is_done(&in); op++) {
        enum kind kind = (enum kind)(fuzz_take_u8(&in) % MAP_KINDS);
        operation = names[kind];
        model_bytemap_operations++;
        switch (kind) {
        case MAP_SET:
        case MAP_INSERT: {
            take_key(&in, &k);
            unsigned refuse;
            void *value = take_value(&in, &refuse);
            put_key(&map, &k, value, kind == MAP_INSERT, refuse, names[kind]);
            if (kind == MAP_INSERT) {
                void *found = (void *)1;
                model_entry *e = model_find(&k);
                if (e != NULL && (!ld_bytemap_find(&map, k.bytes, k.length, &found) || found != e->value))
                    fuzz_fail(TARGET, "INSERT: the value written through the place is not the one found");
            }
            break;
        }
        case MAP_FIND:
        case MAP_CONTAINS: {
            take_key(&in, &k);
            model_entry *e = model_find(&k);
            uint8_t *block = block_of(&k);
            if (kind == MAP_FIND) {
                void *found = (void *)1;
                bool held = ld_bytemap_find(&map, given_at(&k, block), k.length, &found);
                if (held != (e != NULL) || found != (e ? e->value : NULL))
                    fuzz_fail(TARGET, "ld_bytemap_find of a key of %zu bytes gave %d and %p, not %d and %p", k.length, held,
                              found, e != NULL, e ? e->value : NULL);
            } else if (ld_bytemap_contains(&map, given_at(&k, block), k.length) != (e != NULL)) {
                fuzz_fail(TARGET, "ld_bytemap_contains of a key of %zu bytes is %d", k.length, e == NULL);
            }
            free(block);
            break;
        }
        case MAP_TEXT: {
            take_key(&in, &k);
            size_t n = 0;
            char text[MAX_LONG + 1];
            for (size_t i = 0; i < k.length; i++)
                if (k.bytes[i] != 0) text[n++] = (char)k.bytes[i];
            text[n] = '\0';
            memcpy(k.bytes, text, n);
            k.length = n;
            model_entry *e = model_find(&k);
            char *string = strdup(text);
            if (string == NULL) abort();
            void *found = (void *)1;
            bool held = ld_hashmap_find(&map, string, &found);
            if (held != (e != NULL) || found != (e ? e->value : NULL) || ld_hashmap_contains(&map, string) != held)
                fuzz_fail(TARGET, "ld_hashmap_find of a C string of %zu bytes gave %d and %p, not %d and %p", n, held,
                          found, e != NULL, e ? e->value : NULL);
            free(string);
            break;
        }
        case MAP_REMOVE: {
            take_key(&in, &k);
            model_entry *e = model_find(&k);
            void *want = e ? e->value : NULL;
            void *got = (void *)1;
            bool odd = k.length % 2 != 0;
            uint8_t *block = block_of(&k);
            bool removed = ld_bytemap_remove(&map, given_at(&k, block), k.length, odd ? NULL : &got);
            free(block);
            if (removed != (e != NULL) || (!odd && got != want))
                fuzz_fail(TARGET, "ld_bytemap_remove of a key of %zu bytes gave %d and %p, not %d and %p", k.length,
                          removed, odd ? want : got, e != NULL, want);
            model_remove(&k);
            break;
        }
        case MAP_ITERATE:
        case MAP_ITERATE_REMOVE:
        case MAP_REMOVE_IF:
            run_pass(&in, &map, kind);
            break;
        case MAP_FILL: {
            unsigned base = fuzz_take_u8(&in), n = fuzz_take_u8(&in);
            if (++fills > MAX_FILLS) break;
            for (unsigned i = 0; i < n; i++) {
                /* "f", a NUL, and the number: keys with a NUL among them. */
                k.bytes[0] = 'f';
                k.bytes[1] = 0;
                k.bytes[2] = (uint8_t)((base + i) & 0xff);
                k.bytes[3] = (uint8_t)((base + i) >> 8);
                k.length = 4;
                put_key(&map, &k, (void *)(next_value++ * 16), i % 2 != 0, 0, "FILL");
            }
            break;
        }
        case MAP_DESTROY:
        case MAP_CREATE_WITH: {
            ld_bytemap_destroy(&map);
            if (map.entries != NULL || map.capacity != 0 || map.count != 0 || map.key_bytes != 0)
                fuzz_fail(TARGET, "ld_bytemap_destroy left capacity %zu, count %zu, %zu bytes of keys", map.capacity,
                          map.count, map.key_bytes);
            static const uint8_t zeros[16];
            if (map.keyed || memcmp(map.hash_key, zeros, 16) != 0) fuzz_fail(TARGET, "ld_bytemap_destroy left the map's key");
            if (map.max_count != model_max_count || map.max_bytes != model_max_bytes || map.borrowed != model_borrowed)
                fuzz_fail(TARGET, "ld_bytemap_destroy did not keep the limits and the kind of keys");
            model_clear();
            model_capacity = 0;
            map = new_map(&in, kind == MAP_CREATE_WITH);
            break;
        }
        case MAP_CLEAR:
            clear(&in, &map);
            break;
        case MAP_NEXT:
            cursor_pass(&in, &map);
            break;
        case MAP_SHRINK:
            shrink(&in, &map);
            check_contents(&map, "SHRINK");
            break;
        case MAP_LIMITS:
            set_limits(&in, &map);
            break;
        case MAP_RESERVE:
            reserve(&in, &map);
            check_contents(&map, "RESERVE");
            break;
        case MAP_KINDS:
            break;
        }
        check_count(&map, names[kind]);
        if (kind != MAP_FIND && kind != MAP_CONTAINS && kind != MAP_TEXT && kind != MAP_ITERATE)
            check_table(&map, names[kind]);
        release_let_go();
    }
    operation = "the end";
    check_contents(&map, "the last operation");
    ld_bytemap_destroy(&map);
    model_clear();
    release_let_go();
    return 0;
}
