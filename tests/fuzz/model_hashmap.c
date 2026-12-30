/*
 * model_hashmap — ld_hashmap against a plain model.
 *
 * The model is a list of the keys and values the map should hold, found by
 * a hash of its own (djb2) through chains, so it shares nothing with
 * ld_hashmap's Robin Hood table but the keys. The input is a list of
 * operations, each run on both:
 *
 *   SET             ld_hashmap_set of a key and a value, which may be
 *                   NULL; a key already there takes the new value, which
 *                   must succeed, allocate nothing, free nothing, and
 *                   leave the table, the count and the generation as they
 *                   were (overwrite). When the input says so, the heap
 *                   refuses the set's first allocation or its second
 *                   (set_refused): a set of a new key then fails with
 *                   LC_ERR_NOMEM, with the map as it was and every block
 *                   it allocated freed, but where the refusal fell on a
 *                   rekey's table, which the map skips, and succeeds
 *                   then; an overwrite never meets it
 *   FIND, CONTAINS  ld_hashmap_find and ld_hashmap_contains: for a key
 *                   the model holds, find true and the model's value,
 *                   NULL or not, and contains true; for a key it lacks,
 *                   find false and NULL, and contains false
 *   REMOVE          ld_hashmap_remove: true and the value removed, or
 *                   false and NULL; for a key of odd length, with no
 *                   pointer for the value
 *   ITERATE         ld_hashmap_iterate, whose function stops it after as
 *                   many entries as the input says, or none: each key it
 *                   is given is in the model with its value, and is given
 *                   once, and a whole pass gives every key; inside the
 *                   pass, ld_hashmap_find of the key gives true and its
 *                   value, and ld_hashmap_contains true
 *   ITERATE_REMOVE  ld_hashmap_iterate whose function removes the key it
 *                   is given when the input says so, with
 *                   ld_hashmap_remove, which must give true and its value,
 *                   then removes it again, which must give false and
 *                   NULL; and otherwise gives a new value to the key it is
 *                   given and to another key the model holds, as an
 *                   overwrite above: the pass must still give every key
 *                   it started with once, with the value it holds when the
 *                   pass reaches it
 *   FILL            up to 255 keys set in a row, so the table grows; a
 *                   key already there is an overwrite
 *   DESTROY         ld_hashmap_destroy, which keeps the limits, then a
 *                   new map of either kind, with none
 *   REMOVE_IF       ld_hashmap_remove_if, whose predicate says to remove
 *                   the keys the input says, and gives each other key it
 *                   is given, and another key the model holds, a new
 *                   value, as ITERATE_REMOVE does: it is given every key
 *                   once, each in the model with its value, and the call
 *                   gives the count of those it removed
 *   CLEAR           ld_hashmap_clear, with a value_free or none, as the
 *                   input says: value_free is given each value once,
 *                   NULL ones too, while the map holds every entry still,
 *                   and the map keeps its table and its key
 *   NEXT            a cursor's pass: ld_hashmap_next until it gives
 *                   false, or, after as many keys as the input says, or
 *                   as it can still pay for ("The cursors' work" below),
 *                   ld_hashmap_stop. For each key it gives, as the input
 *                   says: its removal, with ld_hashmap_remove, which must
 *                   give true and its value, then false and NULL; a whole
 *                   cursor's pass inside this one, which must give every
 *                   key the model holds once, with its value, when the
 *                   input can pay for it; or a new value for it and for
 *                   another key the model holds, as ITERATE_REMOVE does.
 *                   The pass must give every key it started with once,
 *                   with the value it holds when the pass reaches it,
 *                   then false, with a NULL key and value, to a next
 *                   after its end; and leave no pass going on
 *   SHRINK          ld_hashmap_shrink: the table becomes the smallest
 *                   that holds the count, a power of two of at least 16
 *                   filled to at most 3/4, or none with no entries, the
 *                   map keeping its key, every entry and its value; with
 *                   no change, table and generation, when the table is
 *                   that one already. When the input says so, the heap
 *                   refuses its first allocation, the new table, and the
 *                   shrink fails with LC_ERR_NOMEM, with the map as it
 *                   was; or its second, which only the table of a rekey
 *                   is, which the map then skips, and the shrink succeeds
 *   LIMITS          ld_hashmap_set_limits: each limit 0, a few, about the
 *                   count or what the map holds, below or about one
 *                   table, just below LD_NO_LIMIT, or LD_NO_LIMIT. It
 *                   gives LC_ERR_INVAL for a 0, LC_ERR_NOSPC when the map
 *                   holds more than the new limits, and keeps its limits
 *                   then; it calls the heap not once, and leaves the
 *                   generation as it was
 *   CREATE_WITH     ld_hashmap_destroy, then a new map of either kind, as
 *                   DESTROY's, of ld_hashmap_create_with or
 *                   ld_hashmap_create_keyed_with, the heap, and such
 *                   limits, a 0 among them too
 *
 * The limits. The model keeps the map's limits, which destroy leaves as
 * they were; the bytes of its keys' copies, each its length and a NUL;
 * and the capacity of the map's table, 16 slots at the first set, twice
 * as many at each set of a new key that would fill more than 3/4 of them,
 * the fitted one after a shrink, and none after a destroy. A set of a new
 * key, by SET or FILL, must give LC_ERR_INVAL when a limit is 0, and
 * LC_ERR_NOSPC when the map holds max_count entries, or when the table it
 * will have, the larger one when it grows, its keys' copies and the new
 * key's would be more than max_bytes bytes: with no heap call, and the map
 * as it was, its table, count, generation, key and the bytes it counts;
 * an overwrite is never refused, nor are a removal, a clear, a shrink or
 * a rekey. After each operation the map's limits, its count of its keys'
 * bytes and its capacity must be the model's.
 *
 * The map is of one of two kinds, as the input says. One of
 * ld_hashmap_create takes its key from lc_random_bytes at its first set,
 * from lightc's src/random.c, whose getrandom the shim makes with
 * syscall(2): where it places keys differs from run to run, so a failure
 * of such a map may not repeat when its input runs again. One of
 * ld_hashmap_create_keyed takes the caller's key, and places keys the
 * same way on every run. The first map is of the second kind, with the
 * key 00 01 .. 0f, so an input with no DESTROY runs the same every time;
 * each DESTROY makes a map of the kind its input says.
 *
 * A key is one of 256 short ones ("k0" to "k255"), which collide often, or
 * up to 16 bytes of the input with no NUL. Each is passed from a block of
 * malloc's that is freed after the call, so ASan stops a map that keeps
 * the caller's pointer instead of its own copy.
 *
 * After each operation ld_hashmap_count must be the model's count, and
 * after each that can change the table, the map must keep its invariants
 * (check_table): ld_hashmap_check, the map's own checker, must return,
 * which <lightdata/hashmap.h> says checks a capacity of 0 with no table,
 * or a power of two of at least 16 filled to at most 3/4; as many entries
 * as the count; each entry's cached hash SipHash-1-3 of its string under
 * the map's key, and its length its string's length; no entry further
 * from the slot its hash picks than one more than the entry before it,
 * which a probe's early stop needs; a table only with a key, and a key of
 * zeros without one; and the marks of the passes. The lane builds the
 * library with LD_PARANOID, so each call of the map that may change it
 * also checks it as it returns, inside the passes too. The map's key, as
 * the model knows it (check_key): a map of ld_hashmap_create_keyed keeps
 * the caller's; and a map of ld_hashmap_create, once it took one, has a
 * key that no map of that kind before it in the input had. After each
 * DESTROY's ld_hashmap_destroy the map has no table and no key, and the
 * 16 bytes of its key are zero: the wipe. And no pass is left going on
 * after any operation. At the end of the input every key of the model
 * must be found with its value, and ld_hashmap_destroy must free every
 * block, which LeakSanitizer checks.
 *
 * An overwrite's allocations and frees are counted by hooks of ASan's,
 * which __sanitizer_install_malloc_and_free_hooks installs: the shim
 * makes lightc's heap glibc's malloc, which ASan's allocator serves. The
 * new values set inside the passes are at most MAX_PASS_SETS an input.
 *
 * The cursors' work. With LD_PARANOID the map's checker walks the whole
 * map as each ld_hashmap_next and each ld_hashmap_stop returns. So a pass
 * over n keys walks n entries n times, and NEXT's, which has a pass inside
 * it at every fourth key, n times that again: unbounded, an input of a few
 * kilobytes ran for half a minute, all of it in the checker, where it runs
 * in a fifth of a second without LD_PARANOID. An input therefore pays for
 * each such call with the entries the map holds, up to MAX_CURSOR_WORK of
 * them: a pass inside another that it cannot pay for whole is left out,
 * and NEXT's own pass stops where the input can pay for no more keys, as
 * a stop of its input's does, or is left out when it cannot pay for one.
 *
 * Known defects of lightdata it allows, by their ids, so the item that
 * fixes one deletes its allowance: none.
 *
 * tests/fuzz/weak_hashmap.c is this target again, over the same corpus,
 * with a hash that piles keys up or lays them out along a run, so that
 * its maps pass the probe bound or the shift bound and rekey; it changes
 * nothing here but the name its failures give.
 *
 * Input, read with tests/fuzz/fuzz.h: operations until the input ends,
 * each a byte whose value modulo MAP_KINDS is its kind, then its
 * arguments, as the functions below read them: DESTROY's a byte, odd for
 * a map of ld_hashmap_create_keyed, then the 16 bytes of its key, zeros
 * past the input's end, and even for one of ld_hashmap_create; CLEAR's a
 * byte, odd for a value_free and even for none; SET's value byte is 0
 * modulo 8 for a NULL value, and from 0xF8 up has the heap refuse the
 * set's first allocation, when its bit 1 is clear, or its second; NEXT's
 * a byte, the keys after which it stops, 0 for none, then 8 bytes, whose
 * bit n % 64 says to remove the nth key given; SHRINK's a byte, which
 * from 0xC0 up has the heap refuse the shrink's first allocation, when
 * its bit 0 is clear, or its second; LIMITS's limits, a byte, whose low 3
 * bits pick max_count and next 3 max_bytes, then a u32; CREATE_WITH's
 * DESTROY's arguments, then limits. tests/fuzz/seeds.sh writes inputs of
 * this form.
 *
 * lightc's heap is wrapped by tests/fuzz/heap.h, through -Wl,--wrap on
 * the target's hosted_target line, for those refusals and to count each
 * set's allocations and frees; its budget is lifted, as the model sets no
 * size the heap must refuse.
 */
