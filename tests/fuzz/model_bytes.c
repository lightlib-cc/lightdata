/*
 * model_bytes — ld_bytes against a plain model.
 *
 * The model is the readable bytes the buffer should hold, in a buffer of
 * its own, with their count; and the block that <lightdata/bytes.h> says
 * the buffer has: where the readable bytes begin in it, its capacity,
 * the room of a reserve going on, and the limits, max_count and max_bytes.
 * The capacity follows the header's rule, which it shares no code with:
 * 64 bytes at the first growth, twice the capacity at each, doubled until
 * it holds the readable bytes, the n asked and the NUL, cut down to
 * max_bytes; and before a growth, the readable bytes moved to the front of
 * the block when the back has not the room and the front, at least as
 * large as they are, makes it, or when max_bytes stops the growth, or
 * when the heap refuses it and the block holds what is asked. The
 * input is a list of operations, each run on both:
 *
 *   APPEND     ld_bytes_append of n bytes: new ones, in a block of
 *              malloc's of their exact size, freed after the call; a run
 *              of the buffer's own readable bytes, from any of them; bytes
 *              of the block that are not all readable: consumed, across
 *              the front or the end of the readable bytes, the NUL, the
 *              room of a reserve, or from before the block into it; or a
 *              pointer so near the end of the address space that the range
 *              wraps. n is 0, a few, a few hundred, about the heap's
 *              budget, or near SIZE_MAX, so that count + n + 1 wraps. The
 *              new bytes must be what the range held when append was
 *              called, and a range not all readable is refused with
 *              LC_ERR_INVAL before any byte of it is read.
 *   RESERVE    ld_bytes_reserve of n, as APPEND's: the room given must be
 *              where the readable bytes end, at least n, and what the
 *              header says, the block less the readable bytes, the front
 *              and the NUL, under max_count. The target then writes new
 *              bytes over all the room, and may commit some of them at
 *              once, or leave the reserve going on, which the next
 *              operation commits or ends.
 *   COMMIT     ld_bytes_commit of 0 up to the room of the reserve going
 *              on, or of 0 with none: the bytes written there become
 *              readable, those past them not.
 *   CONSUME    ld_bytes_consume of up to the count, or past it, or near
 *              SIZE_MAX: the readable bytes begin later, and the block, the
 *              bytes after them and ld_bytes_data's place for them do not
 *              move; from the last byte, the front again.
 *   CLEAR      ld_bytes_clear: no readable bytes, the block kept.
 *   SHRINK     ld_bytes_shrink: the block freed when empty; else given
 *              back to count + 1 bytes, by a reallocate when nothing was
 *              consumed, else by a new block and a copy.
 *   STREAM     up to 64 rounds of a read reserved and committed, then a
 *              consume of part of what is held, as a reader of a stream
 *              does, the model checked after each.
 *   DESTROY    ld_bytes_destroy, then the buffer used again, empty and
 *              with no block, as the header says it may be.
 *   CREATE_WITH  ld_bytes_destroy, then ld_bytes_create_with of the heap
 *              and limits, which a 0 among them it keeps.
 *   LIMITS     ld_bytes_set_limits: each limit 0, a few, about the count
 *              or the capacity, at the heap's budget, or LD_NO_LIMIT.
 *   HEAP_FAIL  the heap refuses its next allocation.
 *   TEXT       ld_bytes_text, when no reserve goes on: the readable bytes
 *              and their NUL, as a C string, up to the first NUL among
 *              them; "" with no block.
 *
 * Each error a call may give, against the model's: LC_ERR_INVAL for a
 * range that wraps or is not all readable, and for a consume past the
 * count; when a limit is 0, for an append of 1 byte or more and for any
 * reserve, and from set_limits for a 0; LC_ERR_NOMEM when count + n + 1
 * does not fit in a size_t, past a limit or not, and when the heap
 * refuses a growth that the block, its readable bytes moved to its front,
 * cannot hold either, or a shrink: tests/fuzz/heap.h's, which refuses any
 * block above HEAP_BUDGET bytes and the one after HEAP_FAIL; LC_ERR_NOSPC
 * when count + n would pass max_count or count + n + 1 max_bytes, and from
 * set_limits when the buffer is past the new limits. After an error the
 * buffer must be as it was: its block, its readable bytes, its start, its
 * capacity, its reserve and its limits.
 *
 * After each operation the buffer must keep its invariants:
 * ld_bytes_check, the buffer's own checker, must return, which the lane's
 * LD_PARANOID also calls as each call that may change it returns. And it
 * must match the model: ld_bytes_count, ld_bytes_is_empty, ld_bytes_data,
 * which is NULL with no block and else where the readable bytes begin in
 * a block that moves only when it grows or shrinks, the readable bytes
 * themselves and the NUL after them when no reserve goes on, the
 * capacity, the room of a reserve and the limits.
 *
 * The heap's calls, against each function's Promises: create_with,
 * commit, consume, clear, set_limits, text and the observers make none,
 * nor does a call refused with LC_ERR_INVAL, LC_ERR_NOSPC or, for a size
 * that does not fit, LC_ERR_NOMEM, nor an append or a reserve that needs
 * no growth, the readable bytes moved to the front or not. A growth makes
 * one lc_heap_allocate of the new capacity when there is no block; one
 * lc_heap_reallocate of the block to it when the block has readable bytes
 * and nothing consumed; else one lc_heap_allocate of it and, when that is
 * given, one lc_heap_free of the old block. shrink makes none when the
 * block is no larger than count + 1 or there is none, one lc_heap_free of
 * the block when there are no readable bytes, and else the reallocate, or
 * the allocate and the free, of a growth, to count + 1. A growth the heap
 * refuses, as HEAP_FAIL or the budget makes it, is no error when the block
 * holds count + n + 1 bytes: the readable bytes move to its front, and the
 * call succeeds, having made the one refused call. destroy makes one
 * lc_heap_free, of the block when there is one. The lane's
 * tests/fuzz/heap_shim.c checks that each free and reallocate gives the
 * block's own size. At the end of the input ld_bytes_destroy must have
 * freed every block, which LeakSanitizer checks; each block of malloc's
 * of the exact size, appended from, is where ASan stops a read past it,
 * and the room of a reserve, written to the last byte the header gives,
 * is where it stops a write past the block.
 *
 * Not driven, as a target cannot survive it or it is undefined: a NULL
 * bytes or src (declared nonnull); a commit of more than the room, and
 * ld_bytes_text while a reserve goes on, which trap (tests/test_bytes.c
 * runs each in a child); a broken struct, which only a stray write makes,
 * and which check traps on (tests/test_check.c's death tests write each).
 * One thread only: the header allows others only to read.
 *
 * The work of an input is bounded: MAX_OPS operations, and MAX_WORK bytes
 * of the calls and the checks, as each counts the bytes it may copy and
 * compare, so that no input takes much more than a second in the lane's
 * build, LD_PARANOID's checks among it, which are O(1).
 *
 * Known defects of lightdata it allows, by their ids, so the item that
 * fixes one deletes its allowance: none.
 *
 * Input, read with tests/fuzz/fuzz.h: operations until the input ends,
 * each a byte whose value modulo BYTES_KINDS is its kind, then its
 * arguments, as the functions below read them. The first buffer is
 * ld_bytes_create's, of the heap with no limits. tests/fuzz/seeds.sh
 * writes inputs of this form.
 */
