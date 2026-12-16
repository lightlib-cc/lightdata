/*
 * bench_containers.c — data structure benchmarks.
 *
 * Measures: array push/pop, hashmap set/find, ringbuf push/pop, list ops,
 * and ld_sort of arrays of three sizes in four orders.
 */

#include "bench.h"
#include <lightc/heap.h>
#include <lightc/string.h>
#include <lightdata/array.h>
#include <lightdata/hashmap.h>
#include <lightdata/ringbuf.h>
#include <lightdata/list.h>
#include <lightdata/sort.h>

/* --- Array --- */

static void bench_array_push(bench_state *b) {
    ld_array arr = ld_array_create(sizeof(int64_t));
    for (int64_t i = 0; i < b->iterations; i++) {
        (void)ld_array_push(&arr, &i);
    }
    ld_array_destroy(&arr);
}

static void bench_array_push_pop(bench_state *b) {
    ld_array arr = ld_array_create(sizeof(int64_t));
    int64_t val;
    for (int64_t i = 0; i < b->iterations; i++) {
        (void)ld_array_push(&arr, &i);
        ld_array_pop(&arr, &val);
    }
    ld_array_destroy(&arr);
}

static void bench_array_get(bench_state *b) {
    ld_array arr = ld_array_create(sizeof(int64_t));
    /* Pre-fill */
    for (int64_t i = 0; i < 10000; i++)
        (void)ld_array_push(&arr, &i);
    for (int64_t i = 0; i < b->iterations; i++) {
        volatile void *p = ld_array_get(&arr, (size_t)(i % 10000));
        (void)p;
    }
    ld_array_destroy(&arr);
}

/* --- HashMap --- */

/* Pre-generate key strings for hashmap benchmarks */
#define HMAP_KEYS 10000
static char hmap_keys[HMAP_KEYS][16];
static bool hmap_keys_init = false;

static void ensure_hmap_keys(void) {
    if (hmap_keys_init) return;
    for (int i = 0; i < HMAP_KEYS; i++) {
        /* Simple int-to-string: "key_NNNNN" */
        char *k = hmap_keys[i];
        k[0] = 'k'; k[1] = 'e'; k[2] = 'y'; k[3] = '_';
        int n = i;
        int pos = 4;
        /* Write digits in reverse, then reverse them */
        int start = pos;
        do {
            k[pos++] = '0' + (n % 10);
            n /= 10;
        } while (n > 0);
        k[pos] = '\0';
        /* Reverse the digit portion */
        for (int a = start, z = pos - 1; a < z; a++, z--) {
            char tmp = k[a]; k[a] = k[z]; k[z] = tmp;
        }
    }
    hmap_keys_init = true;
}

static void bench_hashmap_set(bench_state *b) {
    ensure_hmap_keys();
    ld_hashmap map = ld_hashmap_create();
    for (int64_t i = 0; i < b->iterations; i++) {
        (void)ld_hashmap_set(&map, hmap_keys[i % HMAP_KEYS], (void *)i);
    }
    ld_hashmap_destroy(&map);
}

static bool hmap_failed = false;

/* A find of a key the map holds, one of 10,000: a find that misses, as
 * where a set of the fill failed, fails the benchmark, as the row would
 * time something else. */
static void bench_hashmap_find(bench_state *b) {
    ensure_hmap_keys();
    ld_hashmap map = ld_hashmap_create();
    /* Pre-fill */
    for (int i = 0; i < HMAP_KEYS; i++)
        (void)ld_hashmap_set(&map, hmap_keys[i], (void *)(int64_t)i);
    int64_t missed = 0;
    for (int64_t i = 0; i < b->iterations; i++) {
        void *value;
        missed += !ld_hashmap_find(&map, hmap_keys[i % HMAP_KEYS], &value);
        volatile void *v = value;
        (void)v;
    }
    if (missed != 0 && !hmap_failed) _bench_print("  FAIL: hashmap: a find missed a key the map holds\n");
    hmap_failed |= missed != 0;
    ld_hashmap_destroy(&map);
}

