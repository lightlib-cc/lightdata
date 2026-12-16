/*
 * model_ringbuf — ld_ringbuf, in one thread, against a plain model.
 *
 * The model is a queue of the elements the ring should hold, oldest
 * first, in a circular buffer of the target's own, with the capacity that
 * <lightdata/ringbuf.h> says init gives: the smallest power of 2 no less
 * than min_capacity, 1 for 0. It counts the pops since the ring was made
 * or cleared, the ring's head, so that it knows the slot the oldest
 * element is in: the head modulo the capacity, as the ring is circular.
 * It shares no code with ld_ringbuf. The input is a list of operations,
 * each run on both, by one thread, which is the ring's producer and its
 * consumer:
 *
 *   PUSH       ld_ringbuf_push of a new element, from a block of malloc's
 *              of its exact size, freed after the call: LC_ERR_FULL when
 *              the ring holds its capacity, with the ring as it was
 *   POP        ld_ringbuf_pop into such a block: false, with the block as
 *              it was, when the ring is empty; else true, and the oldest
 *              element. Before it, what the last PEEK gave, if no pop came
 *              after it, must still be there, as the header promises.
 *   PEEK       ld_ringbuf_peek: NULL when the ring is empty; else the
 *              oldest element, in its slot of the buffer
 *   FILL       up to 255 pushes in a row, until the ring is full
 *   DRAIN      up to 255 pops in a row, until it is empty
 *   CLEAR      ld_ringbuf_clear: empty, its head and tail 0
 *   INIT       ld_ringbuf_destroy, then ld_ringbuf_init of an element size
 *              of 0 to 100 bytes and a min_capacity: small, a power of 2
 *              or one either side, at the heap's budget, at SIZE_MAX / 2
 *              + 1 or one either side, or one whose size in bytes does not
 *              fit in a size_t
 *   DESTROY    ld_ringbuf_destroy, which may be called again
 *   ZERO       ld_ringbuf_destroy, then the ring's bytes set to 0, which
 *              the header says is a ring with no buffer too
 *   ADVANCE    on an empty ring with a buffer, its head and tail set to
 *              SIZE_MAX less a few: where they would be after that many
 *              pushes and pops, so that the next pushes and pops take them
 *              past SIZE_MAX and round to 0
 *   HEAP_FAIL  the heap refuses its next allocation
 *
 * ADVANCE is the one write to the ring's fields that the header does not
 * name, to reach in one step a state that 2^64 calls reach. The rest go
 * through the header's functions.
 *
 * Each error a call may give, against the model's: init's LC_ERR_INVAL
 * for an element size of 0, and its LC_ERR_NOMEM for a min_capacity
 * above SIZE_MAX / 2 + 1, for a capacity whose size in bytes does not fit
 * in a size_t, and for a buffer the heap refuses: tests/fuzz/heap.h's,
 * which refuses any block above HEAP_BUDGET bytes and the one after
 * HEAP_FAIL; each leaves a ring with no buffer. And push's LC_ERR_FULL.
 *
 * After each operation the ring must keep its invariants:
 * ld_ringbuf_check, the ring's own checker, must return, which the lane's
 * LD_PARANOID also calls as init and destroy return, and push, pop and
 * clear check as they return, with __builtin_trap(). And it must match
 * the model: ld_ringbuf_count, ld_ringbuf_is_empty and ld_ringbuf_is_full,
 * which a ring with no buffer answers as one of capacity 0, empty and
 * full; its element size, capacity and mask, all 0 with no buffer; its
 * buffer, NULL with none; and ld_ringbuf_peek, as PEEK checks it.
 *
 * The heap's calls, against each function's Promises: init makes one
 * lc_heap_allocate, of the capacity times the element size, when it can
 * size the buffer, and none when it cannot; destroy one lc_heap_free, of
 * the buffer when there is one; every other call none. At the end of the
 * input ld_ringbuf_destroy must have freed every block, which
 * LeakSanitizer checks, and the blocks of malloc's of the exact size that
 * push reads from and pop writes to are where ASan stops a read or a write
 * past an element.
 *
 * Not driven, as the header says each traps or is undefined, and a target
 * cannot survive either: a push on a ring with no buffer (a trap, by
 * __builtin_trap()), so PUSH and FILL do nothing then; an init of a ring
 * that has a buffer (the buffer is lost), so INIT and ZERO destroy it
 * first; a broken struct (check traps; tests/test_check.c's death tests
 * write each); a NULL ring, element or out (declared nonnull). Threads are
 * tests/tsan/ringbuf.c's, under ThreadSanitizer; here one thread plays
 * both sides.
 *
 * Known defects of lightdata it allows, by their ids, so the item that
 * fixes one deletes its allowance: none.
 *
 * Input, read with tests/fuzz/fuzz.h: operations until the input ends,
 * each a byte whose value modulo RING_KINDS is its kind, then its
 * arguments, as the functions below read them. The first ring is of
 * 8-byte elements and capacity 4. tests/fuzz/seeds.sh writes inputs of
 * this form.
 */