#define _GNU_SOURCE
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <lightc/assert.h>
#include <lightdata/bytes.h>

#include "fuzz.h"
#include "heap.h"

#define TARGET "model_bytes"

/* The operation going on, or the last one, for lc_panic_at. */
static const char *operation = "the start";

/* ld_bytes_check stops the program with lc_panic when an invariant is
 * broken, and commit and text when misused, which the target never does.
 * The lane links no lightc library, whose lc_panic_at ends the process
 * through its own signal code, so the target gives its own: a failure,
 * which names where, in or after which operation, and why. */
void lc_panic_at(const char *file, int line, const char *message) {
    fuzz_fail(TARGET, "lc_panic at %s:%d, in or after %s: %s", file ? file : "?", line, operation,
              message ? message : "panic");
}

#define MAX_OPS 4000
#define MAX_WORK ((size_t)1 << 25)
#define MAX_STREAMS 16
#define FIRST_CAPACITY ((size_t)64)

enum kind {
    BYTES_APPEND, BYTES_RESERVE, BYTES_COMMIT, BYTES_CONSUME, BYTES_CLEAR, BYTES_SHRINK, BYTES_STREAM,
    BYTES_DESTROY, BYTES_CREATE_WITH, BYTES_LIMITS, BYTES_HEAP_FAIL, BYTES_TEXT,
    BYTES_KINDS
};

/* Operations run, over every input: a driver that includes this file
 * reads it, to count them. */
static size_t ops_run;

/* --- The model --- */

/* The readable bytes, model_count of them. Every block the heap gives is
 * at most HEAP_BUDGET bytes, and holds them all. */
static uint8_t model[HEAP_BUDGET];
static size_t model_count;
/* The block: where it is, NULL with none; its capacity; where the
 * readable bytes begin in it; the room of a reserve going on, and the
 * number of the bytes the target wrote there. */
static uint8_t *model_block;
static size_t model_capacity, model_start, model_reserved;
static uint64_t model_room_id;
/* The limits, which destroy keeps. */
static size_t model_max_count, model_max_bytes;
/* The bytes the input's calls and checks have touched. */
static size_t work;
static uint64_t next_id;