static void bench_hashmap_set_remove(bench_state *b) {
    ensure_hmap_keys();
    ld_hashmap map = ld_hashmap_create();
    for (int64_t i = 0; i < b->iterations; i++) {
        int idx = (int)(i % HMAP_KEYS);
        (void)ld_hashmap_set(&map, hmap_keys[idx], (void *)i);
        (void)ld_hashmap_remove(&map, hmap_keys[idx], NULL);
    }
    ld_hashmap_destroy(&map);
}

/* --- RingBuffer --- */

static bool ring_failed = false;

/* A ring of 1,024 int64_t, or false, when init could not make it: a push
 * on a ring with no buffer stops the program, so the benchmark fails
 * instead. */
static bool ring_init(ld_ringbuf *ring) {
    if (lc_is_ok(ld_ringbuf_init(ring, sizeof(int64_t), 1024))) return true;
    if (!ring_failed) _bench_print("  FAIL: ringbuffer: ld_ringbuf_init\n");
    ring_failed = true;
    return false;
}

static void bench_ringbuf_push_pop(bench_state *b) {
    ld_ringbuf ring;
    if (!ring_init(&ring)) return;
    int64_t val;
    for (int64_t i = 0; i < b->iterations; i++) {
        (void)ld_ringbuf_push(&ring, &i);
        ld_ringbuf_pop(&ring, &val);
    }
    ld_ringbuf_destroy(&ring);
}

static void bench_ringbuf_fill_drain(bench_state *b) {
    ld_ringbuf ring;
    if (!ring_init(&ring)) return;
    int64_t val;
    for (int64_t i = 0; i < b->iterations; i++) {
        /* Fill to capacity */
        for (int j = 0; j < 1024; j++)
            (void)ld_ringbuf_push(&ring, &val);
        /* Drain all */
        for (int j = 0; j < 1024; j++)
            ld_ringbuf_pop(&ring, &val);
    }
    ld_ringbuf_destroy(&ring);
}

/* --- Linked List --- */

typedef struct {
    ld_list_node node;
    int64_t value;
} list_item;

static void bench_list_push_pop(bench_state *b) {
    ld_list head;
    ld_list_init(&head);
    list_item items[64] = {};   /* nodes zeroed: not linked */
    for (int64_t i = 0; i < b->iterations; i++) {
        items[0].value = i;
        ld_list_push_back(&head, &items[0].node);
        ld_list_pop_front(&head);
    }
}

/* --- Sort --- */

/*
 * ld_sort of arrays of 8-byte unsigned keys, through a comparison function
 * as a caller's would be, in four orders: random keys; sorted; reversed;
 * and many equal, random keys of only eight values. Each array is the same
 * in every run, its random keys from splitmix64 with one seed.
 *
 * A case's keys are made once, before it is timed, in sort_input. Each
 * iteration copies them into sort_array and sorts that, so an op is the
 * sort of the whole array, of `count` keys, and a copy of count * 8 bytes
 * before it, which takes a small part of the time. After the case,
 * sort_array must be in order, or the benchmark fails.
 */

typedef enum { SORT_RANDOM, SORT_SORTED, SORT_REVERSED, SORT_MANY_EQUAL } sort_order;

#define SORT_MAX 100000
static uint64_t sort_input[SORT_MAX];
static uint64_t sort_array[SORT_MAX];
static size_t sort_count;
static bool sort_failed = false;

static uint64_t sort_random_state;

static uint64_t sort_random(void) {
    uint64_t z = (sort_random_state += 0x9e3779b97f4a7c15u);
    z = (z ^ (z >> 30)) * 0xbf58476d1ce4e5b9u;
    z = (z ^ (z >> 27)) * 0x94d049bb133111ebu;
    return z ^ (z >> 31);
}

