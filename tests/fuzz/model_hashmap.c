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
 *                   were (overwrite)
 *   GET, CONTAINS   ld_hashmap_get, ld_hashmap_find and
 *                   ld_hashmap_contains: the model's value, with true; or
 *                   NULL, false and false for a key it lacks
 *   REMOVE          ld_hashmap_remove: true and the value removed, or
 *                   false and NULL; for a key of odd length, with no
 *                   pointer for the value
 *   ITERATE         ld_hashmap_iterate, whose function stops it after as
 *                   many entries as the input says, or none: each key it
 *                   is given is in the model with its value, and is given
 *                   once, and a whole pass gives every key; inside the
 *                   pass, ld_hashmap_get and ld_hashmap_find of the key
 *                   give its value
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
 *   DESTROY         ld_hashmap_destroy, then a new map of either kind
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
 * after each that can change the table, the table must keep its
 * invariants (check_table): a capacity of 0 with no entries, or
 * a power of two of at least 16, filled to at most 75%; as many occupied
 * slots as the count; each entry's cached hash SipHash-1-3 of its string
 * under the map's key, and its length its string's length; and no entry
 * further from the slot its hash picks than one more than the entry
 * before it, which a probe's early stop needs. Its key
 * too: a map with a table has one; a map of ld_hashmap_create_keyed keeps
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
 * Known defects of lightdata it allows, by their ids, so the item that
 * fixes one deletes its allowance: none.
 *
 * Input, read with tests/fuzz/fuzz.h: operations until the input ends,
 * each a byte whose value modulo MAP_KINDS is its kind, then its
 * arguments, as the functions below read them: DESTROY's a byte, odd for
 * a map of ld_hashmap_create_keyed, then the 16 bytes of its key, zeros
 * past the input's end, and even for one of ld_hashmap_create; CLEAR's a
 * byte, odd for a value_free and even for none. tests/fuzz/seeds.sh
 * writes inputs of this form.
 */
#define _GNU_SOURCE
#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <sanitizer/allocator_interface.h>

#include <lightc/assert.h>
#include <lightdata/hashmap.h>

#include "../../src/internal.h"
#include "fuzz.h"

#define TARGET "model_hashmap"

/* The map stops the program with lc_panic when a pass's function changes
 * the map as the pass forbids, which this target never does. The lane
 * links no lightc library, whose lc_panic_at ends the process through its
 * own signal code, so the target gives its own: a failure, which names
 * where the map panicked and why. */
void lc_panic_at(const char *file, int line, const char *message) {
    fuzz_fail(TARGET, "lc_panic at %s:%d: %s", file ? file : "?", line, message ? message : "panic");
}

#define MAX_OPS 2000
#define MAX_KEY 16
#define MAX_FILLS 8
#define MAX_PASS_SETS 4096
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
    MAP_SET, MAP_GET, MAP_CONTAINS, MAP_REMOVE, MAP_ITERATE,
    MAP_ITERATE_REMOVE, MAP_FILL, MAP_DESTROY, MAP_REMOVE_IF, MAP_CLEAR,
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

/* A new map of the kind the input says, after a DESTROY. */
static ld_hashmap new_map(fuzz_input *in) {
    keyed_by_caller = fuzz_take_u8(in) & 1;
    random_key_seen = false;
    if (!keyed_by_caller) return ld_hashmap_create();
    size_t got;
    const uint8_t *bytes = fuzz_take_bytes(in, 16, &got);
    memset(caller_key, 0, sizeof caller_key);
    memcpy(caller_key, bytes, got);
    return ld_hashmap_create_keyed(caller_key);
}

/* --- The map's table --- */

static void check_table(const ld_hashmap *map, const char *after) {
    check_key(map, after);
    if (map->capacity == 0) {
        if (map->entries != NULL || map->count != 0)
            fuzz_fail(TARGET, "after %s: capacity 0 with entries %p and count %zu", after, (void *)map->entries, map->count);
        return;
    }
    if (!map->keyed)
        fuzz_fail(TARGET, "after %s: a table of %zu slots, and no key", after, map->capacity);
    size_t capacity = map->capacity, mask = capacity - 1;
    if (capacity < 16 || (capacity & mask) != 0)
        fuzz_fail(TARGET, "after %s: capacity %zu is no power of two of at least 16", after, capacity);
    if (map->count * 100 > capacity * 75)
        fuzz_fail(TARGET, "after %s: %zu entries fill more than 75%% of %zu slots", after, map->count, capacity);
    size_t occupied = 0;
    for (size_t i = 0; i < capacity; i++) {
        const ld_hashmap_entry *e = &map->entries[i];
        if (e->key == NULL) continue;
        occupied++;
        size_t length = strlen(e->key);
        uint64_t hash = ld_siphash13(map->hash_key, e->key, length);
        if (e->hash != hash)
            fuzz_fail(TARGET, "after %s: slot %zu, key \"%s\", has hash %016" PRIx64 ", not its SipHash-1-3 %016" PRIx64,
                      after, i, e->key, e->hash, hash);
        if (e->length != length)
            fuzz_fail(TARGET, "after %s: slot %zu, key \"%s\", has length %zu, not %zu",
                      after, i, e->key, e->length, length);
        /* How far each lies past the slot its hash picks. */
        size_t distance = (i - (size_t)(e->hash & mask)) & mask;
        if (distance > 0) {
            size_t b = (i - 1) & mask;
            const ld_hashmap_entry *before = &map->entries[b];
            size_t before_distance = (b - (size_t)(before->hash & mask)) & mask;
            if (before->key == NULL || before_distance + 1 < distance)
                fuzz_fail(TARGET, "after %s: slot %zu has distance %zu after %s of distance %zu",
                          after, i, distance, before->key ? "an entry" : "an empty slot", before_distance);
        }
    }
    if (occupied != map->count)
        fuzz_fail(TARGET, "after %s: %zu slots occupied, count %zu", after, occupied, map->count);
}