/* Byte j of the run numbered id: every new run differs from the others,
 * so bytes copied from the wrong place show. */
static uint8_t run_byte(uint64_t id, size_t j) {
    uint64_t x = id * 0x9E3779B97F4A7C15u + (uint64_t)j * 0xD1B54A32D192ED03u;
    x ^= x >> 29;
    x *= 0xBF58476D1CE4E5B9u;
    x ^= x >> 32;
    return (uint8_t)x;
}

static void model_add(const uint8_t *src, size_t n) {
    memcpy(model + model_count, src, n);
    model_count += n;
}

/* What an append or a reserve of n does, by the header's rules: refused
 * before the heap is asked, with error; or it needs need = count + n + 1
 * bytes from the start, which the block holds at the back, or holds once
 * the readable bytes move to its front, or holds after a growth to
 * capacity. */
typedef struct {
    int32_t refused;    /* LC_ERR_INVAL, LC_ERR_NOMEM or LC_ERR_NOSPC, before the heap is asked; or 0 */
    size_t need;
    bool compacts;      /* the readable bytes move to the front of the block */
    bool grows;
    size_t capacity;    /* when it grows */
} room_plan;

static room_plan plan_for(size_t n) {
    room_plan p = { 0 };
    if (model_max_count == 0 || model_max_bytes == 0) {
        p.refused = LC_ERR_INVAL;
        return p;
    }
    size_t held;
    if (__builtin_add_overflow(model_count, n, &held) || __builtin_add_overflow(held, 1, &p.need)) {
        p.refused = LC_ERR_NOMEM;
        return p;
    }
    if (held > model_max_count || p.need > model_max_bytes) {
        p.refused = LC_ERR_NOSPC;
        return p;
    }
    if (model_capacity - model_start >= p.need) return p;
    if (model_start >= model_count && p.need <= model_capacity) {
        p.compacts = model_start > 0;
        return p;
    }
    size_t c = model_capacity == 0 ? FIRST_CAPACITY : model_capacity > SIZE_MAX / 2 ? p.need : model_capacity * 2;
    while (c < p.need) c = c > SIZE_MAX / 2 ? p.need : c * 2;
    if (c > model_max_bytes) c = model_max_bytes;
    if (c <= model_capacity) {
        p.compacts = model_start > 0;
        return p;
    }
    p.grows = true;
    p.capacity = c;
    return p;
}

/* The heap's calls of a move of the block to capacity bytes, as a growth
 * or a shrink makes it, the heap having been armed to fail as armed says
 * and the block at old: one allocate when there is no block, or when
 * bytes were consumed or none is readable, and then a free of the old
 * block when it was given; else one reallocate of the block. Gives
 * whether the move must succeed. */
static bool expect_move(const char *what, size_t capacity, bool armed, const uint8_t *old) {
    bool succeeds = !armed && capacity <= HEAP_BUDGET;
    bool reallocates = old != NULL && model_start == 0 && model_count > 0;
    size_t want_allocates = reallocates ? 0 : 1;
    size_t want_reallocates = reallocates ? 1 : 0;
    size_t want_frees = !reallocates && old != NULL && succeeds ? 1 : 0;
    if (heap.allocates != want_allocates || heap.reallocates != want_reallocates || heap.frees != want_frees ||
        heap.last_size != capacity)
        fuzz_fail(TARGET, "%s's move of the block at %p, from %zu bytes with %zu consumed and %zu readable, to %zu "
                  "bytes made %zu allocations, %zu reallocations and %zu frees, the last asked %zu bytes; not %zu, %zu "
                  "and %zu", what, (const void *)old, model_capacity, model_start, model_count, capacity,
                  heap.allocates, heap.reallocates, heap.frees, heap.last_size, want_allocates, want_reallocates,
                  want_frees);
    if (want_frees == 1 && heap.last_block != old)
        fuzz_fail(TARGET, "%s freed %p, not the old block %p", what, heap.last_block, (const void *)old);
    if (reallocates && heap.last_block != old)
        fuzz_fail(TARGET, "%s reallocated %p, not the block %p", what, heap.last_block, (const void *)old);
    return succeeds;
}

/* The heap's calls of the growth p plans, as expect_move counts them;
 * when the heap refuses it, the readable bytes move to the front of the
 * block instead, when it holds what is asked, and p says so. Gives
 * whether the call must succeed. */
static bool expect_growth(const char *what, room_plan *p, bool armed, const uint8_t *old) {
    if (expect_move(what, p->capacity, armed, old)) return true;
    if (p->need > model_capacity) return false;
    p->grows = false;
    p->compacts = true;   /* start > 0, as the back did not hold it */
    return true;
}

