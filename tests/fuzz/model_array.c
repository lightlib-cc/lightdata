/*
 * model_array — ld_array against a plain model.
 *
 * The model is the bytes the array's elements should hold, one after the
 * other in a buffer of its own, with their count, their size, and the
 * capacity that <lightdata/array.h> says the buffer has: none until the
 * first growth, then 8 elements, twice as many at each growth of a push
 * or an insert, and for a reserve, doubled from 8 or from the capacity
 * until it holds what the reserve asks. It shares no code with ld_array.
 * The input is a list of operations, each run on both:
 *
 *   PUSH       ld_array_push of an element: a new one, in a block of
 *              malloc's of its exact size, freed after the call; one of
 *              the array's own; or the bytes at any offset of its buffer,
 *              on a slot's edge or across two, live or past the count, as
 *              the header allows. The new last element must hold what the
 *              element held when push was called, and push must give it.
 *   POP        ld_array_pop into a block of malloc's, or into the array's
 *              own buffer at any offset, the slot popped among them: when
 *              the array is empty, false, with out as it was; else true,
 *              and out holds what the last element held.
 *   GET        ld_array_get of an index below the count, at it, past it,
 *              or near SIZE_MAX: the element, or NULL from the count on.
 *   INSERT     ld_array_insert, at such an index, of such an element: the
 *              elements from the index on move up a slot, and the new one
 *              holds what the element held when insert was called.
 *   REMOVE     ld_array_remove at such an index.
 *   RESERVE    ld_array_reserve of a capacity at most the array's, past
 *              it, at the heap's budget, or one whose size in bytes does
 *              not fit in a size_t, or that doubling from 8 cannot reach.
 *   CLEAR      ld_array_clear: no elements, and the buffer kept.
 *   FILL       up to 255 pushes of new elements in a row.
 *   DESTROY    ld_array_destroy, then the array used again, empty and with
 *              no buffer, as the header says it may be.
 *   CREATE     ld_array_destroy, then ld_array_create of another size,
 *              of 0 to 129 bytes: 0 bytes, which push, insert and reserve
 *              refuse; 72 and 129, more than the 64 bytes insert swaps
 *              through at a time.
 *   HEAP_FAIL  the heap refuses its next allocation.
 *
 * Each error a call may give, against the model's: LC_ERR_INVAL for an
 * index out of range (insert past the count, remove at it or past it) and
 * for elements of size 0 (push, insert and reserve, before any index or
 * growth); LC_ERR_NOMEM when the buffer cannot grow, as its size in bytes
 * does not fit in a size_t, as doubling cannot reach what is asked, or as
 * the heap refuses it: tests/fuzz/heap.h's, which refuses any block above
 * HEAP_BUDGET bytes and the one after HEAP_FAIL. After an error the array
 * must be as it was: its buffer, capacity, count and elements.
 *
 * After each operation the array must keep its invariants: ld_array_check,
 * the array's own checker, must return, which the lane's LD_PARANOID also
 * calls as each call that may change the array returns. And it must match
 * the model: ld_array_count, ld_array_is_empty, the element size, the
 * capacity, ld_array_data, which is NULL with no buffer and moves only
 * when the buffer grows, the bytes of every element, and ld_array_get at
 * 0, at the last element, at the count and at SIZE_MAX.
 *
 * The heap's calls, against each function's Promises: create, pop, get,
 * insert and remove out of range, clear and the observers make none;
 * push, insert and reserve make none unless they grow, and then one
 * lc_heap_reallocate of the buffer to the size the new capacity needs,
 * or none when that size does not fit in a size_t; destroy makes one
 * lc_heap_free, of the buffer when there is one. At the end of the input
 * ld_array_destroy must have freed every block, which LeakSanitizer
 * checks, and each element read from or popped into a block of malloc's
 * of the exact size is where ASan stops a read or a write past it.
 *
 * Not driven, as a target cannot survive it or it is undefined: a NULL
 * arr, element or out (declared nonnull); a broken struct, which only a
 * stray write into the array's fields makes, and which check traps on
 * (tests/test_check.c's death tests write each). No other misuse of the
 * array traps. One thread only: the header allows others only to read.
 *
 * Known defects of lightdata it allows, by their ids, so the item that
 * fixes one deletes its allowance: none.
 *
 * Input, read with tests/fuzz/fuzz.h: operations until the input ends,
 * each a byte whose value modulo ARR_KINDS is its kind, then its
 * arguments, as the functions below read them. The first array is of
 * 8-byte elements. tests/fuzz/seeds.sh writes inputs of this form.
 */
