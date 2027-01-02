/*
 * bench_containers.c — data structure benchmarks.
 *
 * Measures: array push/pop, n at once and swap_remove; hashmap set/find,
 * a find that misses, a pass by iterate and by a cursor, of a full table
 * and of one a burst left nearly empty, before and after a shrink; the
 * byte map's fills of short and long keys, copied and borrowed, with a
 * reserve and without, and its finds; ringbuf push/pop, n at
 * once and in place on a span; list ops; the byte buffer's appends,
 * reads into reserved room and consumes, against a growing buffer of
 * pages written by hand, with the bytes each copies; and ld_sort of
 * arrays of three sizes in four orders.
 */

#include "bench.h"
#include <lightc/heap.h>
#include <lightc/memory.h>
#include <lightc/string.h>
#include <lightdata/array.h>
#include <lightdata/bytes.h>
#include <lightdata/hashmap.h>
#include <lightdata/ringbuf.h>
#include <lightdata/version.h>
#ifdef LD_HAS_BYTEMAP
#include <lightdata/bytemap.h>
#endif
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

/* An append of 64 elements; the array is cleared every 64 appends, so it
 * holds at most 4,096 and grows only in the first. */
static void bench_array_append(bench_state *b) {
    ld_array arr = ld_array_create(sizeof(int64_t));
    int64_t src[64];
    for (int64_t j = 0; j < 64; j++) src[j] = j;
    for (int64_t i = 0; i < b->iterations; i++) {
        if (i % 64 == 0) ld_array_clear(&arr);
        (void)ld_array_append(&arr, src, 64);
    }
    ld_array_destroy(&arr);
}

/* An insert of 16 elements at the front of 1,024, and their removal. */
static void bench_array_insert_remove_range(bench_state *b) {
    ld_array arr = ld_array_create(sizeof(int64_t));
    for (int64_t i = 0; i < 1024; i++) (void)ld_array_push(&arr, &i);
    int64_t src[16] = { 0 };
    for (int64_t i = 0; i < b->iterations; i++) {
        (void)ld_array_insert_range(&arr, 0, src, 16);
        (void)ld_array_remove_range(&arr, 0, 16);
    }
    ld_array_destroy(&arr);
}