static void expect_no_heap(const char *what) {
    if (heap_calls() != 0)
        fuzz_fail(TARGET, "%s, which the header says calls no allocator here, made %zu allocations, %zu reallocations "
                  "and %zu frees", what, heap.allocates, heap.reallocates, heap.frees);
}

/* The state that an error must leave as it was. */
typedef struct {
    const uint8_t *block;
    size_t capacity, start, count, reserved, max_count, max_bytes;
} snapshot;

static snapshot snapshot_of(const ld_bytes *b) {
    return (snapshot){ b->data, b->capacity, b->start, ld_bytes_count(b), b->reserved, b->max_count, b->max_bytes };
}

static void expect_unchanged(const char *what, const ld_bytes *b, const snapshot *s) {
    snapshot now = snapshot_of(b);
    if (memcmp(&now, s, sizeof now) != 0)
        fuzz_fail(TARGET, "%s gave an error and changed the buffer: block %p to %p, capacity %zu to %zu, start %zu to "
                  "%zu, count %zu to %zu, reserve %zu to %zu, limits %zu and %zu to %zu and %zu", what,
                  (const void *)s->block, (const void *)now.block, s->capacity, now.capacity, s->start, now.start,
                  s->count, now.count, s->reserved, now.reserved, s->max_count, s->max_bytes, now.max_count,
                  now.max_bytes);
}

/* After a make_room that succeeded, as p says: the model's block, start
 * and capacity. The readable bytes are the same; the block moved only by
 * a growth. */
static void model_after_room(const room_plan *p, const ld_bytes *b) {
    if (p->grows) {
        model_block = b->data;
        model_capacity = p->capacity;
        model_start = 0;
    } else if (p->compacts) {
        model_start = 0;
    }
}

/* --- The buffer against the model --- */

static void check_bytes(const ld_bytes *b, const char *after) {
    ld_bytes_check(b);
    work += model_count + 64;
    if (ld_bytes_count(b) != model_count)
        fuzz_fail(TARGET, "after %s: ld_bytes_count is %zu, the model holds %zu", after, ld_bytes_count(b), model_count);
    if (ld_bytes_is_empty(b) != (model_count == 0))
        fuzz_fail(TARGET, "after %s: ld_bytes_is_empty is %d with %zu bytes", after, ld_bytes_is_empty(b), model_count);
    if (b->data != model_block || b->capacity != model_capacity || b->start != model_start ||
        b->reserved != model_reserved)
        fuzz_fail(TARGET, "after %s: the block is %p of %zu bytes from %zu with a reserve of %zu, not %p of %zu from %zu "
                  "with %zu", after, (void *)b->data, b->capacity, b->start, b->reserved, (void *)model_block,
                  model_capacity, model_start, model_reserved);
    if (b->max_count != model_max_count || b->max_bytes != model_max_bytes)
        fuzz_fail(TARGET, "after %s: the limits are %zu bytes readable and %zu held, not %zu and %zu", after,
                  b->max_count, b->max_bytes, model_max_count, model_max_bytes);
    uint8_t *data = ld_bytes_data(b);
    if (model_block == NULL) {
        if (data != NULL) fuzz_fail(TARGET, "after %s: ld_bytes_data is %p with no block, not NULL", after, (void *)data);
        return;
    }
    if (data != model_block + model_start)
        fuzz_fail(TARGET, "after %s: ld_bytes_data is %p, not %p, %zu bytes into the block", after, (void *)data,
                  (void *)(model_block + model_start), model_start);
    if (model_count > 0 && memcmp(data, model, model_count) != 0) {
        size_t i = 0;
        while (data[i] == model[i]) i++;
        size_t shown = model_count - i < 16 ? model_count - i : 16;
        fuzz_report(TARGET, "after %s: readable byte %zu of %zu differs from the model's", after, i, model_count);
        fuzz_print_bytes("the buffer's", data + i, shown);
        fuzz_print_bytes("the model's", model + i, shown);
        fuzz_abort();
    }
    if (model_reserved == 0 && data[model_count] != 0)
        fuzz_fail(TARGET, "after %s: the byte after the %zu readable bytes is %u, not the NUL", after, model_count,
                  (unsigned)data[model_count]);
}

/* --- Arguments --- */

/* A count for append and reserve: 0, a few, a few hundred, a few
 * thousand, about the heap's budget, or near SIZE_MAX. */
static size_t take_count(fuzz_input *in) {
    uint8_t mode = fuzz_take_u8(in);
    uint16_t v = fuzz_take_u16(in);
    switch (mode % 8) {
    case 0:  return 0;
    case 1:
    case 2:  return 1 + v % 16;
    case 3:  return v % 400;
    case 4:  return v % 5000;
    case 5:  return HEAP_BUDGET - 4 + v % 8 - model_count % 4;
    case 6:  return (HEAP_BUDGET >> 1) + v % 64;
    default: return SIZE_MAX - v % 4;
    }
}