#define _GNU_SOURCE
#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <sanitizer/allocator_interface.h>

#include <lightc/assert.h>
#include <lightdata/hashmap.h>

#include "fuzz.h"

#define HEAP_BUDGET SIZE_MAX
#include "heap.h"

/* The name failures give: tests/fuzz/weak_hashmap.c, which runs this
 * target again over a hash that piles keys up, gives its own. */
#ifndef TARGET
#define TARGET "model_hashmap"
#endif

/* The operation going on, or the last one, for lc_panic_at. */
static const char *operation = "the start";

/* The map stops the program with lc_panic when a pass's function changes
 * the map as the pass forbids, which this target never does, and when
 * ld_hashmap_check finds an invariant broken. The lane links no lightc
 * library, whose lc_panic_at ends the process through its own signal code,
 * so the target gives its own: a failure, which names where the map
 * panicked, in or after which operation, and why, as "ld_hashmap_check:
 * " and the invariant. */
void lc_panic_at(const char *file, int line, const char *message) {
    fuzz_fail(TARGET, "lc_panic at %s:%d, in or after %s: %s", file ? file : "?", line, operation,
              message ? message : "panic");
}

#define MAX_OPS 2000
#define MAX_KEY 16
#define MAX_FILLS 8
#define MAX_PASS_SETS 4096
#define MAX_CURSOR_WORK ((size_t)1 << 22)
#define MODEL_MAX 4096
#define MODEL_BUCKETS 1024
/* Above the number of every value an input can set: one a SET, 255 a
 * FILL, and MAX_PASS_SETS inside the passes. */
#define VALUE_MAX (MAX_OPS + MAX_FILLS * 255 + MAX_PASS_SETS + 2)

/* --- The heap's calls, counted by ASan's hooks --- */

static size_t mallocs, frees;

static void count_malloc(const volatile void *ptr, size_t size) {
    (void)ptr, (void)size;
    mallocs++;
}

static void count_free(const volatile void *ptr) {
    (void)ptr;
    frees++;
}

enum kind {
    MAP_SET, MAP_FIND, MAP_CONTAINS, MAP_REMOVE, MAP_ITERATE,
    MAP_ITERATE_REMOVE, MAP_FILL, MAP_DESTROY, MAP_REMOVE_IF, MAP_CLEAR,
    MAP_NEXT, MAP_SHRINK, MAP_LIMITS, MAP_CREATE_WITH,
    MAP_KINDS
};

/* --- The model: entries in chains of a djb2 hash --- */

typedef struct {
    char key[MAX_KEY + 8];
    void *value;
    int next;          /* the next entry of its chain, or of the free list */
    bool live;
    uint32_t visits;   /* times the pass going on gave it */
} model_entry;

