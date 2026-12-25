/*
 * model_sort — ld_sort against glibc's qsort_r, and against comparisons
 * that follow no order.
 *
 * <lightdata/sort.h> promises, for count elements of size bytes and any
 * compare: no more than 2 n log2 n + 2 n calls of compare, for n = count;
 * reads and writes of the array alone, at any alignment of base; elements
 * moved only by swapping them, so that the array holds the same elements
 * after the sort, whatever compare answers; and, when compare's answers
 * are of one order, a strict weak ordering, the array in that order.
 * With count 0 or 1, or size 0, it reads and writes nothing and does not
 * call compare, and base may be NULL. Each operation of the input is one
 * sort, checked for each of these:
 *
 *   SORT       a comparison of one order: memcmp of the whole element,
 *              or the reverse; its first byte or its last; its first byte
 *              modulo 2 to 8, which puts many elements in one class; one
 *              that says every two are equal; and memcmp's sign as
 *              INT32_MIN and INT32_MAX, of which only the sign counts.
 *              The array after must hold the elements it held, each pair
 *              beside the other in order, and each element of the order's
 *              class of the one at its place in qsort_r's sort of the same
 *              elements, the oracle.
 *   CHAOS      a comparison of no order: answers from a generator the
 *              input seeds; rock, paper and scissors, which is not
 *              transitive; a before b and b before a, for every pair, or
 *              after both ways; an element before itself; and memcmp's
 *              order turned round after a number of calls the input says.
 *              The array after must hold the elements it held.
 *   NOTHING    count 0 or 1, or size 0, with a count or a size as large as
 *              SIZE_MAX, and base NULL or an array: compare must not be
 *              called, and nothing written.
 *
 * For SORT and CHAOS, the elements are of 1 to 100 bytes, up to
 * SMALL_COUNT of them or, when the count's two high bits are set, as many
 * as fit in MAX_BYTES, up to MAX_COUNT, and laid out as the input says: bytes of
 * the input, in order, in reverse order, all equal, a few values repeated,
 * rising then falling, or in order with a few swapped; base is 0 to 15
 * bytes past a 16-byte boundary. Every sort's compare checks that it is
 * given the context the sort was, and two elements of the array, each at
 * a multiple of size from base, and counts its calls; past the bound, the
 * sort fails at once. The array lies between two guards of GUARD bytes each, in one
 * block of malloc's, that must be as they were after the sort, so a write
 * just outside the array shows, and ASan stops one further out. That the
 * array holds the elements it held is checked by sorting a copy of it
 * before and one after by memcmp, with qsort, and comparing the two.
 *
 * The header also bounds the swaps, at n log2 n + 2 n, and the stack; a
 * target sees neither, and checks neither.
 *
 * Not driven, as the header says each traps: a count and a size whose
 * product does not fit in a size_t, and a NULL base with elements to
 * order. Nor a compare that writes to the array, or a NULL compare, which
 * are undefined.
 *
 * Known defects of lightdata it allows, by their ids, so the item that
 * fixes one deletes its allowance: none.
 *
 * At exit it prints to stderr the most comparisons a sort made, as a
 * fraction of the bound, of each kind, so a run over the corpus shows how
 * near the bound it came.
 *
 * Input, read with tests/fuzz/fuzz.h: sorts until the input ends, at most
 * MAX_SORTS, each a byte whose value modulo SORT_KINDS is its kind, then
 * its arguments, as the functions below read them. tests/fuzz/seeds.sh
 * writes inputs of this form.
 */
#define _GNU_SOURCE
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <lightdata/sort.h>

#include "fuzz.h"

#define TARGET "model_sort"

#define MAX_SORTS 16
#define MAX_COUNT 1024
#define SMALL_COUNT 40
#define MAX_BYTES (16 * 1024)
#define GUARD 64

static const size_t sizes[] = { 1, 2, 3, 4, 5, 7, 8, 9, 12, 15, 16, 17, 24, 31, 32, 33, 64, 100 };
#define SIZES (sizeof sizes / sizeof sizes[0])

enum kind { SORT_ORDERED, SORT_CHAOS, SORT_NOTHING, SORT_KINDS };

/* The comparisons of one order, and those of none. */
enum order { BY_BYTES, BY_BYTES_REVERSED, BY_FIRST, BY_LAST, BY_CLASS, BY_NOTHING, BY_EXTREMES, ORDERS };
enum chaos { BY_CHANCE, BY_ROCK, ALL_BEFORE, ALL_AFTER, SELF_BEFORE, TURNING, CHAOSES };