/* A limit: 0, a few, about the count or the capacity, at the heap's
 * budget, or none. */
static size_t take_limit(fuzz_input *in) {
    uint8_t mode = fuzz_take_u8(in);
    uint16_t v = fuzz_take_u16(in);
    switch (mode % 7) {
    case 0:  return v % 3 == 0 ? 0 : LD_NO_LIMIT;
    case 1:  return 1 + v % 100;
    case 2:  return model_count - 2 + v % 5;
    case 3:  return model_capacity - 2 + v % 5;
    case 4:  return HEAP_BUDGET - 2 + v % 5;
    case 5:  return 64 + v % 4096;
    default: return LD_NO_LIMIT;
    }
}

static ld_limits take_limits(fuzz_input *in) {
    size_t count = take_limit(in);
    return (ld_limits){ .max_count = count, .max_bytes = take_limit(in) };
}

/* A range for append, and how the call must take it. */
typedef struct {
    const void *ptr;
    size_t n;
    bool invalid;       /* wraps, or in the block but not all readable */
    bool readable;      /* all of it readable bytes of the buffer, from offset */
    size_t offset;
    uint8_t *block;     /* the block of malloc's it is in, or NULL */
    char where[80];
} range;

static uint8_t outside[16];

static void take_range(fuzz_input *in, range *r) {
    uint8_t spec = fuzz_take_u8(in);
    uint32_t v = fuzz_take_u32(in);
    size_t n = take_count(in);
    r->block = NULL;
    r->invalid = false;
    r->readable = false;
    r->n = n;
    uintptr_t base = (uintptr_t)model_block;
    switch (model_block != NULL ? spec % 8 : 0) {
    case 1:
    case 2:
        if (model_count > 0) {   /* the buffer's own readable bytes */
            r->offset = v % model_count;
            r->n = n == 0 ? 0 : 1 + n % (model_count - r->offset);
            r->ptr = model_block + model_start + r->offset;
            r->readable = r->n > 0;
            snprintf(r->where, sizeof r->where, "its own readable bytes from %zu", r->offset);
            return;
        }
        break;
    case 3:
        if (model_start > 0) {   /* consumed, maybe on into the readable bytes */
            r->ptr = model_block + v % model_start;
            r->n = 1 + n % (model_capacity - v % model_start);
            r->invalid = true;
            snprintf(r->where, sizeof r->where, "bytes consumed, %zu into the block", (size_t)(v % model_start));
            return;
        }
        break;
    case 4:
        if (model_count > 0) {   /* readable, then past their end */
            r->offset = v % model_count;
            r->n = model_count - r->offset + 1 + n % 8;
            r->ptr = model_block + model_start + r->offset;
            r->invalid = true;
            snprintf(r->where, sizeof r->where, "readable bytes from %zu, past their end", r->offset);
            return;
        }
        break;
    case 5: {   /* the NUL, or the room past it */
        size_t at = model_start + model_count;
        size_t off = at + v % (model_capacity - at);
        r->ptr = model_block + off;
        r->n = 1 + n % (model_capacity - off);
        r->invalid = true;
        snprintf(r->where, sizeof r->where, "the block's bytes from %zu, past the readable ones", off);
        return;
    }
    case 6: {   /* from before the block into it; not read */
        size_t before = 1 + v % 64;
        r->ptr = (const void *)(base - before);
        r->n = before + 1 + n % 8;
        r->invalid = true;
        snprintf(r->where, sizeof r->where, "%zu bytes before the block, into it", before);
        return;
    }
    case 7: {   /* a range whose end wraps; not read */
        size_t left = v % 64;
        r->ptr = (const void *)(UINTPTR_MAX - left);
        r->n = left + 2 + n % 8;
        r->invalid = true;
        snprintf(r->where, sizeof r->where, "a range that wraps, %zu bytes below the end of the address space", left);
        return;
    }
    default:
        break;
    }
    /* New bytes, in a block of malloc's of their exact size when the heap
     * could hold them; else a pointer the call must refuse before it reads
     * any, past what the heap gives or what a size_t holds. */
    if (n <= HEAP_BUDGET) {
        r->block = malloc(n != 0 ? n : 1);
        if (r->block == NULL) abort();
        uint64_t id = ++next_id;
        for (size_t j = 0; j < n; j++) r->block[j] = run_byte(id, j);
        r->ptr = r->block;
        snprintf(r->where, sizeof r->where, "%zu new bytes", n);
    } else {
        r->ptr = outside;
        uintptr_t end;
        r->invalid = __builtin_add_overflow((uintptr_t)outside, n, &end);
        snprintf(r->where, sizeof r->where, "%zu bytes past what the heap gives", n);
    }
}