static model_entry model[MODEL_MAX];
static int buckets[MODEL_BUCKETS];
static int free_list;     /* entries removed, to use again, or -1 */
static size_t model_count;
/* The entries used since the model was cleared are those below model_top,
 * so the loops over the model end there. */
static int model_top;
/* The map's limits; the bytes of its keys' copies, each its length and a
 * NUL; and the slots of its table. */
static size_t model_max_count, model_max_bytes, model_key_bytes, model_capacity;

static uint32_t model_hash(const char *key) {
    uint32_t h = 5381;
    for (; *key; key++) h = h * 33 + (uint8_t)*key;
    return h % MODEL_BUCKETS;
}

static void model_clear(void) {
    for (int i = 0; i < MODEL_BUCKETS; i++) buckets[i] = -1;
    for (int i = 0; i < model_top; i++) model[i].live = false;
    free_list = -1;
    model_count = 0;
    model_top = 0;
    model_key_bytes = 0;
}

static model_entry *model_find(const char *key) {
    for (int i = buckets[model_hash(key)]; i >= 0; i = model[i].next)
        if (strcmp(model[i].key, key) == 0) return &model[i];
    return NULL;
}

/* Set key to value; false when the model is full and key is new. */
static bool model_set(const char *key, void *value) {
    model_entry *e = model_find(key);
    if (e != NULL) {
        e->value = value;
        return true;
    }
    int i;
    if (free_list >= 0) {
        i = free_list;
        free_list = model[i].next;
    } else if (model_top < MODEL_MAX) {
        i = model_top++;
    } else {
        return false;
    }
    uint32_t h = model_hash(key);
    snprintf(model[i].key, sizeof model[i].key, "%s", key);
    model[i].value = value;
    model[i].live = true;
    model[i].visits = 0;
    model[i].next = buckets[h];
    buckets[h] = i;
    model_count++;
    model_key_bytes += strlen(key) + 1;
    return true;
}

static void model_remove(const char *key) {
    int *link = &buckets[model_hash(key)];
    for (int i = *link; i >= 0; link = &model[i].next, i = *link) {
        if (strcmp(model[i].key, key) != 0) continue;
        *link = model[i].next;
        model[i].live = false;
        model[i].next = free_list;
        free_list = i;
        model_count--;
        model_key_bytes -= strlen(key) + 1;
        return;
    }
}

/* --- The map's key --- */

/* The first map's key, and the caller's key of the map now, when it is of
 * ld_hashmap_create_keyed. */
static const uint8_t first_key[16] = { 0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15 };
static bool keyed_by_caller;
static uint8_t caller_key[16];

/* The keys the maps of ld_hashmap_create took in this input: each must
 * differ from those before it. A key is 128 random bits, so two alike
 * would be a key that is not random, or one used twice. */
#define MAX_RANDOM_KEYS (MAX_OPS + 1)
static uint8_t random_keys[MAX_RANDOM_KEYS][16];
static size_t random_key_count;
static bool random_key_seen;   /* the map now, of ld_hashmap_create, took its key and it was checked */

static void check_key(const ld_hashmap *map, const char *after) {
    if (keyed_by_caller) {
        if (!map->keyed || memcmp(map->hash_key, caller_key, 16) != 0)
            fuzz_fail(TARGET, "after %s: a map of ld_hashmap_create_keyed does not hold the caller's key", after);
        return;
    }
    if (!map->keyed || random_key_seen) return;
    for (size_t i = 0; i < random_key_count; i++)
        if (memcmp(random_keys[i], map->hash_key, 16) == 0)
            fuzz_fail(TARGET, "after %s: a map of ld_hashmap_create took the key of map %zu of its kind before it", after, i);
    if (random_key_count < MAX_RANDOM_KEYS) memcpy(random_keys[random_key_count++], map->hash_key, 16);
    random_key_seen = true;
}

static ld_limits take_limits(fuzz_input *in);

/* A new map of the kind the input says, after a DESTROY, with no limits,
 * by the plain function of that kind; or, with_limits, by its _with
 * function and the limits the input gives after the kind. */
static ld_hashmap new_map(fuzz_input *in, bool with_limits) {
    keyed_by_caller = fuzz_take_u8(in) & 1;
    random_key_seen = false;
    if (keyed_by_caller) {
        size_t got;
        const uint8_t *bytes = fuzz_take_bytes(in, 16, &got);
        memset(caller_key, 0, sizeof caller_key);
        memcpy(caller_key, bytes, got);
    }
    if (!with_limits) {
        model_max_count = model_max_bytes = LD_NO_LIMIT;
        return keyed_by_caller ? ld_hashmap_create_keyed(caller_key) : ld_hashmap_create();
    }
    ld_limits limits = take_limits(in);
    model_max_count = limits.max_count;
    model_max_bytes = limits.max_bytes;
    return keyed_by_caller ? ld_hashmap_create_keyed_with(caller_key, lc_allocator_heap(), limits)
                           : ld_hashmap_create_with(lc_allocator_heap(), limits);
}

/* --- The map's table --- */

/* The map's invariants, which its own checker reads, and stops the
 * program, so lc_panic_at above, with the invariant that broke; then its
 * key, as the model knows it. */
static void check_table(const ld_hashmap *map, const char *after) {
    ld_hashmap_check(map);
    check_key(map, after);
}

/* The count is the model's, and no pass is left going on; and the
 * limits, the bytes of the keys' copies and the capacity are the
 * model's. */
static void check_count(const ld_hashmap *map, const char *after) {
    if (ld_hashmap_count(map) != model_count)
        fuzz_fail(TARGET, "after %s: ld_hashmap_count is %zu, the model holds %zu", after, ld_hashmap_count(map), model_count);
    if (map->max_count != model_max_count || map->max_bytes != model_max_bytes)
        fuzz_fail(TARGET, "after %s: the limits are %zu entries and %zu bytes, not %zu and %zu", after, map->max_count,
                  map->max_bytes, model_max_count, model_max_bytes);
    if (map->key_bytes != model_key_bytes)
        fuzz_fail(TARGET, "after %s: the map counts %zu bytes of keys' copies, not %zu", after, map->key_bytes,
                  model_key_bytes);
    if (map->capacity != model_capacity)
        fuzz_fail(TARGET, "after %s: the table has %zu slots, not %zu", after, map->capacity, model_capacity);
    if (map->passes != 0 || map->pass_slot != SIZE_MAX)
        fuzz_fail(TARGET, "after %s: %zu passes left going on, at slot %zu", after, map->passes, map->pass_slot);
}