#define _GNU_SOURCE
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <lightc/assert.h>
#include <lightdata/array.h>

#include "fuzz.h"
#include "heap.h"

#define TARGET "model_array"

/* The operation going on, or the last one, for lc_panic_at. */
static const char *operation = "the start";

/* ld_array_check stops the program with lc_panic when an invariant is
 * broken. The lane links no lightc library, whose lc_panic_at ends the
 * process through its own signal code, so the target gives its own: a
 * failure, which names where, in or after which operation, and why. */
void lc_panic_at(const char *file, int line, const char *message) {
    fuzz_fail(TARGET, "lc_panic at %s:%d, in or after %s: %s", file ? file : "?", line, operation,
              message ? message : "panic");
}

#define MAX_OPS 2000
#define MAX_FILLS 16
#define MAX_SIZE 129

/* The element sizes an array is made with. */
static const size_t sizes[] = { 0, 1, 2, 3, 4, 5, 7, 8, 12, 16, 24, 33, 64, 72, 100, MAX_SIZE };
#define SIZES (sizeof sizes / sizeof sizes[0])

enum kind {
    ARR_PUSH, ARR_POP, ARR_GET, ARR_INSERT, ARR_REMOVE, ARR_RESERVE, ARR_CLEAR, ARR_FILL,
    ARR_DESTROY, ARR_CREATE, ARR_HEAP_FAIL,
    ARR_KINDS
};

/* --- The model --- */

/* The elements' bytes, model_count of model_size each. Every buffer the
 * heap gives is at most HEAP_BUDGET bytes, and holds them all. */
static uint8_t model[HEAP_BUDGET];
static size_t model_count, model_size, model_capacity;
/* Where the array's buffer is: NULL with none, and moved only by a growth. */
static void *model_data;
static uint64_t next_id;

/* Byte j of the element numbered id: every new element differs from the
 * others, so one copied from the wrong place shows. */
static uint8_t element_byte(uint64_t id, size_t j) {
    uint64_t x = id * 0x9E3779B97F4A7C15u + (uint64_t)j * 0xD1B54A32D192ED03u;
    x ^= x >> 29;
    x *= 0xBF58476D1CE4E5B9u;
    x ^= x >> 32;
    return (uint8_t)x;
}

static void new_element(uint8_t *out, size_t size) {
    uint64_t id = ++next_id;
    for (size_t j = 0; j < size; j++) out[j] = element_byte(id, j);
}

/* What a call that must hold min elements does to the buffer, as the
 * header says: it grows when min is above the capacity, to 8 elements or
 * the capacity, doubled until it holds min; that is possible when the
 * doubling stays within a size_t and the size in bytes fits in one. */
typedef struct {
    bool grows;
    bool possible;
    size_t capacity;    /* when possible */
    size_t bytes;       /* when possible: capacity * model_size */
} growth;

static growth growth_to(size_t min) {
    growth g = { .grows = min > model_capacity, .possible = true, .capacity = model_capacity };
    if (!g.grows) return g;
    size_t c = model_capacity != 0 ? model_capacity : 8;
    while (c < min) {
        if (c > SIZE_MAX / 2) {
            g.possible = false;
            return g;
        }
        c *= 2;
    }
    if (__builtin_mul_overflow(c, model_size, &g.bytes)) {
        g.possible = false;
        return g;
    }
    g.capacity = c;
    return g;
}

/* The heap's calls of a push, an insert or a reserve that had elements
 * of a size above 0 and an index in range, whose growth is g, the heap
 * having been armed to fail as armed says, and the buffer at old. Gives
 * whether the call must succeed. */
static bool expect_growth(const char *what, const growth *g, bool armed, const void *old) {
    if (!g->grows) {
        if (heap_calls() != 0)
            fuzz_fail(TARGET, "%s, which needs no growth, made %zu heap calls", what, heap_calls());
        return true;
    }
    if (heap.allocates != 0 || heap.frees != 0)
        fuzz_fail(TARGET, "%s called the heap other than to reallocate its buffer: %zu allocations, %zu frees",
                  what, heap.allocates, heap.frees);
    if (!g->possible) {
        if (heap.reallocates > 1)
            fuzz_fail(TARGET, "%s, whose buffer cannot be had, made %zu reallocations", what, heap.reallocates);
        return false;
    }
    if (heap.reallocates != 1 || heap.last_block != old || heap.last_size != g->bytes)
        fuzz_fail(TARGET, "%s's growth to %zu elements of %zu bytes made %zu reallocations, the last of %p to %zu bytes, "
                  "not one of %p to %zu", what, g->capacity, model_size, heap.reallocates, heap.last_block,
                  heap.last_size, old, g->bytes);
    return !armed && g->bytes <= HEAP_BUDGET;
}