/* --- Operations --- */

static void append(fuzz_input *in, ld_bytes *b) {
    range r;
    take_range(in, &r);
    snapshot before = snapshot_of(b);
    room_plan p = r.n == 0 || r.invalid ? (room_plan){ 0 } : plan_for(r.n);
    bool armed = heap.fail_armed;
    const uint8_t *old = model_block;
    /* What the range holds as the call starts, which append copies. */
    static uint8_t source[HEAP_BUDGET];
    bool reads = r.n > 0 && !r.invalid && p.refused == 0;
    if (reads && r.n <= HEAP_BUDGET) memcpy(source, r.ptr, r.n);
    work += r.n;
    heap_count_from();
    lc_result result = ld_bytes_append(b, r.ptr, r.n);
    int32_t want = 0;
    if (r.n == 0) {
        expect_no_heap("APPEND of 0 bytes");
    } else if (r.invalid) {
        want = LC_ERR_INVAL;
        expect_no_heap("APPEND of a range not all readable");
    } else if (p.refused != 0) {
        want = p.refused;
        expect_no_heap("APPEND refused before it allocates");
    } else if (p.grows) {
        if (!expect_growth("APPEND", &p, armed, old)) want = LC_ERR_NOMEM;
    } else {
        expect_no_heap("APPEND that needs no growth");
    }
    if (result.error != want)
        fuzz_fail(TARGET, "APPEND of %zu bytes, %s, with %zu readable, %zu consumed, a block of %zu and limits %zu and "
                  "%zu, gave %d, not %d", r.n, r.where, model_count, model_start, model_capacity, model_max_count,
                  model_max_bytes, (int)result.error, (int)want);
    if (want != 0 || r.n == 0) {
        expect_unchanged("APPEND", b, &before);
    } else {
        model_after_room(&p, b);
        model_add(source, r.n);
        model_reserved = 0;
    }
    free(r.block);
}

/* Write new bytes over all the room of the reserve going on. */
static void write_room(const ld_bytes *b) {
    model_room_id = ++next_id;
    uint8_t *room = b->data + b->end;
    for (size_t j = 0; j < model_reserved; j++) room[j] = run_byte(model_room_id, j);
    work += model_reserved;
}

static void commit(ld_bytes *b, size_t n) {
    heap_count_from();
    ld_bytes_commit(b, n);
    expect_no_heap("COMMIT");
    if (model_block == NULL) return;
    for (size_t j = 0; j < n; j++) model[model_count + j] = run_byte(model_room_id, j);
    model_count += n;
    model_reserved = 0;
}

static void reserve(fuzz_input *in, ld_bytes *b, size_t n) {
    snapshot before = snapshot_of(b);
    room_plan p = plan_for(n);
    bool armed = heap.fail_armed;
    const uint8_t *old = model_block;
    size_t room = 0xdead;
    heap_count_from();
    lc_result_ptr result = ld_bytes_reserve(b, n, &room);
    int32_t want = 0;
    if (p.refused != 0) {
        want = p.refused;
        expect_no_heap("RESERVE refused before it allocates");
    } else if (p.grows) {
        if (!expect_growth("RESERVE", &p, armed, old)) want = LC_ERR_NOMEM;
    } else {
        expect_no_heap("RESERVE that needs no growth");
    }
    if (result.error != want)
        fuzz_fail(TARGET, "RESERVE of %zu, with %zu readable, %zu consumed, a block of %zu and limits %zu and %zu, gave "
                  "%d, not %d", n, model_count, model_start, model_capacity, model_max_count, model_max_bytes,
                  (int)result.error, (int)want);
    if (want != 0) {
        expect_unchanged("RESERVE", b, &before);
        if (room != 0xdead) fuzz_fail(TARGET, "RESERVE gave an error and wrote *room");
        return;
    }
    model_after_room(&p, b);
    size_t given = model_capacity - model_start - model_count - 1;
    if (model_max_count - model_count < given) given = model_max_count - model_count;
    if (room != given || given < n || result.value != model_block + model_start + model_count)
        fuzz_fail(TARGET, "RESERVE of %zu gave %zu bytes of room at %p, not %zu at %p", n, room, result.value, given,
                  (void *)(model_block + model_start + model_count));
    model_reserved = given;
    write_room(b);
    /* Commit some of it now, or leave the reserve going on. */
    uint8_t then = fuzz_take_u8(in);
    if (then % 4 != 3) {
        size_t k = then % 4 == 0 ? given : (size_t)fuzz_take_u32(in) % (given + 1);
        commit(b, k);
    }
}