/* The count is the model's, and no pass is left going on. */
static void check_count(const ld_hashmap *map, const char *after) {
    if (ld_hashmap_count(map) != model_count)
        fuzz_fail(TARGET, "after %s: ld_hashmap_count is %zu, the model holds %zu", after, ld_hashmap_count(map), model_count);
    if (map->passes != 0 || map->pass_slot != SIZE_MAX)
        fuzz_fail(TARGET, "after %s: %zu passes left going on, at slot %zu", after, map->passes, map->pass_slot);
}

/* Every key of the model, found with its value. */
static void check_contents(const ld_hashmap *map, const char *after) {
    for (int i = 0; i < model_top; i++) {
        if (!model[i].live) continue;
        void *value = (void *)1;
        if (!ld_hashmap_contains(map, model[i].key) || ld_hashmap_get(map, model[i].key) != model[i].value ||
            !ld_hashmap_find(map, model[i].key, &value) || value != model[i].value)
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

/* SET's and FILL's set of key to value, in the model and the map. */
static void set_key(ld_hashmap *map, const char *key, void *value, const char *where) {
    if (model_find(key) != NULL) {
        overwrite(map, key, value, where);
        model_set(key, value);
    } else if (model_set(key, value) && lc_is_err(ld_hashmap_set(map, key, value))) {
        fuzz_fail(TARGET, "%s: ld_hashmap_set of \"%s\" failed", where, key);
    }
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

/* A value: a new non-NULL pointer, or NULL when the input says so. */
static void *take_value(fuzz_input *in) {
    if (fuzz_take_u8(in) % 8 == 0) return NULL;
    return (void *)(next_value++ * 16);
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
    if (ld_hashmap_get(p->map, key) != value || !ld_hashmap_contains(p->map, key) ||
        !ld_hashmap_find(p->map, key, &found) || found != value)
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
    model_clear();
    next_value = 1;
    pass_sets = 0;
    random_key_count = 0;
    random_key_seen = false;
    keyed_by_caller = true;
    memcpy(caller_key, first_key, sizeof caller_key);
    ld_hashmap map = ld_hashmap_create_keyed(first_key);
    int fills = 0;
    static const char *const names[MAP_KINDS] = {
        "SET", "GET", "CONTAINS", "REMOVE", "ITERATE", "ITERATE_REMOVE", "FILL", "DESTROY",
        "REMOVE_IF", "CLEAR",
    };

    for (size_t op = 0; op < MAX_OPS && !fuzz_is_done(&in); op++) {
        enum kind kind = (enum kind)(fuzz_take_u8(&in) % MAP_KINDS);
        switch (kind) {
        case MAP_SET: {
            char *key = take_key(&in);
            void *value = take_value(&in);
            set_key(&map, key, value, "SET");
            free(key);
            break;
        }
        case MAP_GET: {
            char *key = take_key(&in);
            model_entry *e = model_find(key);
            void *got = ld_hashmap_get(&map, key);
            if (got != (e ? e->value : NULL))
                fuzz_fail(TARGET, "ld_hashmap_get of \"%s\" gave %p, not %p", key, got, e ? e->value : NULL);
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
        case MAP_DESTROY: {
            ld_hashmap_destroy(&map);
            if (map.entries != NULL || map.capacity != 0 || map.count != 0)
                fuzz_fail(TARGET, "ld_hashmap_destroy left capacity %zu, count %zu", map.capacity, map.count);
            static const uint8_t zeros[16];
            if (map.keyed || memcmp(map.hash_key, zeros, 16) != 0)
                fuzz_fail(TARGET, "ld_hashmap_destroy left the map's key");
            map = new_map(&in);
            model_clear();
            break;
        }
        case MAP_CLEAR:
            clear(&in, &map);
            break;
        case MAP_KINDS:
            break;
        }
        check_count(&map, names[kind]);
        /* The table changes only in these, and a check costs a pass over it. */
        if (kind == MAP_SET || kind == MAP_REMOVE || kind == MAP_ITERATE_REMOVE ||
            kind == MAP_FILL || kind == MAP_DESTROY || kind == MAP_REMOVE_IF || kind == MAP_CLEAR)
            check_table(&map, names[kind]);
    }
    check_contents(&map, "the last operation");
    ld_hashmap_destroy(&map);
    return 0;
}