/* Every key of the model, found with its value. */
static void check_contents(const ld_hashmap *map, const char *after) {
    for (int i = 0; i < model_top; i++) {
        if (!model[i].live) continue;
        void *value = (void *)1;
        if (!ld_hashmap_contains(map, model[i].key) || !ld_hashmap_find(map, model[i].key, &value) ||
            value != model[i].value)
            fuzz_fail(TARGET, "after %s: key \"%s\" is not found with its value", after, model[i].key);
    }
}

/* Set key, which the model holds, to value in the map: an overwrite. It
 * must succeed, call the heap not once, and leave the table, the count
 * and the generation as they were. */
static void overwrite(ld_hashmap *map, const char *key, void *value, const char *where) {
    const ld_hashmap_entry *entries = map->entries;
    size_t capacity = map->capacity, count = map->count;
    uint64_t generation = map->generation;
    mallocs = frees = 0;
    lc_result r = ld_hashmap_set(map, key, value);
    size_t allocated = mallocs, freed = frees;
    if (lc_is_err(r))
        fuzz_fail(TARGET, "%s: ld_hashmap_set of \"%s\", which the map holds, failed with %d", where, key, (int)r.error);
    if (allocated != 0 || freed != 0)
        fuzz_fail(TARGET, "%s: ld_hashmap_set of \"%s\", which the map holds, made %zu allocations and %zu frees",
                  where, key, allocated, freed);
    if (map->entries != entries || map->capacity != capacity)
        fuzz_fail(TARGET, "%s: ld_hashmap_set of \"%s\", which the map holds, moved the table of %zu slots to %zu",
                  where, key, capacity, map->capacity);
    if (map->count != count || map->generation != generation)
        fuzz_fail(TARGET, "%s: ld_hashmap_set of \"%s\", which the map holds, moved the count from %zu to %zu, "
                  "or the generation", where, key, count, map->count);
}

/* The slots of the table a set of a new key leaves the map: 16 for one
 * with none, twice as many when one more entry would fill more than 3/4
 * of them, or as many. */
static size_t capacity_after_a_new_key(void) {
    if (model_capacity == 0) return 16;
    return model_count + 1 > model_capacity / 4 * 3 ? model_capacity * 2 : model_capacity;
}

/* What a set of key, which the model lacks, must give by the limits,
 * before it allocates: LC_ERR_INVAL for a limit of 0; LC_ERR_NOSPC for
 * max_count entries held, or for more bytes than max_bytes, of the table
 * it will have, the keys' copies and key's, a sum that saturates at
 * SIZE_MAX and so passes LD_NO_LIMIT only; or 0. */
static int32_t limit_refusal(const char *key) {
    if (model_max_count == 0 || model_max_bytes == 0) return LC_ERR_INVAL;
    if (model_count >= model_max_count) return LC_ERR_NOSPC;
    size_t bytes;
    if (__builtin_add_overflow(model_key_bytes, strlen(key) + 1, &bytes) ||
        __builtin_add_overflow(bytes, capacity_after_a_new_key() * sizeof(ld_hashmap_entry), &bytes))
        bytes = SIZE_MAX;
    return bytes > model_max_bytes ? LC_ERR_NOSPC : 0;
}

/* A set of key, which the model lacks, that the limits refuse with
 * error: it must give it, with no heap call, and the map as it was. */
static void refused_set(ld_hashmap *map, const char *key, void *value, int32_t error, const char *where) {
    const ld_hashmap_entry *entries = map->entries;
    size_t capacity = map->capacity, count = map->count, key_bytes = map->key_bytes;
    uint64_t generation = map->generation;
    bool keyed = map->keyed;
    uint8_t hash_key[16];
    memcpy(hash_key, map->hash_key, 16);
    heap_count_from();
    lc_result r = ld_hashmap_set(map, key, value);
    if (r.error != error || heap_calls() != 0)
        fuzz_fail(TARGET, "%s: ld_hashmap_set of \"%s\", past the limits of %zu entries and %zu bytes, with %zu "
                  "entries in %zu slots and %zu bytes of keys, gave %d with %zu heap calls, not %d with none", where,
                  key, model_max_count, model_max_bytes, model_count, model_capacity, model_key_bytes, (int)r.error,
                  heap_calls(), (int)error);
    if (map->entries != entries || map->capacity != capacity || map->count != count || map->key_bytes != key_bytes ||
        map->generation != generation || map->keyed != keyed || memcmp(map->hash_key, hash_key, 16) != 0)
        fuzz_fail(TARGET, "%s: ld_hashmap_set of \"%s\", refused by a limit, did not leave the map as it was", where,
                  key);
}

/* key, which the model lacks, set in the map: the model holds it too, in
 * the table the set leaves. */
static void model_add(const char *key, void *value) {
    size_t capacity = capacity_after_a_new_key();
    if (model_set(key, value)) model_capacity = capacity;
}

/* SET's and FILL's set of key to value, in the model and the map. */
static void set_key(ld_hashmap *map, const char *key, void *value, const char *where) {
    if (model_find(key) != NULL) {
        overwrite(map, key, value, where);
        model_set(key, value);
        return;
    }
    if (model_count >= MODEL_MAX) return;   /* the model is full */
    int32_t refusal = limit_refusal(key);
    if (refusal != 0) {
        refused_set(map, key, value, refusal, where);
        return;
    }
    if (lc_is_err(ld_hashmap_set(map, key, value))) fuzz_fail(TARGET, "%s: ld_hashmap_set of \"%s\" failed", where, key);
    model_add(key, value);
}

/* --- Keys --- */

/* A key of the input, in a block of malloc's of its exact size, which the
 * caller frees after the call: one of "k0" to "k255", or up to MAX_KEY
 * bytes of the input with no NUL, as a C string. */
static char *take_key(fuzz_input *in) {
    char text[MAX_KEY + 8];
    uint8_t spec = fuzz_take_u8(in);
    if (spec & 1) {
        snprintf(text, sizeof text, "k%u", (unsigned)fuzz_take_u8(in));
    } else {
        size_t got;
        const uint8_t *bytes = fuzz_take_bytes(in, (spec >> 1) % (MAX_KEY + 1), &got);
        size_t n = 0;
        for (size_t i = 0; i < got; i++)
            if (bytes[i] != 0) text[n++] = (char)bytes[i];
        text[n] = '\0';
    }
    char *key = strdup(text);
    if (key == NULL) abort();
    return key;
}

static uintptr_t next_value = 1;

/* A value: a new non-NULL pointer, or NULL when the input says so; and,
 * in *refuse, which allocation of the set the heap refuses: 1 or 2 for a
 * byte from 0xF8 up, else 0, none. */