static void consume(fuzz_input *in, ld_bytes *b) {
    uint8_t mode = fuzz_take_u8(in);
    uint32_t v = fuzz_take_u32(in);
    size_t n = mode % 4 == 0 ? model_count : mode % 4 == 1 ? model_count + 1 + v % 4 : mode % 4 == 2 ? SIZE_MAX - v % 4
             : (size_t)v % (model_count + 1);
    snapshot before = snapshot_of(b);
    heap_count_from();
    lc_result r = ld_bytes_consume(b, n);
    expect_no_heap("CONSUME");
    int32_t want = n > model_count ? LC_ERR_INVAL : 0;
    if (r.error != want)
        fuzz_fail(TARGET, "CONSUME of %zu of %zu readable gave %d, not %d", n, model_count, (int)r.error, (int)want);
    if (want != 0 || n == 0) {
        expect_unchanged("CONSUME", b, &before);
        return;
    }
    memmove(model, model + n, model_count - n);
    work += model_count;
    model_count -= n;
    model_start = model_count == 0 ? 0 : model_start + n;
    model_reserved = 0;
}

static void clear(ld_bytes *b) {
    heap_count_from();
    ld_bytes_clear(b);
    expect_no_heap("CLEAR");
    model_count = model_start = model_reserved = 0;
}

static void shrink(ld_bytes *b) {
    snapshot before = snapshot_of(b);
    bool armed = heap.fail_armed;
    const uint8_t *old = model_block;
    size_t target = model_count + 1;
    if (target > model_max_bytes) target = model_max_bytes;
    work += model_count;
    heap_count_from();
    lc_result r = ld_bytes_shrink(b);
    int32_t want = 0;
    if (model_block == NULL) {
        expect_no_heap("SHRINK with no block");
    } else if (model_count == 0) {
        if (heap.frees != 1 || heap.allocates != 0 || heap.reallocates != 0 || heap.last_block != old)
            fuzz_fail(TARGET, "SHRINK of an empty buffer did not free its block alone");
        model_block = NULL;
        model_capacity = model_start = model_reserved = 0;
    } else if (target < model_capacity) {
        if (expect_move("SHRINK", target, armed, old)) {
            model_block = b->data;
            model_capacity = target;
            model_start = 0;
            model_reserved = 0;
        } else {
            want = LC_ERR_NOMEM;
        }
    } else {
        expect_no_heap("SHRINK of a block no larger");
        model_reserved = 0;
    }
    if (r.error != want)
        fuzz_fail(TARGET, "SHRINK of a block of %zu with %zu readable gave %d, not %d", model_capacity, model_count,
                  (int)r.error, (int)want);
    if (want != 0) expect_unchanged("SHRINK", b, &before);
}

static void destroy(ld_bytes *b) {
    const uint8_t *old = model_block;
    heap_count_from();
    ld_bytes_destroy(b);
    size_t frees = old != NULL ? 1 : 0;
    if (heap.frees != frees || heap.allocates != 0 || heap.reallocates != 0 || (old != NULL && heap.last_block != old))
        fuzz_fail(TARGET, "DESTROY of the block at %p made %zu frees, %zu allocations and %zu reallocations",
                  (const void *)old, heap.frees, heap.allocates, heap.reallocates);
    model_block = NULL;
    model_count = model_capacity = model_start = model_reserved = 0;
}

static void set_limits(fuzz_input *in, ld_bytes *b) {
    ld_limits l = take_limits(in);
    snapshot before = snapshot_of(b);
    heap_count_from();
    lc_result r = ld_bytes_set_limits(b, l);
    expect_no_heap("LIMITS");
    int32_t want = 0;
    if (l.max_count == 0 || l.max_bytes == 0) want = LC_ERR_INVAL;
    else if (model_count > l.max_count || model_capacity > l.max_bytes) want = LC_ERR_NOSPC;
    if (r.error != want)
        fuzz_fail(TARGET, "LIMITS of %zu readable and %zu held, with %zu readable in a block of %zu, gave %d, not %d",
                  l.max_count, l.max_bytes, model_count, model_capacity, (int)r.error, (int)want);
    if (want != 0) {
        expect_unchanged("LIMITS", b, &before);
        return;
    }
    model_max_count = l.max_count;
    model_max_bytes = l.max_bytes;
    model_reserved = 0;
}

static void text(const ld_bytes *b) {
    if (model_reserved != 0) return;   /* text traps then */
    const char *t = ld_bytes_text(b);
    size_t first_nul = 0;
    while (first_nul < model_count && model[first_nul] != 0) first_nul++;
    work += first_nul;
    if (model_block == NULL ? t[0] != '\0' : (const uint8_t *)t != model_block + model_start)
        fuzz_fail(TARGET, "TEXT is not the readable bytes");
    if (strlen(t) != first_nul)
        fuzz_fail(TARGET, "TEXT is %zu bytes long, not %zu, to the first NUL", strlen(t), first_nul);
}