#define _GNU_SOURCE
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <lightc/assert.h>
#include <lightdata/ringbuf.h>

#include "fuzz.h"
#include "heap.h"

#define TARGET "model_ringbuf"

/* The operation going on, or the last one, for lc_panic_at. */
static const char *operation = "the start";

/* ld_ringbuf_check, and init and destroy under LD_PARANOID, stop the
 * program with lc_panic when an invariant is broken. The lane links no
 * lightc library, whose lc_panic_at ends the process through its own
 * signal code, so the target gives its own: a failure, which names where,
 * in or after which operation, and why. */
void lc_panic_at(const char *file, int line, const char *message) {
    fuzz_fail(TARGET, "lc_panic at %s:%d, in or after %s: %s", file ? file : "?", line, operation,
              message ? message : "panic");
}

#define MAX_OPS 4000
#define MAX_SIZE 100

/* The element sizes a ring is made with. */
static const size_t sizes[] = { 0, 1, 2, 3, 4, 7, 8, 16, 24, 33, 64, MAX_SIZE };
#define SIZES (sizeof sizes / sizeof sizes[0])

enum kind {
    RING_PUSH, RING_POP, RING_PEEK, RING_FILL, RING_DRAIN, RING_CLEAR, RING_INIT, RING_DESTROY, RING_ZERO,
    RING_ADVANCE, RING_HEAP_FAIL,
    RING_KINDS
};

/* The ring, between two words no call may write. */
static struct {
    uint64_t before;
    ld_ringbuf ring;
    uint64_t after;
} guarded;
#define GUARD 0x3c6ef372a54ff53au

/* --- The model --- */

/* The elements, model_count of model_size bytes from slot model_first of
 * model_capacity, round the end. Every buffer the heap gives is at most
 * HEAP_BUDGET bytes, and holds them all. */
static uint8_t model[HEAP_BUDGET];
static size_t model_size, model_capacity, model_count, model_first;
static size_t model_head;       /* pops since init or clear, and ADVANCE's */
static void *model_data;        /* the ring's buffer, or NULL */
static uint64_t next_id;

/* What the last PEEK gave, while no pop came after it. */
static const uint8_t *peeked;
static uint8_t peeked_bytes[MAX_SIZE];

static uint8_t element_byte(uint64_t id, size_t j) {
    uint64_t x = id * 0x9E3779B97F4A7C15u + (uint64_t)j * 0xD1B54A32D192ED03u;
    x ^= x >> 29;
    x *= 0xBF58476D1CE4E5B9u;
    x ^= x >> 32;
    return (uint8_t)x;
}

static uint8_t *model_slot(size_t k) {
    return model + ((model_first + k) % model_capacity) * model_size;
}

/* --- The ring against the model --- */