static const char *const order_names[ORDERS] = {
    "memcmp", "memcmp reversed", "the first byte", "the last byte", "the first byte's class", "all equal",
    "memcmp as INT32_MIN and INT32_MAX",
};
static const char *const chaos_names[CHAOSES] = {
    "answers by chance", "rock, paper and scissors", "a before b both ways", "a after b both ways",
    "each before itself", "memcmp turning round",
};

/* What compare is given as its context. */
typedef struct {
    uint64_t magic;     /* SORTING, to see that compare is given this */
    const uint8_t *base;
    size_t count, size;
    bool ordered;
    int kind;           /* an order or a chaos */
    unsigned param;     /* BY_CLASS's modulus, TURNING's calls before it turns */
    uint64_t state;     /* BY_CHANCE's generator */
    size_t calls;
    size_t bound;       /* the most calls the header allows */
} sorting;
#define SORTING 0x736f7274696e6721u

/* The sign of a's order against b's, under one of the orders. */
static int32_t in_order(int kind, unsigned param, const uint8_t *a, const uint8_t *b, size_t size) {
    int c;
    switch (kind) {
    case BY_BYTES:          c = memcmp(a, b, size); break;
    case BY_BYTES_REVERSED: c = memcmp(b, a, size); break;
    case BY_FIRST:          c = (int)a[0] - (int)b[0]; break;
    case BY_LAST:           c = (int)a[size - 1] - (int)b[size - 1]; break;
    case BY_CLASS:          c = (int)(a[0] % param) - (int)(b[0] % param); break;
    case BY_EXTREMES:
        c = memcmp(a, b, size);
        return c < 0 ? INT32_MIN : c > 0 ? INT32_MAX : 0;
    default:                c = 0; break;
    }
    return c < 0 ? -1 : c > 0 ? 1 : 0;
}

static uint64_t next_chance(uint64_t *state) {
    uint64_t x = *state += 0x9E3779B97F4A7C15u;
    x = (x ^ (x >> 30)) * 0xBF58476D1CE4E5B9u;
    x = (x ^ (x >> 27)) * 0x94D049BB133111EBu;
    return x ^ (x >> 31);
}

/* What ld_sort calls: checks its arguments, counts the call, and answers. */
static int32_t compare(const void *a, const void *b, void *context) {
    sorting *s = context;
    const uint8_t *x = a, *y = b;
    if (s == NULL || s->magic != SORTING) fuzz_fail(TARGET, "compare was given context %p, not the sort's", context);
    size_t span = s->count * s->size;
    if (x < s->base || y < s->base || (size_t)(x - s->base) >= span || (size_t)(y - s->base) >= span ||
        (size_t)(x - s->base) % s->size != 0 || (size_t)(y - s->base) % s->size != 0)
        fuzz_fail(TARGET, "compare was given %p and %p, not two elements of the array of %zu of %zu bytes at %p", a, b,
                  s->count, s->size, (const void *)s->base);
    if (++s->calls > s->bound)
        fuzz_fail(TARGET, "ld_sort of %zu elements of %zu bytes, by %s, called compare more than %zu times, its bound",
                  s->count, s->size, s->ordered ? order_names[s->kind] : chaos_names[s->kind], s->bound);
    if (s->ordered) return in_order(s->kind, s->param, x, y, s->size);
    switch (s->kind) {
    case BY_CHANCE:
        return (int32_t)(next_chance(&s->state) % 3) - 1;
    case BY_ROCK: {
        int d = ((int)(x[0] % 3) - (int)(y[0] % 3) + 3) % 3;
        return d == 0 ? 0 : d == 1 ? 1 : -1;
    }
    case ALL_BEFORE:
        return -1;
    case ALL_AFTER:
        return 1;
    case SELF_BEFORE: {
        int c = memcmp(x, y, s->size);
        return c <= 0 ? -1 : 1;
    }
    default: {
        int c = memcmp(x, y, s->size);
        if (s->calls > s->param) c = -c;
        return c < 0 ? -1 : c > 0 ? 1 : 0;
    }
    }
}

/* --- The oracle: glibc's qsort_r, and qsort by bytes --- */

typedef struct {
    int kind;
    unsigned param;
    size_t size;
} oracle_order;

static int oracle_compare(const void *a, const void *b, void *context) {
    const oracle_order *o = context;
    return in_order(o->kind, o->param, a, b, o->size);
}

static size_t bytes_size;

static int by_bytes(const void *a, const void *b) {
    return memcmp(a, b, bytes_size);
}

/* --- Arrays --- */

/* The most calls of compare the header allows for n elements:
 * 2 n log2 n + 2 n. */
static size_t bound_of(size_t n) {
    if (n < 2) return 0;
    return (size_t)floor(2.0 * (double)n * log2((double)n)) + 2 * n;
}

/* The elements, laid out as the input says: key bytes from the top, so
 * that the order of the keys is memcmp's of their bytes, then the
 * element's index, so that elements of one key differ but in ALL_EQUAL. */