/* Make count keys in sort_input, in the order given. */
static void sort_fill(sort_order order, size_t count) {
    sort_random_state = 0x50e7;
    for (size_t i = 0; i < count; i++) {
        switch (order) {
        case SORT_RANDOM:     sort_input[i] = sort_random(); break;
        case SORT_SORTED:     sort_input[i] = i; break;
        case SORT_REVERSED:   sort_input[i] = count - i; break;
        case SORT_MANY_EQUAL: sort_input[i] = sort_random() % 8; break;
        }
    }
}

/* The order of two 8-byte keys. */
static int32_t sort_compare_u64(const void *a, const void *b, void *context) {
    (void)context;
    uint64_t x = *(const uint64_t *)a, y = *(const uint64_t *)b;
    return (x > y) - (x < y);
}

static void bench_sort(bench_state *b) {
    for (int64_t i = 0; i < b->iterations; i++) {
        lc_bytes_copy(sort_array, sort_input, sort_count * sizeof sort_array[0]);
        ld_sort(sort_array, sort_count, sizeof sort_array[0], sort_compare_u64, NULL);
    }
}

/* Say that the case of this label failed, and why. */
static void sort_fail(const char *label, const char *why) {
    _bench_print("  FAIL: ");
    _bench_print(label);
    _bench_print(": ");
    _bench_print(why);
    _bench_print("\n");
    sort_failed = true;
}

/* Time the sort of count keys in the order given, then check the last
 * sort's result. */
static void run_sort(const char *label, sort_order order, size_t count) {
    if (count > SORT_MAX) {
        sort_fail(label, "more keys than SORT_MAX");
        return;
    }
    sort_fill(order, count);
    sort_count = count;
    BENCH_RUN(label, bench_sort);
    for (size_t i = 1; i < count; i++) {
        if (sort_array[i - 1] > sort_array[i]) {
            sort_fail(label, "not in order after ld_sort");
            return;
        }
    }
}

static const struct {
    const char *label;
    sort_order  order;
    size_t      count;
} sort_cases[] = {
    { "random 16",           SORT_RANDOM,     16 },
    { "random 1,000",        SORT_RANDOM,     1000 },
    { "random 100,000",      SORT_RANDOM,     100000 },
    { "sorted 16",           SORT_SORTED,     16 },
    { "sorted 1,000",        SORT_SORTED,     1000 },
    { "sorted 100,000",      SORT_SORTED,     100000 },
    { "reversed 16",         SORT_REVERSED,   16 },
    { "reversed 1,000",      SORT_REVERSED,   1000 },
    { "reversed 100,000",    SORT_REVERSED,   100000 },
    { "many equal 16",       SORT_MANY_EQUAL, 16 },
    { "many equal 1,000",    SORT_MANY_EQUAL, 1000 },
    { "many equal 100,000",  SORT_MANY_EQUAL, 100000 },
};

int main(int argc, char **argv, char **envp) {
    (void)argc; (void)argv; (void)envp;

    BENCH_SUITE("array");
    BENCH_RUN("push",      bench_array_push);
    BENCH_RUN("push+pop",  bench_array_push_pop);
    BENCH_RUN("get (10K)",  bench_array_get);

    BENCH_SUITE("hashmap");
    BENCH_RUN("set",         bench_hashmap_set);
    BENCH_RUN("find (10K)",  bench_hashmap_find);
    BENCH_RUN("set+remove",  bench_hashmap_set_remove);

    BENCH_SUITE("ringbuffer");
    BENCH_RUN("push+pop",         bench_ringbuf_push_pop);
    BENCH_RUN("fill+drain 1024",   bench_ringbuf_fill_drain);

    BENCH_SUITE("linked list");
    BENCH_RUN("push_back+pop_front", bench_list_push_pop);

    BENCH_SUITE("sort (an op sorts the whole array)");
    for (size_t i = 0; i < sizeof sort_cases / sizeof sort_cases[0]; i++)
        run_sort(sort_cases[i].label, sort_cases[i].order, sort_cases[i].count);

    return sort_failed || ring_failed || hmap_failed ? 1 : 0;
}