static void check_ring(const ld_ringbuf *ring, const char *after) {
    ld_ringbuf_check(ring);
    if (guarded.before != GUARD || guarded.after != GUARD)
        fuzz_fail(TARGET, "after %s: a word beside the ring was written", after);
    if (ld_ringbuf_count(ring) != model_count)
        fuzz_fail(TARGET, "after %s: ld_ringbuf_count is %zu, the model holds %zu", after, ld_ringbuf_count(ring),
                  model_count);
    if (ld_ringbuf_is_empty(ring) != (model_count == 0))
        fuzz_fail(TARGET, "after %s: ld_ringbuf_is_empty is %d with %zu elements", after, ld_ringbuf_is_empty(ring),
                  model_count);
    if (ld_ringbuf_is_full(ring) != (model_count == model_capacity))
        fuzz_fail(TARGET, "after %s: ld_ringbuf_is_full is %d with %zu elements of %zu", after, ld_ringbuf_is_full(ring),
                  model_count, model_capacity);
    if (ring->data != model_data || ring->capacity != model_capacity ||
        ring->mask != (model_capacity ? model_capacity - 1 : 0) ||
        ring->element_size != (model_data ? model_size : 0))
        fuzz_fail(TARGET, "after %s: the ring has buffer %p, capacity %zu, mask %zu and element size %zu, "
                  "not %p, %zu, %zu and %zu", after, (void *)ring->data, ring->capacity, ring->mask, ring->element_size,
                  model_data, model_capacity, model_capacity ? model_capacity - 1 : 0, model_data ? model_size : 0);
}

/* --- Operations --- */

/* Push a new element. Gives whether the ring took it. A ring with no
 * buffer is not pushed to: push traps there. */
static bool push(ld_ringbuf *ring, const char *what) {
    if (model_data == NULL) return false;
    uint8_t *block = malloc(model_size);
    if (block == NULL) abort();
    uint64_t id = ++next_id;
    for (size_t j = 0; j < model_size; j++) block[j] = element_byte(id, j);
    heap_count_from();
    lc_result r = ld_ringbuf_push(ring, block);
    if (heap_calls() != 0) fuzz_fail(TARGET, "%s: ld_ringbuf_push made %zu heap calls", what, heap_calls());
    bool took = model_count < model_capacity;
    if (!took) {
        if (r.error != LC_ERR_FULL)
            fuzz_fail(TARGET, "%s: ld_ringbuf_push onto a full ring of %zu gave %d, not LC_ERR_FULL", what, model_capacity,
                      (int)r.error);
    } else {
        if (lc_is_err(r))
            fuzz_fail(TARGET, "%s: ld_ringbuf_push onto %zu elements of %zu failed with %d", what, model_count,
                      model_capacity, (int)r.error);
        memcpy(model_slot(model_count), block, model_size);
        model_count++;
    }
    free(block);
    return took;
}

/* Pop into a block of malloc's. Gives whether there was an element. */
static bool pop(ld_ringbuf *ring, const char *what) {
    if (peeked != NULL && memcmp(peeked, peeked_bytes, model_size) != 0)
        fuzz_fail(TARGET, "%s: what ld_ringbuf_peek gave changed before the next pop", what);
    peeked = NULL;
    size_t size = model_data ? model_size : 1;
    uint8_t *out = malloc(size);
    if (out == NULL) abort();
    memset(out, 0x5a, size);
    heap_count_from();
    bool popped = ld_ringbuf_pop(ring, out);
    if (heap_calls() != 0) fuzz_fail(TARGET, "%s: ld_ringbuf_pop made %zu heap calls", what, heap_calls());
    if (popped != (model_count > 0))
        fuzz_fail(TARGET, "%s: ld_ringbuf_pop of %zu elements gave %d", what, model_count, popped);
    if (!popped) {
        for (size_t j = 0; j < size; j++)
            if (out[j] != 0x5a) fuzz_fail(TARGET, "%s: ld_ringbuf_pop of an empty ring wrote out", what);
    } else {
        if (memcmp(out, model_slot(0), model_size) != 0) {
            fuzz_report(TARGET, "%s: ld_ringbuf_pop did not give the oldest of %zu elements", what, model_count);
            fuzz_print_bytes("popped", out, model_size);
            fuzz_print_bytes("the model's", model_slot(0), model_size);
            fuzz_abort();
        }
        model_first = (model_first + 1) % model_capacity;
        model_count--;
        model_head++;
    }
    free(out);
    return popped;
}