/* --- The array against the model --- */

static void check_array(const ld_array *arr, const char *after) {
    ld_array_check(arr);
    if (ld_array_count(arr) != model_count)
        fuzz_fail(TARGET, "after %s: ld_array_count is %zu, the model holds %zu", after, ld_array_count(arr), model_count);
    if (ld_array_is_empty(arr) != (model_count == 0))
        fuzz_fail(TARGET, "after %s: ld_array_is_empty is %d with %zu elements", after, ld_array_is_empty(arr), model_count);
    if (arr->element_size != model_size)
        fuzz_fail(TARGET, "after %s: the element size is %zu, not %zu", after, arr->element_size, model_size);
    if (arr->capacity != model_capacity)
        fuzz_fail(TARGET, "after %s: the capacity is %zu, not %zu", after, arr->capacity, model_capacity);
    uint8_t *data = ld_array_data(arr);
    if (data != model_data)
        fuzz_fail(TARGET, "after %s: ld_array_data is %p, not %p: the buffer moved, or is there or not as it should not be",
                  after, (void *)data, model_data);
    if (model_count > 0) {
        size_t size = model_size;
        if (memcmp(data, model, model_count * size) != 0) {
            size_t i = 0;
            while (memcmp(data + i * size, model + i * size, size) == 0) i++;
            fuzz_report(TARGET, "after %s: element %zu of %zu differs from the model's", after, i, model_count);
            fuzz_print_bytes("the array's", data + i * size, size);
            fuzz_print_bytes("the model's", model + i * size, size);
            fuzz_abort();
        }
        if (ld_array_get(arr, 0) != data || ld_array_get(arr, model_count - 1) != data + (model_count - 1) * size)
            fuzz_fail(TARGET, "after %s: ld_array_get of the first or the last element is not where it is", after);
    }
    if (ld_array_get(arr, model_count) != NULL || ld_array_get(arr, SIZE_MAX) != NULL)
        fuzz_fail(TARGET, "after %s: ld_array_get at the count %zu or at SIZE_MAX is not NULL", after, model_count);
}

/* --- Arguments --- */

/* An element for push or insert, and the bytes it holds as the call
 * starts: a new one in a block of malloc's of its exact size, element i
 * of the array, or the bytes at any offset of the array's buffer. */
typedef struct {
    const void *ptr;
    uint8_t bytes[MAX_SIZE];
    uint8_t *block;     /* the block of malloc's it is in, or NULL */
    char where[64];
} source;

static void take_source(fuzz_input *in, const ld_array *arr, source *src) {
    uint8_t spec = fuzz_take_u8(in);
    size_t size = model_size, span = model_capacity * model_size;
    src->block = NULL;
    if (spec % 4 == 2 && model_count > 0) {
        size_t i = fuzz_take_u16(in) % model_count;
        src->ptr = (const uint8_t *)ld_array_data(arr) + i * size;
        memcpy(src->bytes, model + i * size, size);
        snprintf(src->where, sizeof src->where, "element %zu of the array", i);
    } else if (spec % 4 == 3 && size > 0 && span >= size) {
        size_t off = fuzz_take_u32(in) % (span - size + 1);
        src->ptr = (const uint8_t *)ld_array_data(arr) + off;
        memcpy(src->bytes, src->ptr, size);
        snprintf(src->where, sizeof src->where, "the bytes at offset %zu of the buffer", off);
    } else {
        src->block = malloc(size != 0 ? size : 1);
        if (src->block == NULL) abort();
        new_element(src->block, size);
        memcpy(src->bytes, src->block, size);
        src->ptr = src->block;
        snprintf(src->where, sizeof src->where, "a new element");
    }
}