enum layout { FROM_INPUT, RISING, FALLING, ALL_EQUAL, FEW_VALUES, PIPE, NEARLY_RISING, LAYOUTS };

static void lay_out(fuzz_input *in, uint8_t *array, size_t count, size_t size) {
    uint8_t layout = fuzz_take_u8(in) % LAYOUTS;
    uint8_t few = fuzz_take_u8(in) % 7 + 2;
    if (layout == FROM_INPUT) {
        size_t got;
        const uint8_t *bytes = fuzz_take_bytes(in, count * size, &got);
        memset(array, 0, count * size);
        memcpy(array, bytes, got);
        return;
    }
    for (size_t i = 0; i < count; i++) {
        uint32_t key;
        switch (layout) {
        case RISING:     key = (uint32_t)i; break;
        case FALLING:    key = (uint32_t)(count - 1 - i); break;
        case FEW_VALUES: key = (uint32_t)((i * 2654435761u) % few); break;
        case PIPE:       key = (uint32_t)(i < count / 2 ? i : count - 1 - i); break;
        default:         key = (uint32_t)i; break;
        }
        uint8_t *e = array + i * size;
        if (layout == ALL_EQUAL) {
            memset(e, 0x41, size);
            continue;
        }
        /* The key scaled to 32 bits and written from the top byte, so
         * that in fewer bytes its order holds, with ties. */
        uint64_t scaled = count > 1 ? (uint64_t)key * 0xFFFFFFFFu / (count - 1) : 0;
        if (layout == FEW_VALUES) scaled = (uint64_t)key * 0xFFFFFFFFu / few;
        for (size_t j = 0; j < size; j++) {
            if (j < 4) e[j] = (uint8_t)(scaled >> (24 - 8 * j));
            else e[j] = (uint8_t)(i >> (8 * ((j - 4) % 4)));
        }
    }
    if (layout == NEARLY_RISING) {
        unsigned swaps = few;
        for (unsigned k = 0; k < swaps && count > 1; k++) {
            size_t a = fuzz_take_u16(in) % count, b = fuzz_take_u16(in) % count;
            for (size_t j = 0; j < size; j++) {
                uint8_t t = array[a * size + j];
                array[a * size + j] = array[b * size + j];
                array[b * size + j] = t;
            }
        }
    }
}

/* The most compare calls each kind of sort has made, as a fraction of its
 * bound, over the run. */
static double most_ordered, most_chaos;
static size_t sorts_ordered, sorts_chaos;