static void peek(const ld_ringbuf *ring) {
    const uint8_t *p = ld_ringbuf_peek(ring);
    if (model_count == 0) {
        if (p != NULL) fuzz_fail(TARGET, "ld_ringbuf_peek of an empty ring is not NULL");
        return;
    }
    const uint8_t *slot = (const uint8_t *)model_data + (model_head & (model_capacity - 1)) * model_size;
    if (p != slot)
        fuzz_fail(TARGET, "ld_ringbuf_peek gave %p, not the slot of the head, %zu, at %p", (const void *)p,
                  model_head & (model_capacity - 1), (const void *)slot);
    if (memcmp(p, model_slot(0), model_size) != 0)
        fuzz_fail(TARGET, "ld_ringbuf_peek did not give the oldest of %zu elements", model_count);
    peeked = p;
    memcpy(peeked_bytes, p, model_size);
}

static void clear(ld_ringbuf *ring) {
    heap_count_from();
    ld_ringbuf_clear(ring);
    if (heap_calls() != 0) fuzz_fail(TARGET, "ld_ringbuf_clear made %zu heap calls", heap_calls());
    model_count = 0;
    model_first = 0;
    model_head = 0;
    peeked = NULL;
}

static void destroy(ld_ringbuf *ring) {
    void *old = model_data;
    heap_count_from();
    ld_ringbuf_destroy(ring);
    if (heap.allocates != 0 || heap.reallocates != 0 || heap.frees > 1 ||
        (old != NULL && (heap.frees != 1 || heap.last_block != old)))
        fuzz_fail(TARGET, "ld_ringbuf_destroy of a buffer at %p made %zu allocations, %zu reallocations and %zu frees, "
                  "the last of %p, not one free of its buffer", old, heap.allocates, heap.reallocates, heap.frees,
                  heap.last_block);
    model_data = NULL;
    model_capacity = model_count = model_first = model_head = 0;
    peeked = NULL;
}

/* A min_capacity for init: small, a power of 2 or one either side, at the
 * heap's budget, at SIZE_MAX / 2 + 1 or one either side, past the most
 * elements whose size in bytes fits in a size_t, or SIZE_MAX. */
static size_t take_capacity(fuzz_input *in, size_t size) {
    uint8_t mode = fuzz_take_u8(in);
    uint16_t v = fuzz_take_u16(in);
    size_t s = size != 0 ? size : 1;
    switch (mode % 6) {
    case 0:  return v % 300;
    case 1:  return ((size_t)1 << (v % 16)) - 1 + (v >> 8) % 3;
    case 2:  return HEAP_BUDGET / s - 1 + v % 3;
    case 3:  return SIZE_MAX / 2 + v % 3;
    case 4:  return SIZE_MAX / s / 2 + 1 + v % 3;
    default: return SIZE_MAX - v % 2;
    }
}