/* An index: below the count, at it or just past it, or near SIZE_MAX. */
static size_t take_index(fuzz_input *in) {
    uint8_t mode = fuzz_take_u8(in);
    uint16_t v = fuzz_take_u16(in);
    switch (mode % 4) {
    case 0:
    case 1:
        return model_count != 0 ? v % model_count : 0;
    case 2:
        return model_count + v % 3;
    default:
        return SIZE_MAX - v % 3;
    }
}

/* A capacity for reserve: small, past the array's, at the heap's budget,
 * at the most elements whose size in bytes fits in a size_t, past half of
 * SIZE_MAX, or at SIZE_MAX; each a few either side. */
static size_t take_capacity(fuzz_input *in) {
    uint8_t mode = fuzz_take_u8(in);
    uint32_t v = fuzz_take_u32(in);
    size_t size = model_size != 0 ? model_size : 1;
    switch (mode % 6) {
    case 0:  return v % 64;
    case 1:  return model_capacity + v % 1024;
    case 2:  return HEAP_BUDGET / size - 2 + v % 5;
    case 3:  return SIZE_MAX / size - 2 + v % 5;
    case 4:  return SIZE_MAX / 2 - 2 + v % 5;
    default: return SIZE_MAX - v % 4;
    }
}

/* --- Operations --- */

/* Push src, as PUSH and FILL do. Gives whether it succeeded. */
static bool push(ld_array *arr, const source *src, const char *what) {
    growth g = growth_to(model_count + 1);
    bool armed = heap.fail_armed;
    heap_count_from();
    lc_result_ptr r = ld_array_push(arr, src->ptr);
    if (model_size == 0) {
        if (r.error != LC_ERR_INVAL || heap_calls() != 0)
            fuzz_fail(TARGET, "%s: ld_array_push of elements of size 0 gave %d, with %zu heap calls, not LC_ERR_INVAL",
                      what, (int)r.error, heap_calls());
        return false;
    }
    if (!expect_growth(what, &g, armed, model_data)) {
        if (r.error != LC_ERR_NOMEM)
            fuzz_fail(TARGET, "%s: ld_array_push, whose buffer cannot grow to %zu elements, gave %d, not LC_ERR_NOMEM",
                      what, model_count + 1, (int)r.error);
        return false;
    }
    if (lc_ptr_is_err(r))
        fuzz_fail(TARGET, "%s: ld_array_push of %s failed with %d", what, src->where, (int)r.error);
    if (g.grows) {
        model_capacity = g.capacity;
        model_data = ld_array_data(arr);
    }
    memcpy(model + model_count * model_size, src->bytes, model_size);
    model_count++;
    if (r.value != (uint8_t *)model_data + (model_count - 1) * model_size)
        fuzz_fail(TARGET, "%s: ld_array_push gave %p, not its new last element", what, r.value);
    return true;
}

static void pop(fuzz_input *in, ld_array *arr) {
    uint8_t spec = fuzz_take_u8(in);
    size_t size = model_size, span = model_capacity * model_size;
    uint8_t *block = NULL, *out;
    size_t off = SIZE_MAX;
    if ((spec & 1) && size > 0 && span >= size) {
        off = fuzz_take_u32(in) % (span - size + 1);
        out = (uint8_t *)ld_array_data(arr) + off;
    } else {
        block = malloc(size != 0 ? size : 1);
        if (block == NULL) abort();
        memset(block, 0x5a, size != 0 ? size : 1);
        out = block;
    }
    uint8_t before[MAX_SIZE], last[MAX_SIZE];
    memcpy(before, out, size);
    heap_count_from();
    bool popped = ld_array_pop(arr, out);
    if (heap_calls() != 0) fuzz_fail(TARGET, "ld_array_pop made %zu heap calls", heap_calls());
    if (popped != (model_count > 0))
        fuzz_fail(TARGET, "ld_array_pop of %zu elements gave %d", model_count, popped);
    if (!popped) {
        if (memcmp(out, before, size) != 0) fuzz_fail(TARGET, "ld_array_pop of an empty array wrote out");
    } else {
        model_count--;
        memcpy(last, model + model_count * size, size);
        if (memcmp(out, last, size) != 0)
            fuzz_fail(TARGET, "ld_array_pop into %s %zu did not give the last element",
                      off != SIZE_MAX ? "the buffer, at offset" : "a block, of size", off != SIZE_MAX ? off : size);
        /* out in the buffer: what of it lies over the elements left holds
         * the element popped. */
        size_t live = model_count * size;
        if (off != SIZE_MAX && off < live) memcpy(model + off, last, size < live - off ? size : live - off);
    }
    free(block);
}