static void *take_value(fuzz_input *in, unsigned *refuse) {
    uint8_t byte = fuzz_take_u8(in);
    *refuse = byte >= 0xF8 ? 1 + ((byte >> 1) & 1) : 0;
    if (byte % 8 == 0) return NULL;
    return (void *)(next_value++ * 16);
}

/* SET's set of key to value, with the heap refusing its allocation of
 * number refuse, 1 or 2. An overwrite allocates nothing, so never meets
 * it. A set of a new key allocates its copy first, then a table when it
 * grows, then, when it passes a bound, the table of its rekey: refused
 * one of the first two, it fails with LC_ERR_NOMEM and the map as it was,
 * table, count, generation and key, with each block it allocated freed;
 * refused the rekey's, the map skips the rekey, and the set succeeds. */
static void set_refused(ld_hashmap *map, const char *key, void *value, unsigned refuse) {
    if (model_find(key) != NULL) {
        heap_fail_after(refuse - 1);
        overwrite(map, key, value, "SET");
        model_set(key, value);
        if (!heap.fail_armed) fuzz_fail(TARGET, "SET: an overwrite of \"%s\" met the heap's refusal", key);
        heap.fail_armed = false;
        return;
    }
    if (model_count >= MODEL_MAX) return;   /* as set_key: the model is full */
    int32_t refusal = limit_refusal(key);
    if (refusal != 0) {   /* before any allocation, so the heap's refusal is not met */
        refused_set(map, key, value, refusal, "SET");
        return;
    }
    ld_hashmap_entry *entries = map->entries;
    size_t capacity = map->capacity, count = map->count, skipped = map->rekeys_skipped;
    uint64_t generation = map->generation;
    bool keyed = map->keyed;
    uint8_t hash_key[16];
    memcpy(hash_key, map->hash_key, 16);
    heap_count_from();
    heap_fail_after(refuse - 1);
    lc_result r = ld_hashmap_set(map, key, value);
    bool met = heap.refused != 0;
    heap.fail_armed = false;
    if (lc_is_err(r)) {
        if (r.error != LC_ERR_NOMEM || !met)
            fuzz_fail(TARGET, "SET: ld_hashmap_set of \"%s\" failed with %d, %s the heap's refusal of allocation %u",
                      key, (int)r.error, met ? "having met" : "without meeting", refuse);
        if (map->entries != entries || map->capacity != capacity || map->count != count ||
            map->generation != generation || map->keyed != keyed || memcmp(map->hash_key, hash_key, 16) != 0)
            fuzz_fail(TARGET, "SET: ld_hashmap_set of \"%s\" failed, and did not leave the map as it was", key);
        if (ld_hashmap_contains(map, key))
            fuzz_fail(TARGET, "SET: ld_hashmap_set of \"%s\" failed, and the map holds it", key);
        if (heap.allocates - heap.refused != heap.frees)
            fuzz_fail(TARGET, "SET: ld_hashmap_set of \"%s\" failed, having allocated %zu blocks and freed %zu",
                      key, heap.allocates - heap.refused, heap.frees);
        return;
    }
    if (refuse == 1 || (met && map->rekeys_skipped != skipped + 1))
        fuzz_fail(TARGET, "SET: ld_hashmap_set of \"%s\", whose allocation %u the heap refused, succeeded%s", key,
                  refuse, refuse == 1 ? ", with no copy of the key" : " but for a rekey's table, and skipped no rekey");
    model_add(key, value);
}

/* --- Passes --- */

typedef struct {
    ld_hashmap *map;
    size_t given;
    size_t stop_after;     /* ITERATE: stop after as many keys; 0: never */
    uint64_t remove_mask;  /* ITERATE_REMOVE, REMOVE_IF: remove the nth key given when bit n % 64 is set */
    bool removing;         /* ITERATE_REMOVE: by ld_hashmap_remove, inside the pass */
    size_t chosen;         /* REMOVE_IF: the keys the predicate said to remove */
} pass;

/* Check a key a pass gave: in the model with its value, and found in the
 * map with it, as a read inside the pass. Count it, and give its entry. */
static model_entry *given(pass *p, const char *what, const char *key, void *value) {
    model_entry *e = model_find(key);
    if (e == NULL)
        fuzz_fail(TARGET, "%s gave key \"%s\", which the map should not hold", what, key);
    if (e->value != value)
        fuzz_fail(TARGET, "%s gave key \"%s\" with value %p, not %p", what, key, value, e->value);
    void *found = (void *)1;
    if (!ld_hashmap_contains(p->map, key) || !ld_hashmap_find(p->map, key, &found) || found != value)
        fuzz_fail(TARGET, "inside %s, key \"%s\" is not found with its value", what, key);
    e->visits++;
    p->given++;
    return e;
}

/* The new values set inside the passes of this input. */
static size_t pass_sets;

/* Inside a pass, give the key of e, which the model holds, a new value,
 * every eighth one NULL: an overwrite, by a copy of the key in a block of
 * malloc's, which the map must not keep. */
static void set_inside(pass *p, model_entry *e, const char *what) {
    if (pass_sets >= MAX_PASS_SETS) return;
    pass_sets++;
    void *value = pass_sets % 8 == 0 ? NULL : (void *)(next_value++ * 16);
    char *copy = strdup(e->key);
    if (copy == NULL) abort();
    overwrite(p->map, copy, value, what);
    free(copy);
    e->value = value;
}

/* Inside a pass, give the nth key given, of entry e, a new value, and one
 * other key the model holds, which the pass may have given or not. */
static void set_two_inside(pass *p, model_entry *e, size_t n, const char *what) {
    set_inside(p, e, what);
    if (model_top == 0) return;
    model_entry *other = &model[(n * 7 + 3) % (size_t)model_top];
    if (other->live) set_inside(p, other, what);
}

static bool visit(const char *key, void *value, void *user_data) {
    pass *p = user_data;
    model_entry *e = given(p, "ld_hashmap_iterate", key, value);
    size_t n = p->given - 1;
    if (p->removing && (p->remove_mask >> (n % 64) & 1)) {
        /* Remove the key given, by a copy of it, as the map frees its own;
         * then again, which finds nothing and changes nothing. */
        char copy[MAX_KEY + 8];
        snprintf(copy, sizeof copy, "%s", key);
        void *removed = (void *)1;
        if (!ld_hashmap_remove(p->map, copy, &removed) || removed != e->value)
            fuzz_fail(TARGET, "ld_hashmap_remove of \"%s\" inside ld_hashmap_iterate gave %p, not %p", copy, removed, e->value);
        if (ld_hashmap_remove(p->map, copy, &removed) || removed != NULL)
            fuzz_fail(TARGET, "ld_hashmap_remove of \"%s\" again, inside ld_hashmap_iterate, did not give false and NULL", copy);
        model_remove(copy);
        if (ld_hashmap_count(p->map) != model_count)
            fuzz_fail(TARGET, "inside ld_hashmap_iterate, after removing \"%s\", ld_hashmap_count is %zu, the model holds %zu",
                      copy, ld_hashmap_count(p->map), model_count);
    } else if (p->removing) {
        set_two_inside(p, e, n, "inside ld_hashmap_iterate");
    }
    return p->stop_after == 0 || p->given < p->stop_after;
}