/* A swap_remove at the front of 1,024, and a push to keep the count. */
static void bench_array_swap_remove(bench_state *b) {
    ld_array arr = ld_array_create(sizeof(int64_t));
    for (int64_t i = 0; i < 1024; i++) (void)ld_array_push(&arr, &i);
    for (int64_t i = 0; i < b->iterations; i++) {
        (void)ld_array_swap_remove(&arr, 0);
        (void)ld_array_push(&arr, &i);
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

/* A find of a key the map does not hold, "key_" and a number past those
 * of the 10,000 it holds: a probe that stops at an empty slot or at an
 * entry nearer its home, with no key's bytes compared but by chance of a
 * hash alike. */
static void bench_hashmap_find_miss(bench_state *b) {
    ensure_hmap_keys();
    ld_hashmap map = ld_hashmap_create();
    for (int i = 0; i < HMAP_KEYS; i++) (void)ld_hashmap_set(&map, hmap_keys[i], (void *)(int64_t)i);
    static char misses[HMAP_KEYS][16];
    for (int i = 0; i < HMAP_KEYS; i++) {
        lc_bytes_copy(misses[i], hmap_keys[i], 16);
        misses[i][3] = '-';   /* "key-NNNN": none of the map's */
    }
    int64_t found = 0;
    for (int64_t i = 0; i < b->iterations; i++) {
        void *value;
        found += ld_hashmap_find(&map, misses[i % HMAP_KEYS], &value);
    }
    if (found != 0 && !hmap_failed) _bench_print("  FAIL: hashmap: a find found a key the map does not hold\n");
    hmap_failed |= found != 0;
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

#ifdef LD_HAS_BYTEMAP
/* --- The byte map ---
 *
 * Keys of 8 bytes, a number in binary with NULs among its bytes, and of 64
 * bytes, the same 8 then 56 bytes alike, so that two long keys differ in
 * their first 8. A fill row times one insert of a new key a op, into a map
 * made again, and destroyed, every 10,000 keys, its destroy in the time;
 * with a reserve of 10,000 at each make, the map grows no table. Copied
 * against borrowed is the cost of the keys' copies, an allocation and a
 * free each, the most a store of keys in blocks of their own could save. */
#define BMAP_KEYS 10000
static uint8_t bmap_keys[BMAP_KEYS][64];
static bool bmap_failed = false;

static void ensure_bmap_keys(void) {
    static bool made = false;
    if (made) return;
    for (uint64_t i = 0; i < BMAP_KEYS; i++) {
        uint64_t n = i * 0x9e3779b97f4a7c15u;
        for (int b = 0; b < 8; b++) bmap_keys[i][b] = (uint8_t)(b < 4 ? n >> (8 * b) : 0);
        bmap_keys[i][4] = (uint8_t)(i >> 8);
        bmap_keys[i][5] = (uint8_t)i;
        lc_bytes_fill(bmap_keys[i] + 8, 'x', 56);
    }
    made = true;
}

static void bmap_fill(bench_state *b, size_t length, unsigned flags, bool reserve) {
    ensure_bmap_keys();
    ld_bytemap map = ld_bytemap_create(flags);
    for (int64_t i = 0; i < b->iterations; i++) {
        size_t k = (size_t)(i % BMAP_KEYS);
        if (k == 0) {
            ld_bytemap_destroy(&map);
            if (reserve) bmap_failed |= lc_is_err(ld_bytemap_reserve(&map, BMAP_KEYS));
        }
        bool added;
        lc_result_ptr place = ld_bytemap_insert(&map, bmap_keys[k], length, &added);
        if (lc_ptr_is_err(place) || !added) bmap_failed = true;
        else *(void **)place.value = (void *)i;
    }
    if (bmap_failed) _bench_print("  FAIL: bytemap: an insert of a new key failed, or found it\n");
    ld_bytemap_destroy(&map);
}

static void bench_bytemap_fill_short(bench_state *b)                 { bmap_fill(b, 8, LD_KEYS_COPIED, false); }
static void bench_bytemap_fill_short_reserved(bench_state *b)        { bmap_fill(b, 8, LD_KEYS_COPIED, true); }
static void bench_bytemap_fill_short_borrowed(bench_state *b)        { bmap_fill(b, 8, LD_KEYS_BORROWED, false); }
static void bench_bytemap_fill_short_borrowed_reserved(bench_state *b) { bmap_fill(b, 8, LD_KEYS_BORROWED, true); }
static void bench_bytemap_fill_long(bench_state *b)                  { bmap_fill(b, 64, LD_KEYS_COPIED, false); }
static void bench_bytemap_fill_long_reserved(bench_state *b)         { bmap_fill(b, 64, LD_KEYS_COPIED, true); }
static void bench_bytemap_fill_long_borrowed(bench_state *b)         { bmap_fill(b, 64, LD_KEYS_BORROWED, false); }
static void bench_bytemap_fill_long_borrowed_reserved(bench_state *b) { bmap_fill(b, 64, LD_KEYS_BORROWED, true); }

/* A find of a key the map holds, of 10,000, or an insert that finds it. */
static void bmap_find(bench_state *b, size_t length, bool by_insert) {
    ensure_bmap_keys();
    ld_bytemap map = ld_bytemap_create(LD_KEYS_BORROWED);
    for (size_t k = 0; k < BMAP_KEYS; k++) bmap_failed |= lc_is_err(ld_bytemap_set(&map, bmap_keys[k], length, NULL));
    int64_t missed = 0;
    for (int64_t i = 0; i < b->iterations; i++) {
        const uint8_t *key = bmap_keys[i % BMAP_KEYS];
        if (by_insert) {
            bool added;
            lc_result_ptr place = ld_bytemap_insert(&map, key, length, &added);
            missed += lc_ptr_is_err(place) || added;
        } else {
            void *value;
            missed += !ld_bytemap_find(&map, key, length, &value);
        }
    }
    if (missed != 0 && !bmap_failed) _bench_print("  FAIL: bytemap: a find missed a key the map holds\n");
    bmap_failed |= missed != 0;
    ld_bytemap_destroy(&map);
}

static void bench_bytemap_find_short(bench_state *b)   { bmap_find(b, 8, false); }
static void bench_bytemap_find_long(bench_state *b)    { bmap_find(b, 64, false); }
static void bench_bytemap_insert_found(bench_state *b) { bmap_find(b, 8, true); }
#endif

/* The maps of the passes, made before they are timed: one of 10,000
 * keys, in 16,384 slots, and one that held as many and has 100 left, in
 * the same table, or in 256 slots once shrunk. */
static ld_hashmap pass_full, pass_burst;

static bool count_entry(const char *key, void *value, void *user_data) {
    (void)key, (void)value;
    (*(int64_t *)user_data)++;
    return true;
}

static void make_pass_maps(void) {
    ensure_hmap_keys();
    pass_full = ld_hashmap_create();
    pass_burst = ld_hashmap_create();
    for (int i = 0; i < HMAP_KEYS; i++) {
        hmap_failed |= lc_is_err(ld_hashmap_set(&pass_full, hmap_keys[i], (void *)(int64_t)i));
        hmap_failed |= lc_is_err(ld_hashmap_set(&pass_burst, hmap_keys[i], (void *)(int64_t)i));
    }
    for (int i = 100; i < HMAP_KEYS; i++) (void)ld_hashmap_remove(&pass_burst, hmap_keys[i], NULL);
    if (hmap_failed) _bench_print("  FAIL: hashmap: a set of the passes' maps failed\n");
}

static void pass_check(const ld_hashmap *map, int64_t seen, int64_t passes) {
    if (seen != passes * (int64_t)ld_hashmap_count(map) && !hmap_failed) {
        _bench_print("  FAIL: hashmap: a pass missed a key the map holds\n");
        hmap_failed = true;
    }
}

static void bench_pass_iterate(bench_state *b, ld_hashmap *map) {
    int64_t seen = 0;
    for (int64_t i = 0; i < b->iterations; i++) ld_hashmap_iterate(map, count_entry, &seen);
    pass_check(map, seen, b->iterations);
}

static void bench_pass_next(bench_state *b, ld_hashmap *map) {
    int64_t seen = 0;
    for (int64_t i = 0; i < b->iterations; i++) {
        ld_hashmap_cursor cursor = {};
        const char *key;
        while (ld_hashmap_next(map, &cursor, &key, NULL)) seen++;
    }
    pass_check(map, seen, b->iterations);
}

static void bench_hashmap_iterate_full(bench_state *b)  { bench_pass_iterate(b, &pass_full); }
static void bench_hashmap_next_full(bench_state *b)     { bench_pass_next(b, &pass_full); }
static void bench_hashmap_iterate_burst(bench_state *b) { bench_pass_iterate(b, &pass_burst); }
static void bench_hashmap_next_burst(bench_state *b)    { bench_pass_next(b, &pass_burst); }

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

/* 64 elements pushed at once, and popped at once. */
static void bench_ringbuf_push_n_pop_n(bench_state *b) {
    ld_ringbuf ring;
    if (!ring_init(&ring)) return;
    int64_t in[64] = { 0 }, out[64];
    for (int64_t i = 0; i < b->iterations; i++) {
        (void)ld_ringbuf_push_n(&ring, in, 64);
        (void)ld_ringbuf_pop_n(&ring, out, 64);
    }
    ld_ringbuf_destroy(&ring);
}

/* 64 elements written in place into the producer's span and committed,
 * then read in place from the consumer's and released: 1,024 is a
 * multiple of 64, so each span holds them all. */
static void bench_ringbuf_spans(bench_state *b) {
    ld_ringbuf ring;
    if (!ring_init(&ring)) return;
    int64_t sum = 0;
    for (int64_t i = 0; i < b->iterations; i++) {
        size_t count;
        int64_t *span = ld_ringbuf_reserve(&ring, &count);
        for (size_t j = 0; j < 64; j++) span[j] = i;
        ld_ringbuf_commit(&ring, 64);
        const int64_t *read = ld_ringbuf_peek_span(&ring, &count);
        for (size_t j = 0; j < 64; j++) sum += read[j];
        ld_ringbuf_release(&ring, 64);
    }
    volatile int64_t v = sum;
    (void)v;
    ld_ringbuf_destroy(&ring);
}

/* --- Byte buffer ---
 *
 * ld_bytes over pages against a growing buffer of pages written by hand,
 * of the shape such programs have used: the data, the bytes used, the
 * pages held; room made by an overflow check, 4 pages at first, doubled,
 * a new mapping, a copy of the bytes used and the old one unmapped; bytes
 * written in place at the end, and a consume that moves the rest to the
 * front, as a buffer with no start of its own must. Each op is one call,
 * and each run starts empty and drops the buffer before it holds
 * BYTES_RUN bytes, so the growths are in the time; BYTES_RUN is no power
 * of 2, so that neither buffer's last growth is one the other does not
 * make (a run of exactly 2^k bytes takes ld_bytes one doubling more, for
 * its NUL). After each, the bytes copied for each byte added: by a
 * growth, a move to the front or a consume's move. */

#define BYTES_RUN ((size_t)1000000)   /* the most a buffer holds before it is dropped */

typedef struct {
    void  *data;
    size_t used;
    size_t pages;
} page_buffer;

static bool bytes_failed = false;
static size_t bytes_copied, bytes_added;

static void bytes_fail(const char *why) {
    if (bytes_failed) return;
    bytes_failed = true;
    _bench_print("  FAIL: bytes: ");
    _bench_print(why);
    _bench_print("\n");
}

static bool page_room(page_buffer *m, size_t more) {
    size_t need;
    if (__builtin_add_overflow(m->used, more, &need)) return false;
    if (need <= m->pages * LC_PAGE_SIZE) return true;
    size_t pages = m->pages != 0 ? m->pages : 4;
    while (pages * LC_PAGE_SIZE < need) {
        if (pages > ((size_t)1 << 40)) return false;
        pages *= 2;
    }
    lc_result_ptr r = lc_allocate_pages(pages);
    if (lc_ptr_is_err(r)) return false;
    if (m->used != 0) lc_bytes_copy(r.value, m->data, m->used);
    bytes_copied += m->used;
    if (m->data != NULL) lc_free_pages(m->data, m->pages);
    m->data = r.value;
    m->pages = pages;
    return true;
}

static void page_drop(page_buffer *m) {
    if (m->data != NULL) lc_free_pages(m->data, m->pages);
    *m = (page_buffer){ 0 };
}

static void page_append(page_buffer *m, const void *src, size_t n) {
    if (!page_room(m, n)) {
        bytes_fail("the buffer by hand could not grow");
        return;
    }
    lc_bytes_copy((uint8_t *)m->data + m->used, src, n);
    m->used += n;
}

static void page_consume(page_buffer *m, size_t n) {
    lc_bytes_move(m->data, (uint8_t *)m->data + n, m->used - n);
    bytes_copied += m->used - n;
    m->used -= n;
}

/* What a call moved of the readable bytes: all of them when the block
 * moved, or when they went to its front. */
typedef struct {
    const uint8_t *data;
    size_t start, count;
} bytes_where;

static bytes_where bytes_before(const ld_bytes *bytes) {
    return (bytes_where){ bytes->data, bytes->start, ld_bytes_count(bytes) };
}

static void bytes_moved(const ld_bytes *bytes, bytes_where w) {
    if (bytes->data != w.data || (w.start != 0 && bytes->start == 0)) bytes_copied += w.count;
}

static uint8_t bytes_piece[4096];

static void bytes_append(bench_state *b, size_t n, bool pages) {
    ld_bytes bytes = ld_bytes_create_with(pages ? lc_allocator_pages() : lc_allocator_heap(), LD_LIMITS_NONE);
    bytes_copied = bytes_added = 0;
    for (int64_t i = 0; i < b->iterations; i++) {
        if (ld_bytes_count(&bytes) + n > BYTES_RUN) ld_bytes_destroy(&bytes);
        bytes_where w = bytes_before(&bytes);
        if (lc_is_err(ld_bytes_append(&bytes, bytes_piece, n))) bytes_fail("ld_bytes_append");
        bytes_moved(&bytes, w);
        bytes_added += n;
    }
    ld_bytes_destroy(&bytes);
}

static void hand_append(bench_state *b, size_t n) {
    page_buffer m = { 0 };
    bytes_copied = bytes_added = 0;
    for (int64_t i = 0; i < b->iterations; i++) {
        if (m.used + n > BYTES_RUN) page_drop(&m);
        page_append(&m, bytes_piece, n);
        bytes_added += n;
    }
    page_drop(&m);
}

static void bench_bytes_append_16(bench_state *b)        { bytes_append(b, 16, true); }
static void bench_bytes_append_16_heap(bench_state *b)   { bytes_append(b, 16, false); }
static void bench_hand_append_16(bench_state *b)         { hand_append(b, 16); }
static void bench_bytes_append_4096(bench_state *b)      { bytes_append(b, 4096, true); }
static void bench_hand_append_4096(bench_state *b)       { hand_append(b, 4096); }

/* A read of 4 KiB into room made first, the read being a fill of what it
 * returns; with zero, the 4 KiB asked are zeroed first, as a buffer that
 * zeroed what it reserves would, and with zero_room all the room the
 * reserve gives. */
static void bytes_read(bench_state *b, bool zero, bool zero_room) {
    ld_bytes bytes = ld_bytes_create_with(lc_allocator_pages(), LD_LIMITS_NONE);
    bytes_copied = bytes_added = 0;
    for (int64_t i = 0; i < b->iterations; i++) {
        if (ld_bytes_count(&bytes) + 4096 > BYTES_RUN) ld_bytes_destroy(&bytes);
        bytes_where w = bytes_before(&bytes);
        size_t room = 0;
        lc_result_ptr r = ld_bytes_reserve(&bytes, 4096, &room);
        if (lc_ptr_is_err(r)) {
            bytes_fail("ld_bytes_reserve");
            break;
        }
        if (zero) lc_bytes_fill(r.value, 0, zero_room ? room : 4096);
        lc_bytes_fill(r.value, (uint8_t)i, 4096);
        ld_bytes_commit(&bytes, 4096);
        bytes_moved(&bytes, w);
        bytes_added += 4096;
    }
    ld_bytes_destroy(&bytes);
}

static void bench_bytes_read_4096(bench_state *b)             { bytes_read(b, false, false); }
static void bench_bytes_read_4096_zeroed(bench_state *b)      { bytes_read(b, true, false); }
static void bench_bytes_read_4096_room_zeroed(bench_state *b) { bytes_read(b, true, true); }

static void bench_hand_read_4096(bench_state *b) {
    page_buffer m = { 0 };
    bytes_copied = bytes_added = 0;
    for (int64_t i = 0; i < b->iterations; i++) {
        if (m.used + 4096 > BYTES_RUN) page_drop(&m);
        if (!page_room(&m, 4096)) {
            bytes_fail("the buffer by hand could not grow");
            break;
        }
        lc_bytes_fill((uint8_t *)m.data + m.used, (uint8_t)i, 4096);
        m.used += 4096;
        bytes_added += 4096;
    }
    page_drop(&m);
}

/* A stream: a read of 1,500 bytes, then a consume of what is held but the
 * last 100, as a parser that leaves a part of a record does. */
static void bench_bytes_stream(bench_state *b) {
    ld_bytes bytes = ld_bytes_create_with(lc_allocator_pages(), LD_LIMITS_NONE);
    bytes_copied = bytes_added = 0;
    for (int64_t i = 0; i < b->iterations; i++) {
        bytes_where w = bytes_before(&bytes);
        lc_result_ptr r = ld_bytes_reserve(&bytes, 1500, NULL);
        if (lc_ptr_is_err(r)) {
            bytes_fail("ld_bytes_reserve");
            break;
        }
        lc_bytes_fill(r.value, (uint8_t)i, 1500);
        ld_bytes_commit(&bytes, 1500);
        bytes_moved(&bytes, w);
        bytes_added += 1500;
        if (lc_is_err(ld_bytes_consume(&bytes, ld_bytes_count(&bytes) - 100))) bytes_fail("ld_bytes_consume");
    }
    ld_bytes_destroy(&bytes);
}

static void bench_hand_stream(bench_state *b) {
    page_buffer m = { 0 };
    bytes_copied = bytes_added = 0;
    for (int64_t i = 0; i < b->iterations; i++) {
        if (!page_room(&m, 1500)) {
            bytes_fail("the buffer by hand could not grow");
            break;
        }
        lc_bytes_fill((uint8_t *)m.data + m.used, (uint8_t)i, 1500);
        m.used += 1500;
        bytes_added += 1500;
        page_consume(&m, m.used - 100);
    }
    page_drop(&m);
}

/* A consume of 16 bytes from a buffer of 64 KiB, filled again by an
 * append of 16, as a reader that takes small records from a large
 * buffer: O(1) for ld_bytes, a move of the rest for the buffer by hand. */
static void bench_bytes_consume_16_of_64k(bench_state *b) {
    ld_bytes bytes = ld_bytes_create_with(lc_allocator_pages(), LD_LIMITS_NONE);
    for (int i = 0; i < 16; i++)
        if (lc_is_err(ld_bytes_append(&bytes, bytes_piece, 4096))) bytes_fail("ld_bytes_append");
    bytes_copied = bytes_added = 0;
    for (int64_t i = 0; i < b->iterations; i++) {
        if (lc_is_err(ld_bytes_consume(&bytes, 16))) bytes_fail("ld_bytes_consume");
        bytes_where w = bytes_before(&bytes);
        if (lc_is_err(ld_bytes_append(&bytes, bytes_piece, 16))) bytes_fail("ld_bytes_append");
        bytes_moved(&bytes, w);
        bytes_added += 16;
    }
    ld_bytes_destroy(&bytes);
}

static void bench_hand_consume_16_of_64k(bench_state *b) {
    page_buffer m = { 0 };
    for (int i = 0; i < 16; i++) page_append(&m, bytes_piece, 4096);
    bytes_copied = bytes_added = 0;
    for (int64_t i = 0; i < b->iterations; i++) {
        page_consume(&m, 16);
        page_append(&m, bytes_piece, 16);
        bytes_added += 16;
    }
    page_drop(&m);
}

/* The bytes copied for each byte added, in the last run, to 2 places. */
static void bytes_report_copied(void) {
    _bench_print("      bytes copied per byte added: ");
    size_t hundredths = bytes_added != 0 ? (size_t)_bench_mul_div(bytes_copied, 100, bytes_added) : 0;
    _bench_print_thousands((int64_t)(hundredths / 100));
    _bench_print(".");
    _bench_print_number_padded((int64_t)(hundredths % 100 / 10), 1);
    _bench_print_number_padded((int64_t)(hundredths % 10), 1);
    _bench_print("\n");
}

#define BYTES_RUN_REPORT(label, fn) \
    do {                            \
        BENCH_RUN(label, fn);       \
        bytes_report_copied();      \
    } while (0)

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
    BENCH_RUN("append 64",  bench_array_append);
    BENCH_RUN("insert_range+remove_range 16 at 0 (1K)", bench_array_insert_remove_range);
    BENCH_RUN("swap_remove+push (1K)", bench_array_swap_remove);

    BENCH_SUITE("hashmap");
    BENCH_RUN("set",         bench_hashmap_set);
    BENCH_RUN("find (10K)",  bench_hashmap_find);
    BENCH_RUN("find miss (10K)", bench_hashmap_find_miss);
    BENCH_RUN("set+remove",  bench_hashmap_set_remove);
    make_pass_maps();
    BENCH_RUN("iterate (10K)",  bench_hashmap_iterate_full);
    BENCH_RUN("next (10K)",     bench_hashmap_next_full);
    BENCH_RUN("iterate (100 in 16K slots)", bench_hashmap_iterate_burst);
    BENCH_RUN("next (100 in 16K slots)",    bench_hashmap_next_burst);
    hmap_failed |= lc_is_err(ld_hashmap_shrink(&pass_burst));
    BENCH_RUN("iterate (100, shrunk)", bench_hashmap_iterate_burst);
    BENCH_RUN("next (100, shrunk)",    bench_hashmap_next_burst);
    ld_hashmap_destroy(&pass_full);
    ld_hashmap_destroy(&pass_burst);

#ifdef LD_HAS_BYTEMAP
    BENCH_SUITE("bytemap");
    BENCH_RUN("fill 8 B, copied",              bench_bytemap_fill_short);
    BENCH_RUN("fill 8 B, copied, reserved",    bench_bytemap_fill_short_reserved);
    BENCH_RUN("fill 8 B, borrowed",            bench_bytemap_fill_short_borrowed);
    BENCH_RUN("fill 8 B, borrowed, reserved",  bench_bytemap_fill_short_borrowed_reserved);
    BENCH_RUN("fill 64 B, copied",             bench_bytemap_fill_long);
    BENCH_RUN("fill 64 B, copied, reserved",   bench_bytemap_fill_long_reserved);
    BENCH_RUN("fill 64 B, borrowed",           bench_bytemap_fill_long_borrowed);
    BENCH_RUN("fill 64 B, borrowed, reserved", bench_bytemap_fill_long_borrowed_reserved);
    BENCH_RUN("find 8 B (10K)",                bench_bytemap_find_short);
    BENCH_RUN("find 64 B (10K)",               bench_bytemap_find_long);
    BENCH_RUN("insert, found (10K)",           bench_bytemap_insert_found);
#endif

    BENCH_SUITE("ringbuffer");
    BENCH_RUN("push+pop",         bench_ringbuf_push_pop);
    BENCH_RUN("fill+drain 1024",   bench_ringbuf_fill_drain);
    BENCH_RUN("push_n+pop_n 64",   bench_ringbuf_push_n_pop_n);
    BENCH_RUN("reserve+commit+peek_span+release 64", bench_ringbuf_spans);

    BENCH_SUITE("bytes (by hand: a buffer of pages written by hand)");
    BYTES_RUN_REPORT("append 16, pages", bench_bytes_append_16);
    BYTES_RUN_REPORT("append 16, heap", bench_bytes_append_16_heap);
    BYTES_RUN_REPORT("append 16, by hand", bench_hand_append_16);
    BYTES_RUN_REPORT("append 4096, pages", bench_bytes_append_4096);
    BYTES_RUN_REPORT("append 4096, by hand", bench_hand_append_4096);
    BYTES_RUN_REPORT("reserve+read 4096+commit", bench_bytes_read_4096);
    BYTES_RUN_REPORT("reserve+zero 4096+read 4096+commit", bench_bytes_read_4096_zeroed);
    BYTES_RUN_REPORT("reserve+zero room+read 4096+commit", bench_bytes_read_4096_room_zeroed);
    BYTES_RUN_REPORT("room+read 4096, by hand", bench_hand_read_4096);
    BYTES_RUN_REPORT("read 1500+consume to 100", bench_bytes_stream);
    BYTES_RUN_REPORT("read 1500+consume to 100, by hand", bench_hand_stream);
    BYTES_RUN_REPORT("consume 16+append 16 (64K)", bench_bytes_consume_16_of_64k);
    BYTES_RUN_REPORT("consume 16+append 16 (64K), by hand", bench_hand_consume_16_of_64k);

    BENCH_SUITE("linked list");
    BENCH_RUN("push_back+pop_front", bench_list_push_pop);

    BENCH_SUITE("sort (an op sorts the whole array)");
    for (size_t i = 0; i < sizeof sort_cases / sizeof sort_cases[0]; i++)
        run_sort(sort_cases[i].label, sort_cases[i].order, sort_cases[i].count);

    return sort_failed || ring_failed || hmap_failed || bytes_failed ? 1 : 0;
}