static void get(fuzz_input *in, const ld_array *arr) {
    size_t i = take_index(in);
    uint8_t *p = ld_array_get(arr, i);
    if (i >= model_count) {
        if (p != NULL) fuzz_fail(TARGET, "ld_array_get(%zu) of %zu elements is not NULL", i, model_count);
        return;
    }
    if (p != (uint8_t *)model_data + i * model_size || memcmp(p, model + i * model_size, model_size) != 0)
        fuzz_fail(TARGET, "ld_array_get(%zu) of %zu elements is not the element", i, model_count);
}

static void insert(fuzz_input *in, ld_array *arr) {
    size_t i = take_index(in);
    source src;
    take_source(in, arr, &src);
    bool valid = model_size != 0 && i <= model_count;
    growth g = growth_to(model_count + 1);
    bool armed = heap.fail_armed;
    heap_count_from();
    lc_result_ptr r = ld_array_insert(arr, i, src.ptr);
    if (!valid) {
        if (r.error != LC_ERR_INVAL || heap_calls() != 0)
            fuzz_fail(TARGET, "ld_array_insert at %zu of %zu elements of size %zu gave %d, with %zu heap calls, "
                      "not LC_ERR_INVAL", i, model_count, model_size, (int)r.error, heap_calls());
    } else if (!expect_growth("INSERT", &g, armed, model_data)) {
        if (r.error != LC_ERR_NOMEM)
            fuzz_fail(TARGET, "ld_array_insert, whose buffer cannot grow to %zu elements, gave %d, not LC_ERR_NOMEM",
                      model_count + 1, (int)r.error);
    } else {
        if (lc_ptr_is_err(r))
            fuzz_fail(TARGET, "ld_array_insert at %zu of %zu elements, of %s, failed with %d", i, model_count, src.where,
                      (int)r.error);
        if (g.grows) {
            model_capacity = g.capacity;
            model_data = ld_array_data(arr);
        }
        size_t size = model_size;
        memmove(model + (i + 1) * size, model + i * size, (model_count - i) * size);
        memcpy(model + i * size, src.bytes, size);
        model_count++;
        if (r.value != (uint8_t *)model_data + i * size)
            fuzz_fail(TARGET, "ld_array_insert at %zu gave %p, not the element inserted", i, r.value);
        if (memcmp(r.value, src.bytes, size) != 0) {
            fuzz_report(TARGET, "ld_array_insert at %zu of %zu elements, of %s, did not copy its bytes", i,
                        model_count - 1, src.where);
            fuzz_print_bytes("inserted", r.value, size);
            fuzz_print_bytes("its element's", src.bytes, size);
            fuzz_abort();
        }
    }
    free(src.block);
}

static void remove_at(fuzz_input *in, ld_array *arr) {
    size_t i = take_index(in);
    heap_count_from();
    lc_result r = ld_array_remove(arr, i);
    if (heap_calls() != 0) fuzz_fail(TARGET, "ld_array_remove made %zu heap calls", heap_calls());
    if (i >= model_count) {
        if (r.error != LC_ERR_INVAL)
            fuzz_fail(TARGET, "ld_array_remove at %zu of %zu elements gave %d, not LC_ERR_INVAL", i, model_count,
                      (int)r.error);
        return;
    }
    if (lc_is_err(r))
        fuzz_fail(TARGET, "ld_array_remove at %zu of %zu elements failed with %d", i, model_count, (int)r.error);
    size_t size = model_size;
    memmove(model + i * size, model + (i + 1) * size, (model_count - i - 1) * size);
    model_count--;
}

static void reserve(fuzz_input *in, ld_array *arr) {
    size_t min = take_capacity(in);
    growth g = growth_to(min);
    bool armed = heap.fail_armed;
    heap_count_from();
    lc_result r = ld_array_reserve(arr, min);
    if (model_size == 0) {
        if (r.error != LC_ERR_INVAL || heap_calls() != 0)
            fuzz_fail(TARGET, "ld_array_reserve(%zu) of elements of size 0 gave %d, with %zu heap calls, not LC_ERR_INVAL",
                      min, (int)r.error, heap_calls());
        return;
    }
    if (!expect_growth("RESERVE", &g, armed, model_data)) {
        if (r.error != LC_ERR_NOMEM)
            fuzz_fail(TARGET, "ld_array_reserve(%zu) of elements of %zu bytes, which cannot be had, gave %d, "
                      "not LC_ERR_NOMEM", min, model_size, (int)r.error);
        return;
    }
    if (lc_is_err(r))
        fuzz_fail(TARGET, "ld_array_reserve(%zu) of elements of %zu bytes failed with %d", min, model_size, (int)r.error);
    if (g.grows) {
        model_capacity = g.capacity;
        model_data = ld_array_data(arr);
    }
}