static void init(fuzz_input *in, ld_ringbuf *ring) {
    size_t size = sizes[fuzz_take_u8(in) % SIZES];
    size_t min = take_capacity(in, size);
    destroy(ring);
    check_ring(ring, "the DESTROY of INIT");

    /* What init must do, as the header says. */
    int32_t want = 0;
    size_t capacity = 1, bytes = 0;
    bool sized = false;
    if (size == 0) {
        want = LC_ERR_INVAL;
    } else if (min > SIZE_MAX / 2 + 1) {
        want = LC_ERR_NOMEM;
    } else {
        while (capacity < min) capacity *= 2;
        if (__builtin_mul_overflow(capacity, size, &bytes)) want = LC_ERR_NOMEM;
        else sized = true;
    }
    bool armed = heap.fail_armed;
    if (sized && (armed || bytes > HEAP_BUDGET)) want = LC_ERR_NOMEM;

    heap_count_from();
    lc_result r = ld_ringbuf_init(ring, size, min);
    if (heap.reallocates != 0 || heap.frees != 0 || heap.allocates != (sized ? 1u : 0u) ||
        (sized && heap.last_size != bytes))
        fuzz_fail(TARGET, "ld_ringbuf_init(%zu, %zu) made %zu allocations, the last of %zu bytes, %zu reallocations and "
                  "%zu frees, not %d allocation of %zu bytes", size, min, heap.allocates, heap.last_size,
                  heap.reallocates, heap.frees, sized, bytes);
    if (r.error != want)
        fuzz_fail(TARGET, "ld_ringbuf_init(%zu, %zu) gave %d, not %d", size, min, (int)r.error, (int)want);
    model_size = size;
    if (want == 0) {
        model_data = ring->data;
        model_capacity = capacity;
    }
}

static void zero(ld_ringbuf *ring) {
    destroy(ring);
    check_ring(ring, "the DESTROY of ZERO");
    memset(ring, 0, sizeof *ring);
}

static void advance(fuzz_input *in, ld_ringbuf *ring) {
    size_t back = fuzz_take_u8(in);
    if (model_data == NULL || model_count != 0) return;
    size_t at = SIZE_MAX - back;
    atomic_store_explicit(&ring->head, at, memory_order_relaxed);
    atomic_store_explicit(&ring->tail, at, memory_order_relaxed);
    model_head = at;
    model_first = at % model_capacity;
    peeked = NULL;
}

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size) {
    fuzz_input in = fuzz_input_of(data, size);
    operation = "the start";
    heap.fail_armed = false;
    next_id = 0;
    peeked = NULL;
    guarded.before = guarded.after = GUARD;
    ld_ringbuf *ring = &guarded.ring;
    model_size = 8;
    model_capacity = 4;
    model_count = model_first = model_head = 0;
    if (lc_is_err(ld_ringbuf_init(ring, model_size, model_capacity)))
        fuzz_fail(TARGET, "the first ring, of 8-byte elements and capacity 4, was not made");
    model_data = ring->data;
    check_ring(ring, "the start");
    static const char *const names[RING_KINDS] = {
        "PUSH", "POP", "PEEK", "FILL", "DRAIN", "CLEAR", "INIT", "DESTROY", "ZERO", "ADVANCE", "HEAP_FAIL",
    };

    for (size_t op = 0; op < MAX_OPS && !fuzz_is_done(&in); op++) {
        enum kind kind = (enum kind)(fuzz_take_u8(&in) % RING_KINDS);
        operation = names[kind];
        switch (kind) {
        case RING_PUSH:
            push(ring, "PUSH");
            break;
        case RING_POP:
            pop(ring, "POP");
            break;
        case RING_PEEK:
            peek(ring);
            break;
        case RING_FILL: {
            unsigned n = fuzz_take_u8(&in);
            for (unsigned i = 0; i < n && push(ring, "FILL"); i++) check_ring(ring, "a push of FILL");
            break;
        }
        case RING_DRAIN: {
            unsigned n = fuzz_take_u8(&in);
            for (unsigned i = 0; i < n && pop(ring, "DRAIN"); i++) check_ring(ring, "a pop of DRAIN");
            break;
        }
        case RING_CLEAR:
            clear(ring);
            break;
        case RING_INIT:
            init(&in, ring);
            break;
        case RING_DESTROY:
            destroy(ring);
            break;
        case RING_ZERO:
            zero(ring);
            break;
        case RING_ADVANCE:
            advance(&in, ring);
            break;
        case RING_HEAP_FAIL:
            heap_fail_next();
            break;
        case RING_KINDS:
            break;
        }
        check_ring(ring, names[kind]);
    }
    operation = "the end";
    destroy(ring);
    check_ring(ring, "the last DESTROY");
    heap.fail_armed = false;
    return 0;
}