static bool choose(const char *key, void *value, void *context) {
    pass *p = context;
    model_entry *e = given(p, "ld_hashmap_remove_if", key, value);
    size_t n = p->given - 1;
    if (!(p->remove_mask >> (n % 64) & 1)) {
        set_two_inside(p, e, n, "inside ld_hashmap_remove_if");
        return false;
    }
    model_remove(key);     /* the map removes it once this returns */
    p->chosen++;
    return true;
}

/* A pass of ITERATE, ITERATE_REMOVE or REMOVE_IF: what a whole pass must
 * give is every key live at its start, once. */
static void run_pass(fuzz_input *in, ld_hashmap *map, enum kind kind) {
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

    const char *what = "ld_hashmap_iterate";
    if (kind == MAP_REMOVE_IF) {
        what = "ld_hashmap_remove_if";
        size_t removed = ld_hashmap_remove_if(map, choose, &p);
        if (removed != p.chosen)
            fuzz_fail(TARGET, "ld_hashmap_remove_if gave %zu, its predicate chose %zu", removed, p.chosen);
    } else {
        ld_hashmap_iterate(map, visit, &p);
    }

    size_t want = p.stop_after != 0 && p.stop_after < count_before ? p.stop_after : count_before;
    if (p.given != want)
        fuzz_fail(TARGET, "%s gave %zu keys of %zu, stopping after %zu", what, p.given, count_before, p.stop_after);
    for (int i = 0; i < top; i++) {
        if (!live_before[i]) continue;
        if (model[i].visits > 1 || (want == count_before && model[i].visits != 1))
            fuzz_fail(TARGET, "%s gave key \"%s\" %" PRIu32 " times", what, model[i].key, model[i].visits);
    }
}

/* --- Cursors --- */

/* What this input's cursors have paid: for each call of ld_hashmap_next
 * and of ld_hashmap_stop, the entries the map held, each of which the
 * checker of LD_PARANOID reads as the call returns. At most
 * MAX_CURSOR_WORK. */
static size_t cursor_work;

/* Times the pass inside a cursor's pass gave each entry. */
static uint32_t inner_visits[MODEL_MAX];

/* A whole cursor's pass inside the one going on, which changes nothing:
 * it gives every key the model holds once, with its value, and ends. */
static void inner_pass(ld_hashmap *map) {
    for (int i = 0; i < model_top; i++) inner_visits[i] = 0;
    ld_hashmap_cursor cursor = {};
    const char *key;
    void *value;
    size_t given = 0;
    while (ld_hashmap_next(map, &cursor, &key, &value)) {
        model_entry *e = model_find(key);
        if (e == NULL || e->value != value)
            fuzz_fail(TARGET, "a cursor's pass inside another gave key \"%s\" with value %p, which the model %s", key,
                      value, e == NULL ? "does not hold" : "holds with another");
        inner_visits[e - model]++;
        given++;
    }
    if (given != model_count)
        fuzz_fail(TARGET, "a cursor's pass inside another gave %zu keys, not %zu", given, model_count);
    for (int i = 0; i < model_top; i++)
        if (model[i].live && inner_visits[i] != 1)
            fuzz_fail(TARGET, "a cursor's pass inside another gave key \"%s\" %" PRIu32 " times", model[i].key,
                      inner_visits[i]);
    if (map->passes != 1)
        fuzz_fail(TARGET, "a cursor's pass inside another left %zu passes going on, not the outer one", map->passes);
}