static void clear(ld_array *arr) {
    heap_count_from();
    ld_array_clear(arr);
    if (heap_calls() != 0) fuzz_fail(TARGET, "ld_array_clear made %zu heap calls", heap_calls());
    model_count = 0;
}

static void fill(fuzz_input *in, ld_array *arr) {
    unsigned n = fuzz_take_u8(in);
    for (unsigned i = 0; i < n; i++) {
        source src = { .block = NULL };
        uint8_t element[MAX_SIZE + 1];
        new_element(element, model_size);
        memcpy(src.bytes, element, model_size);
        src.ptr = element;
        snprintf(src.where, sizeof src.where, "a new element");
        bool pushed = push(arr, &src, "FILL");
        check_array(arr, "a push of FILL");
        if (!pushed) break;
    }
}

static void destroy(ld_array *arr) {
    void *old = model_data;
    heap_count_from();
    ld_array_destroy(arr);
    if (heap.allocates != 0 || heap.reallocates != 0 || heap.frees > 1 ||
        (old != NULL && (heap.frees != 1 || heap.last_block != old)))
        fuzz_fail(TARGET, "ld_array_destroy of a buffer at %p made %zu allocations, %zu reallocations and %zu frees, "
                  "the last of %p, not one free of its buffer", old, heap.allocates, heap.reallocates, heap.frees,
                  heap.last_block);
    model_count = 0;
    model_capacity = 0;
    model_data = NULL;
}

static ld_array create(fuzz_input *in) {
    size_t size = sizes[fuzz_take_u8(in) % SIZES];
    heap_count_from();
    ld_array arr = ld_array_create(size);
    if (heap_calls() != 0) fuzz_fail(TARGET, "ld_array_create(%zu) made %zu heap calls", size, heap_calls());
    model_size = size;
    return arr;
}

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size) {
    fuzz_input in = fuzz_input_of(data, size);
    operation = "the start";
    heap.fail_armed = false;
    next_id = 0;
    model_count = model_capacity = 0;
    model_data = NULL;
    model_size = 8;
    ld_array arr = ld_array_create(model_size);
    int fills = 0;
    static const char *const names[ARR_KINDS] = {
        "PUSH", "POP", "GET", "INSERT", "REMOVE", "RESERVE", "CLEAR", "FILL", "DESTROY", "CREATE", "HEAP_FAIL",
    };

    for (size_t op = 0; op < MAX_OPS && !fuzz_is_done(&in); op++) {
        enum kind kind = (enum kind)(fuzz_take_u8(&in) % ARR_KINDS);
        operation = names[kind];
        switch (kind) {
        case ARR_PUSH: {
            source src;
            take_source(&in, &arr, &src);
            push(&arr, &src, "PUSH");
            free(src.block);
            break;
        }
        case ARR_POP:
            pop(&in, &arr);
            break;
        case ARR_GET:
            get(&in, &arr);
            break;
        case ARR_INSERT:
            insert(&in, &arr);
            break;
        case ARR_REMOVE:
            remove_at(&in, &arr);
            break;
        case ARR_RESERVE:
            reserve(&in, &arr);
            break;
        case ARR_CLEAR:
            clear(&arr);
            break;
        case ARR_FILL:
            if (++fills > MAX_FILLS) {
                fuzz_take_u8(&in);
                break;
            }
            fill(&in, &arr);
            break;
        case ARR_DESTROY:
            destroy(&arr);
            break;
        case ARR_CREATE:
            destroy(&arr);
            check_array(&arr, "the DESTROY of CREATE");
            arr = create(&in);
            break;
        case ARR_HEAP_FAIL:
            heap_fail_next();
            break;
        case ARR_KINDS:
            break;
        }
        check_array(&arr, names[kind]);
    }
    operation = "the end";
    destroy(&arr);
    check_array(&arr, "the last DESTROY");
    heap.fail_armed = false;
    return 0;
}