/* Rounds of a read reserved and committed, then a consume of part of
 * what is held. */
static void stream(fuzz_input *in, ld_bytes *b) {
    uint8_t rounds = fuzz_take_u8(in) % 64;
    uint16_t read = fuzz_take_u16(in);
    uint8_t keep = fuzz_take_u8(in);
    for (uint8_t i = 0; i < rounds && work < MAX_WORK; i++) {
        size_t n = 1 + (size_t)(read * (i + 1)) % 1500;
        snapshot before = snapshot_of(b);
        room_plan p = plan_for(n);
        bool armed = heap.fail_armed;
        const uint8_t *old = model_block;
        heap_count_from();
        lc_result_ptr r = ld_bytes_reserve(b, n, NULL);
        if (p.refused == 0 && !p.grows) expect_no_heap("STREAM's reserve that needs no growth");
        bool ok = p.refused == 0 && (!p.grows || expect_growth("STREAM's reserve", &p, armed, old));
        if (ok != lc_ptr_is_ok(r))
            fuzz_fail(TARGET, "STREAM's reserve of %zu gave %d, which the model does not", n, (int)r.error);
        if (ok) {
            model_after_room(&p, b);
            size_t given = model_capacity - model_start - model_count - 1;
            if (model_max_count - model_count < given) given = model_max_count - model_count;
            model_reserved = given;
            write_room(b);
            commit(b, n);
        } else {
            expect_unchanged("STREAM's reserve", b, &before);
        }
        check_bytes(b, "STREAM's reserve and commit");
        size_t left = (size_t)keep * 8;
        if (model_count > left) {
            size_t n_out = model_count - left;
            if (lc_is_err(ld_bytes_consume(b, n_out))) fuzz_fail(TARGET, "STREAM's consume of %zu failed", n_out);
            memmove(model, model + n_out, model_count - n_out);
            work += model_count;
            model_count -= n_out;
            model_start = model_count == 0 ? 0 : model_start + n_out;
            model_reserved = 0;
        }
        check_bytes(b, "STREAM's consume");
    }
}

static ld_bytes create_with(fuzz_input *in) {
    ld_limits l = take_limits(in);
    heap_count_from();
    ld_bytes b = ld_bytes_create_with(lc_allocator_heap(), l);
    expect_no_heap("CREATE_WITH");
    model_max_count = l.max_count;
    model_max_bytes = l.max_bytes;
    return b;
}

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size) {
    fuzz_input in = fuzz_input_of(data, size);
    operation = "the start";
    heap.fail_armed = false;
    next_id = 0;
    work = 0;
    model_count = model_capacity = model_start = model_reserved = 0;
    model_block = NULL;
    model_max_count = model_max_bytes = LD_NO_LIMIT;
    ld_bytes b = ld_bytes_create();
    int streams = 0;
    static const char *const names[BYTES_KINDS] = {
        "APPEND", "RESERVE", "COMMIT", "CONSUME", "CLEAR", "SHRINK", "STREAM",
        "DESTROY", "CREATE_WITH", "LIMITS", "HEAP_FAIL", "TEXT",
    };

    for (size_t op = 0; op < MAX_OPS && work < MAX_WORK && !fuzz_is_done(&in); op++) {
        enum kind kind = (enum kind)(fuzz_take_u8(&in) % BYTES_KINDS);
        operation = names[kind];
        ops_run++;
        switch (kind) {
        case BYTES_APPEND:
            append(&in, &b);
            break;
        case BYTES_RESERVE:
            reserve(&in, &b, take_count(&in));
            break;
        case BYTES_COMMIT:
            commit(&b, model_reserved == 0 ? 0 : (size_t)fuzz_take_u32(&in) % (model_reserved + 1));
            break;
        case BYTES_CONSUME:
            consume(&in, &b);
            break;
        case BYTES_CLEAR:
            clear(&b);
            break;
        case BYTES_SHRINK:
            shrink(&b);
            break;
        case BYTES_STREAM:
            if (++streams > MAX_STREAMS) {
                fuzz_take_u32(&in);
                break;
            }
            stream(&in, &b);
            break;
        case BYTES_DESTROY:
            destroy(&b);
            break;
        case BYTES_CREATE_WITH:
            destroy(&b);
            check_bytes(&b, "the DESTROY of CREATE_WITH");
            b = create_with(&in);
            break;
        case BYTES_LIMITS:
            set_limits(&in, &b);
            break;
        case BYTES_HEAP_FAIL:
            heap_fail_next();
            break;
        case BYTES_TEXT:
            text(&b);
            break;
        case BYTES_KINDS:
            break;
        }
        check_bytes(&b, names[kind]);
    }
    operation = "the end";
    destroy(&b);
    check_bytes(&b, "the last DESTROY");
    heap.fail_armed = false;
    return 0;
}