/* NEXT: a cursor's pass, as the comment at the top says. */
static void cursor_pass(fuzz_input *in, ld_hashmap *map) {
    pass p = { .map = map, .removing = true };
    p.stop_after = fuzz_take_u8(in);
    p.remove_mask = fuzz_take_u64(in);
    static bool live_before[MODEL_MAX];
    size_t count_before = model_count;
    if (count_before != 0) {
        /* The calls the input can pay for, each at most count_before
         * entries: one for each key the pass gives, and three more, the
         * one that ends the pass, the ld_hashmap_next after its end and
         * the ld_hashmap_stop after that. */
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
    ld_hashmap_cursor cursor = {};
    const char *key;
    void *value;
    while (ld_hashmap_next(map, &cursor, &key, &value)) {
        if (map->passes != 1) fuzz_fail(TARGET, "ld_hashmap_next's pass is not the one going on: %zu", map->passes);
        model_entry *e = given(&p, "ld_hashmap_next", key, value);
        size_t n = p.given - 1;
        if (p.remove_mask >> (n % 64) & 1) {
            char copy[MAX_KEY + 8];
            snprintf(copy, sizeof copy, "%s", key);
            void *removed = (void *)1;
            if (!ld_hashmap_remove(map, copy, &removed) || removed != e->value)
                fuzz_fail(TARGET, "ld_hashmap_remove of \"%s\", which ld_hashmap_next gave last, gave %p, not %p", copy,
                          removed, e->value);
            if (ld_hashmap_remove(map, copy, &removed) || removed != NULL)
                fuzz_fail(TARGET, "ld_hashmap_remove of \"%s\" again, in a cursor's pass, did not give false and NULL", copy);
            model_remove(copy);
        } else if (n % 4 == 3) {
            /* A call for each key and the one that ends the pass, if the
             * input can pay for them all. */
            size_t cost = (model_count + 1) * model_count;
            if (cost <= MAX_CURSOR_WORK - cursor_work) {
                cursor_work += cost;
                inner_pass(map);
            }
        } else {
            set_two_inside(&p, e, n, "inside a cursor's pass");
        }
        if (p.stop_after != 0 && p.given >= p.stop_after) {
            ld_hashmap_stop(map, &cursor);
            break;
        }
    }
    key = "";
    value = (void *)1;
    if (ld_hashmap_next(map, &cursor, &key, &value) || key != NULL || value != NULL)
        fuzz_fail(TARGET, "ld_hashmap_next after its pass ended did not give false, with a NULL key and value");
    ld_hashmap_stop(map, &cursor);   /* of a cursor that is over: nothing */

    size_t want = p.stop_after != 0 && p.stop_after < count_before ? p.stop_after : count_before;
    if (p.given != want)
        fuzz_fail(TARGET, "ld_hashmap_next gave %zu keys of %zu, stopping after %zu", p.given, count_before, p.stop_after);
    for (int i = 0; i < top; i++) {
        if (!live_before[i]) continue;
        if (model[i].visits > 1 || (want == count_before && model[i].visits != 1))
            fuzz_fail(TARGET, "ld_hashmap_next gave key \"%s\" %" PRIu32 " times", model[i].key, model[i].visits);
    }
}

/* --- SHRINK --- */

/* The table a shrink gives count entries: none for none, else the
 * smallest power of two of at least 16 whose 3/4 holds them. */
static size_t fitted_capacity(size_t count) {
    if (count == 0) return 0;
    size_t c = 16;
    while (count > c / 4 * 3) c *= 2;
    return c;
}

static void shrink(fuzz_input *in, ld_hashmap *map) {
    uint8_t byte = fuzz_take_u8(in);
    unsigned refuse = byte >= 0xC0 ? 1 + (byte & 1) : 0;
    const ld_hashmap_entry *entries = map->entries;
    size_t capacity = map->capacity, fitted = fitted_capacity(model_count);
    uint64_t generation = map->generation;
    bool keyed = map->keyed;
    uint8_t hash_key[16];
    memcpy(hash_key, map->hash_key, 16);
    heap_count_from();
    if (refuse != 0) heap_fail_after(refuse - 1);
    lc_result r = ld_hashmap_shrink(map);
    bool met = heap.refused != 0;
    heap.fail_armed = false;
    if (fitted >= capacity) {
        if (lc_is_err(r) || heap_calls() != 0 || map->entries != entries || map->generation != generation)
            fuzz_fail(TARGET, "SHRINK: ld_hashmap_shrink of a table of %zu slots, with %zu entries, gave %d with %zu "
                      "heap calls, and changed the map", capacity, model_count, (int)r.error, heap_calls());
        return;
    }
    if (fitted == 0) {
        if (lc_is_err(r) || heap.allocates != 0 || heap.frees != 1 || map->entries != NULL || map->capacity != 0 ||
            map->keyed != keyed || memcmp(map->hash_key, hash_key, 16) != 0 || map->generation == generation)
            fuzz_fail(TARGET, "SHRINK: ld_hashmap_shrink of no entries gave %d with %zu allocations and %zu frees, "
                      "and did not leave the map with no table, its key and a new generation", (int)r.error,
                      heap.allocates, heap.frees);
        model_capacity = 0;
        return;
    }
    if (heap.allocates - heap.refused != heap.frees)
        fuzz_fail(TARGET, "SHRINK: ld_hashmap_shrink allocated %zu blocks and freed %zu", heap.allocates - heap.refused,
                  heap.frees);
    if (lc_is_err(r)) {
        if (r.error != LC_ERR_NOMEM || !met || refuse != 1)
            fuzz_fail(TARGET, "SHRINK: ld_hashmap_shrink failed with %d, %s the heap's refusal of allocation %u",
                      (int)r.error, met ? "having met" : "without meeting", refuse);
        if (map->entries != entries || map->capacity != capacity || map->generation != generation ||
            map->keyed != keyed || memcmp(map->hash_key, hash_key, 16) != 0)
            fuzz_fail(TARGET, "SHRINK: ld_hashmap_shrink failed, and did not leave the map as it was");
        return;
    }
    if (met && (refuse == 1 || map->rekeys_skipped != 1))
        fuzz_fail(TARGET, "SHRINK: ld_hashmap_shrink, whose allocation %u the heap refused, succeeded%s", refuse,
                  refuse == 1 ? ", with no table" : " but for a rekey's table, and skipped no rekey");
    if (map->capacity != fitted || map->generation == generation)
        fuzz_fail(TARGET, "SHRINK: ld_hashmap_shrink of %zu entries from %zu slots gave %zu slots, not %zu, the "
                  "generation %s", model_count, capacity, map->capacity, fitted,
                  map->generation == generation ? "not moved" : "moved");
    model_capacity = fitted;
}

/* --- LIMITS and CREATE_WITH --- */

static size_t near(size_t at, uint32_t v) {
    return at >= 2 ? at - 2 + v % 5 : v % 3;
}

/* Limits: a byte, whose low 3 bits pick max_count and next 3 max_bytes,
 * then a u32. max_count is 0, a few, about the count, up to 511, just
 * below LD_NO_LIMIT, or LD_NO_LIMIT; max_bytes 0, up to about two tables
 * of 16 slots, about what the map holds, up to 4 KiB past it, a few KiB,
 * just below LD_NO_LIMIT, or LD_NO_LIMIT. */
static ld_limits take_limits(fuzz_input *in) {
    uint8_t mode = fuzz_take_u8(in);
    uint32_t v = fuzz_take_u32(in);
    size_t held = model_capacity * sizeof(ld_hashmap_entry) + model_key_bytes;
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

static void set_limits(fuzz_input *in, ld_hashmap *map) {
    ld_limits l = take_limits(in);
    uint64_t generation = map->generation;
    heap_count_from();
    lc_result r = ld_hashmap_set_limits(map, l);
    int32_t want = 0;
    if (l.max_count == 0 || l.max_bytes == 0) want = LC_ERR_INVAL;
    else if (model_count > l.max_count || model_capacity * sizeof(ld_hashmap_entry) + model_key_bytes > l.max_bytes)
        want = LC_ERR_NOSPC;
    if (r.error != want || heap_calls() != 0 || map->generation != generation)
        fuzz_fail(TARGET, "ld_hashmap_set_limits of %zu entries and %zu bytes, with %zu entries in %zu slots and %zu "
                  "bytes of keys, gave %d with %zu heap calls, not %d with none, or moved the generation", l.max_count,
                  l.max_bytes, model_count, model_capacity, model_key_bytes, (int)r.error, heap_calls(), (int)want);
    if (want == 0) {
        model_max_count = l.max_count;
        model_max_bytes = l.max_bytes;
    }
}

/* --- CLEAR --- */

/* What CLEAR's value_free was given: each value of a SET or a FILL is
 * the number of the set times 16, so it marks that number. */
static ld_hashmap *clearing;
static size_t freed_count, freed_null, clear_count_before;
static bool value_freed[VALUE_MAX];

static void record_freed(void *value) {
    if (ld_hashmap_count(clearing) != clear_count_before)
        fuzz_fail(TARGET, "inside ld_hashmap_clear, value_free sees %zu entries, not %zu",
                  ld_hashmap_count(clearing), clear_count_before);
    freed_count++;
    if (value == NULL) {
        freed_null++;
        return;
    }
    uintptr_t n = (uintptr_t)value / 16;
    if (n == 0 || n >= VALUE_MAX || (uintptr_t)value % 16 != 0)
        fuzz_fail(TARGET, "ld_hashmap_clear gave value_free %p, which no set gave", value);
    if (value_freed[n])
        fuzz_fail(TARGET, "ld_hashmap_clear gave value_free %p twice", value);
    value_freed[n] = true;
}

static void clear(fuzz_input *in, ld_hashmap *map) {
    bool with_value_free = fuzz_take_u8(in) & 1;
    ld_hashmap_entry *entries = map->entries;
    size_t capacity = map->capacity;
    bool keyed = map->keyed;
    uint8_t key[16];
    memcpy(key, map->hash_key, 16);
    clearing = map;
    freed_count = freed_null = 0;
    clear_count_before = model_count;

    ld_hashmap_clear(map, with_value_free ? record_freed : NULL);

    if (map->entries != entries || map->capacity != capacity || map->keyed != keyed || memcmp(map->hash_key, key, 16) != 0)
        fuzz_fail(TARGET, "ld_hashmap_clear did not keep the table and the key");
    if (with_value_free) {
        size_t null_values = 0;
        for (int i = 0; i < model_top; i++) {
            if (!model[i].live) continue;
            if (model[i].value == NULL) {
                null_values++;
                continue;
            }
            uintptr_t n = (uintptr_t)model[i].value / 16;
            if (!value_freed[n])
                fuzz_fail(TARGET, "ld_hashmap_clear did not give value_free the value %p of \"%s\"", model[i].value, model[i].key);
            value_freed[n] = false;
        }
        if (freed_count != model_count || freed_null != null_values)
            fuzz_fail(TARGET, "ld_hashmap_clear called value_free %zu times, %zu with NULL, for %zu entries, %zu of them NULL",
                      freed_count, freed_null, model_count, null_values);
    }
    model_clear();
}

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size) {
    static bool hooked;
    if (!hooked) {
        if (__sanitizer_install_malloc_and_free_hooks(count_malloc, count_free) == 0)
            fuzz_fail(TARGET, "ASan took no more hooks to count the heap's calls");
        hooked = true;
    }
    fuzz_input in = fuzz_input_of(data, size);
    operation = "the start";
    model_clear();
    next_value = 1;
    pass_sets = 0;
    cursor_work = 0;
    random_key_count = 0;
    random_key_seen = false;
    keyed_by_caller = true;
    memcpy(caller_key, first_key, sizeof caller_key);
    model_max_count = model_max_bytes = LD_NO_LIMIT;
    model_capacity = 0;
    ld_hashmap map = ld_hashmap_create_keyed(first_key);
    int fills = 0;
    static const char *const names[MAP_KINDS] = {
        "SET", "FIND", "CONTAINS", "REMOVE", "ITERATE", "ITERATE_REMOVE", "FILL", "DESTROY",
        "REMOVE_IF", "CLEAR", "NEXT", "SHRINK", "LIMITS", "CREATE_WITH",
    };

    for (size_t op = 0; op < MAX_OPS && !fuzz_is_done(&in); op++) {
        enum kind kind = (enum kind)(fuzz_take_u8(&in) % MAP_KINDS);
        operation = names[kind];
        switch (kind) {
        case MAP_SET: {
            char *key = take_key(&in);
            unsigned refuse;
            void *value = take_value(&in, &refuse);
            if (refuse != 0) set_refused(&map, key, value, refuse);
            else set_key(&map, key, value, "SET");
            free(key);
            break;
        }
        case MAP_FIND: {
            char *key = take_key(&in);
            model_entry *e = model_find(key);
            void *found = (void *)1;
            bool held = ld_hashmap_find(&map, key, &found);
            if (held != (e != NULL) || found != (e ? e->value : NULL))
                fuzz_fail(TARGET, "ld_hashmap_find of \"%s\" gave %d and %p, not %d and %p", key, held, found,
                          e != NULL, e ? e->value : NULL);
            free(key);
            break;
        }
        case MAP_CONTAINS: {
            char *key = take_key(&in);
            bool want = model_find(key) != NULL;
            if (ld_hashmap_contains(&map, key) != want)
                fuzz_fail(TARGET, "ld_hashmap_contains of \"%s\" is %d", key, !want);
            free(key);
            break;
        }
        case MAP_REMOVE: {
            char *key = take_key(&in);
            model_entry *e = model_find(key);
            void *want = e ? e->value : NULL;
            void *got = (void *)1;
            bool odd = strlen(key) % 2 != 0;
            bool removed = ld_hashmap_remove(&map, key, odd ? NULL : &got);
            if (removed != (e != NULL) || (!odd && got != want))
                fuzz_fail(TARGET, "ld_hashmap_remove of \"%s\" gave %d and %p, not %d and %p", key, removed,
                          odd ? want : got, e != NULL, want);
            model_remove(key);
            free(key);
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
                char text[16];
                snprintf(text, sizeof text, "f%u", base + i);
                char *key = strdup(text);
                if (key == NULL) abort();
                void *value = (void *)(next_value++ * 16);
                set_key(&map, key, value, "FILL");
                free(key);
            }
            break;
        }
        case MAP_DESTROY:
        case MAP_CREATE_WITH: {
            ld_hashmap_destroy(&map);
            if (map.entries != NULL || map.capacity != 0 || map.count != 0 || map.key_bytes != 0)
                fuzz_fail(TARGET, "ld_hashmap_destroy left capacity %zu, count %zu, %zu bytes of keys", map.capacity,
                          map.count, map.key_bytes);
            static const uint8_t zeros[16];
            if (map.keyed || memcmp(map.hash_key, zeros, 16) != 0)
                fuzz_fail(TARGET, "ld_hashmap_destroy left the map's key");
            if (map.max_count != model_max_count || map.max_bytes != model_max_bytes)
                fuzz_fail(TARGET, "ld_hashmap_destroy did not keep the limits");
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
        case MAP_KINDS:
            break;
        }
        check_count(&map, names[kind]);
        /* The table changes only in these, and a check costs a pass over it. */
        if (kind == MAP_SET || kind == MAP_REMOVE || kind == MAP_ITERATE_REMOVE || kind == MAP_FILL ||
            kind == MAP_DESTROY || kind == MAP_REMOVE_IF || kind == MAP_CLEAR || kind == MAP_NEXT ||
            kind == MAP_SHRINK || kind == MAP_LIMITS || kind == MAP_CREATE_WITH)
            check_table(&map, names[kind]);
    }
    operation = "the end";
    check_contents(&map, "the last operation");
    ld_hashmap_destroy(&map);
    return 0;
}