static void sort(fuzz_input *in, bool ordered) {
    sorting s = { .magic = SORTING, .ordered = ordered };
    s.kind = fuzz_take_u8(in) % (ordered ? ORDERS : CHAOSES);
    uint8_t param = fuzz_take_u8(in);
    s.param = ordered ? param % 7 + 2 : (unsigned)param * 8;
    s.state = fuzz_take_u64(in);
    s.size = sizes[fuzz_take_u8(in) % SIZES];
    size_t most = MAX_BYTES / s.size < MAX_COUNT ? MAX_BYTES / s.size : MAX_COUNT;
    uint16_t count = fuzz_take_u16(in);
    s.count = (count & 0xC000) == 0xC000 ? (count & 0x3fff) % (most + 1) : count % (SMALL_COUNT + 1);
    size_t skew = fuzz_take_u8(in) % 16;
    s.bound = bound_of(s.count);
    size_t span = s.count * s.size;

    uint8_t *block = aligned_alloc(16, (GUARD + 16 + span + GUARD + 15) / 16 * 16);
    uint8_t *before = malloc(span + 1), *after = malloc(span + 1);
    if (block == NULL || before == NULL || after == NULL) abort();
    uint8_t *base = block + GUARD + skew;
    for (size_t i = 0; i < GUARD + skew; i++) block[i] = (uint8_t)(0xA5 ^ i);
    for (size_t i = 0; i < GUARD; i++) base[span + i] = (uint8_t)(0x5A ^ i);
    lay_out(in, base, s.count, s.size);
    memcpy(before, base, span);
    s.base = base;

    ld_sort(base, s.count, s.size, compare, &s);

    const char *how = ordered ? order_names[s.kind] : chaos_names[s.kind];
    for (size_t i = 0; i < GUARD + skew; i++)
        if (block[i] != (uint8_t)(0xA5 ^ i))
            fuzz_fail(TARGET, "ld_sort of %zu elements of %zu bytes, by %s, wrote %zu bytes before the array", s.count,
                      s.size, how, GUARD + skew - i);
    for (size_t i = 0; i < GUARD; i++)
        if (base[span + i] != (uint8_t)(0x5A ^ i))
            fuzz_fail(TARGET, "ld_sort of %zu elements of %zu bytes, by %s, wrote byte %zu past the array", s.count, s.size,
                      how, i);
    if (s.count < 2 && s.calls != 0)
        fuzz_fail(TARGET, "ld_sort of %zu elements called compare %zu times", s.count, s.calls);

    /* The same elements: both sorted by their bytes are the same. */
    memcpy(after, base, span);
    bytes_size = s.size;
    qsort(before, s.count, s.size, by_bytes);
    qsort(after, s.count, s.size, by_bytes);
    if (memcmp(before, after, span) != 0) {
        size_t i = 0;
        while (memcmp(before + i * s.size, after + i * s.size, s.size) == 0) i++;
        fuzz_report(TARGET, "ld_sort of %zu elements of %zu bytes, by %s, did not give back the elements it was given: "
                    "sorted by their bytes, the two differ at element %zu", s.count, s.size, how, i);
        fuzz_print_bytes("given", before + i * s.size, s.size);
        fuzz_print_bytes("given back", after + i * s.size, s.size);
        fuzz_abort();
    }

    if (ordered) {
        /* In order, pair by pair; and of the class of the oracle's
         * element at each place. */
        for (size_t i = 1; i < s.count; i++)
            if (in_order(s.kind, s.param, base + (i - 1) * s.size, base + i * s.size, s.size) > 0)
                fuzz_fail(TARGET, "ld_sort of %zu elements of %zu bytes, by %s, left element %zu after element %zu",
                          s.count, s.size, how, i - 1, i);
        oracle_order o = { s.kind, s.param, s.size };
        memcpy(after, before, span);
        qsort_r(after, s.count, s.size, oracle_compare, &o);
        for (size_t i = 0; i < s.count; i++)
            if (in_order(s.kind, s.param, base + i * s.size, after + i * s.size, s.size) != 0)
                fuzz_fail(TARGET, "ld_sort of %zu elements of %zu bytes, by %s, put at place %zu an element of another "
                          "class than qsort_r's", s.count, s.size, how, i);
    }

    if (s.bound > 0) {
        double used = (double)s.calls / (double)s.bound;
        if (ordered) {
            sorts_ordered++;
            if (used > most_ordered) most_ordered = used;
        } else {
            sorts_chaos++;
            if (used > most_chaos) most_chaos = used;
        }
    }
    free(block);
    free(before);
    free(after);
}

/* Count 0 or 1, or size 0: nothing to order. */
static void sort_nothing(fuzz_input *in) {
    uint8_t spec = fuzz_take_u8(in);
    static const size_t counts[] = { 0, 1, 2, 1000, SIZE_MAX };
    static const size_t nothing_sizes[] = { 0, 1, 8, SIZE_MAX / 2, SIZE_MAX };
    size_t count, size;
    switch (spec % 3) {
    case 0:  count = 0; size = nothing_sizes[(spec >> 2) % 5]; break;
    case 1:  count = 1; size = nothing_sizes[(spec >> 2) % 5]; break;
    default: count = counts[(spec >> 2) % 5]; size = 0; break;
    }
    bool null_base = spec & 0x80;
    uint8_t array[64];
    for (size_t i = 0; i < sizeof array; i++) array[i] = (uint8_t)(i * 37 + 11);
    sorting s = { .magic = SORTING, .ordered = true, .kind = BY_BYTES, .base = array, .count = 0, .size = 1, .bound = 0 };
    ld_sort(null_base ? NULL : array, count, size, compare, &s);
    if (s.calls != 0)
        fuzz_fail(TARGET, "ld_sort of %zu elements of %zu bytes called compare %zu times", count, size, s.calls);
    for (size_t i = 0; i < sizeof array; i++)
        if (array[i] != (uint8_t)(i * 37 + 11))
            fuzz_fail(TARGET, "ld_sort of %zu elements of %zu bytes wrote to the array", count, size);
}

[[gnu::destructor]]
static void print_most(void) {
    fprintf(stderr, "%s: %zu sorts of one order used at most %.3f of their bound of compare calls, "
            "%zu of none at most %.3f\n", TARGET, sorts_ordered, most_ordered, sorts_chaos, most_chaos);
}

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size) {
    fuzz_input in = fuzz_input_of(data, size);
    for (size_t op = 0; op < MAX_SORTS && !fuzz_is_done(&in); op++) {
        switch ((enum kind)(fuzz_take_u8(&in) % SORT_KINDS)) {
        case SORT_ORDERED:
            sort(&in, true);
            break;
        case SORT_CHAOS:
            sort(&in, false);
            break;
        case SORT_NOTHING:
            sort_nothing(&in);
            break;
        case SORT_KINDS:
            break;
        }
    }
    return 0;
}
