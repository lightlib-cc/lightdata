/*
 * bytes.c — ld_bytes, the growable byte buffer.
 *
 * A buffer has a block, or none. With one, of capacity bytes from its
 * allocator, the readable bytes are those from start to end, end - start
 * of them, and the byte at end is the NUL, but while a reserve goes on,
 * when reserved bytes from end on are the program's to write, the NUL's
 * among them. So, with a block:
 *
 *   start <= end < capacity, so end + 1 <= capacity: the NUL is in it;
 *   reserved <= capacity - end - 1, so a commit of all of it leaves room
 *   for the NUL; end - start + reserved <= max_count; capacity <=
 *   max_bytes; and end == start only with start == 0, as the consume of
 *   the last readable byte and a clear go back to the front.
 *
 * With none, every one of start, end, capacity and reserved is 0. Each
 * sum and difference below stays within the capacity, which a block in
 * memory has, so none wraps but those checked: count + n + 1, in
 * bytes_within, and the growth's doubling.
 *
 * The block was allocated, or last reallocated, with exactly capacity
 * bytes, the old size each reallocate and free of it passes, as lightc's
 * allocator asks.
 *
 * Room. An append or a reserve of n needs count + n + 1 bytes from the
 * first readable one, its NUL's among them; the limits are looked at
 * first (bytes_within), so a refusal changes nothing. Then bytes_make_room
 * gives them, in this order:
 *
 *   1. the room at the back, capacity - end, holds n + 1: nothing moves;
 *   2. the room at the front, start, is at least the count, and the block
 *      holds count + n + 1: the readable bytes move to the front, count
 *      bytes, paid for by the start bytes consumed since the block was
 *      last compacted or started again, so that over a run of calls no
 *      more bytes move than were consumed;
 *   3. else the block grows to twice its capacity, or 64, doubled until
 *      it holds what is asked, a whole number of pages over pages, and cut
 *      down to max_bytes; and when max_bytes leaves it no larger, the
 *      readable bytes move to the front instead, as in 2, which the
 *      limits checked holds them;
 *   4. and when the allocator refuses the growth, the readable bytes move
 *      to the front instead, as in 2, when the block holds count + n + 1;
 *      else LC_ERR_NOMEM, with the buffer as it was.
 *
 * The moves of 3 and 4 are not paid for by bytes consumed: they are the
 * cases bytes.h's "Hostile input" gives, a buffer at max_bytes and one
 * whose allocator cannot grow its block, as a buffer of the caller's. In
 * 4 the allocator was asked first, so the call made the heap calls of a
 * refused growth, an allocate or a reallocate that failed, though it
 * succeeds: Promises' "grows" counts them.
 *
 * A growth of a block whose readable bytes begin at its front reallocates
 * it, which keeps its first bytes, the readable ones among them, and may
 * grow in place; any other allocates a new block, copies the count
 * readable bytes into it and frees the old one, so neither the bytes
 * consumed nor those of an empty block are copied (bytes_move_to). A
 * failed allocation leaves the old block, so the buffer, as it was, for 4
 * to move in or to fail with.
 *
 * Every move of the readable bytes is in bytes_compact or bytes_move_to,
 * and every free of a block in them, bytes_free and ld_bytes_shrink: a
 * secret mode would wipe what each leaves behind there.
 */

#include <lightdata/bytes.h>
#include <lightc/allocator.h>
#include <lightc/memory.h>
#include <lightc/string.h>

#include "internal.h"

#define BYTES_INITIAL_CAPACITY ((size_t)64)

/* LD_PARANOID: ld_bytes_check as each call that may change bytes returns
 * (see "The checkers, and LD_PARANOID" in src/containers.c). */
#ifdef LD_PARANOID
static void bytes_check_on_return(ld_bytes *const *bytes) {
    ld_bytes_check(*bytes);
}
#define BYTES_PARANOID(bytes) [[gnu::cleanup(bytes_check_on_return)]] ld_bytes *const bytes_paranoid = (bytes)
#else
#define BYTES_PARANOID(bytes)
#endif

ld_bytes ld_bytes_create_with(lc_allocator allocator, ld_limits limits) {
    /* create cannot fail, so it keeps a limit of 0, and the first call
     * that would size a block refuses it. */
    return (ld_bytes){
        .data      = NULL,
        .start     = 0,
        .end       = 0,
        .capacity  = 0,
        .reserved  = 0,
        .allocator = allocator,
        .max_count = limits.max_count,
        .max_bytes = limits.max_bytes,
    };
}

/* Free the block, and leave the buffer with none. */
static void bytes_free(ld_bytes *bytes) {
    if (bytes->data != NULL) lc_allocator_free(bytes->allocator, bytes->data, bytes->capacity);
    bytes->data     = NULL;
    bytes->start    = 0;
    bytes->end      = 0;
    bytes->capacity = 0;
    bytes->reserved = 0;
}

/* The allocator and the limits stay, as the header says. */
void ld_bytes_destroy(ld_bytes *bytes) {
    BYTES_PARANOID(bytes);
    bytes_free(bytes);
}

/* End a reserve: the byte at end, which the program may have written, is
 * the NUL again. A reserve of room above 0 has a block. */
static void bytes_end_reserve(ld_bytes *bytes) {
    if (bytes->reserved != 0) {
        bytes->reserved = 0;
        bytes->data[bytes->end] = 0;
    }
}

/* Whether n bytes more are within the limits: in *need, count + n + 1,
 * the bytes from the first readable one that they need with their NUL.
 * LC_ERR_INVAL for a limit of 0, which only create_with keeps and which
 * leaves the buffer with no block, so that every call that adds a byte
 * meets it; LC_ERR_NOMEM when count + n + 1 does not fit in a size_t,
 * past a limit or not, as no memory holds it; LC_ERR_NOSPC past a limit. */
static lc_result bytes_within(const ld_bytes *bytes, size_t n, size_t *need) {
    if (bytes->max_count == 0 || bytes->max_bytes == 0) return lc_err(LC_ERR_INVAL);
    size_t held, total;
    if (__builtin_add_overflow(bytes->end - bytes->start, n, &held) || __builtin_add_overflow(held, 1, &total))
        return lc_err(LC_ERR_NOMEM);
    if (held > bytes->max_count || total > bytes->max_bytes) return lc_err(LC_ERR_NOSPC);
    *need = total;
    return lc_ok(0);
}

/* Move the readable bytes to the front of the block. */
static void bytes_compact(ld_bytes *bytes) {
    size_t count = bytes->end - bytes->start;
    if (bytes->start == 0) return;
    lc_bytes_move(bytes->data, bytes->data + bytes->start, count);
    bytes->start = 0;
    bytes->end   = count;
}

/* A capacity of `capacity` bytes, as the allocator gives it: a whole
 * number of pages over pages, when that fits in a size_t; then no more
 * than max_bytes. */
static size_t bytes_fitted(const ld_bytes *bytes, size_t capacity) {
    size_t rounded;
    if (bytes->allocator.kind == LC_ALLOCATOR_PAGES &&
        !__builtin_add_overflow(capacity, (size_t)LC_PAGE_SIZE - 1, &rounded))
        capacity = rounded & ~((size_t)LC_PAGE_SIZE - 1);
    return capacity < bytes->max_bytes ? capacity : bytes->max_bytes;
}

/* Put the readable bytes at the front of a block of capacity bytes, more
 * or fewer than the block has, and at least count + 1: the first block,
 * allocated; the block reallocated, when its readable bytes begin at its
 * front, which the reallocate keeps with the rest of its first bytes, and
 * which may grow or shrink it in place; else a new one, into which the
 * readable bytes alone are copied, and the old one freed, so that neither
 * the bytes consumed at the front nor those of an empty block are copied.
 * The byte at end is then not yet the NUL. LC_ERR_NOMEM, with the buffer
 * as it was, when the allocator cannot give it: the allocator keeps a
 * block it cannot reallocate as it was. */
static lc_result bytes_move_to(ld_bytes *bytes, size_t capacity) {
    size_t count = bytes->end - bytes->start;
    if (bytes->data != NULL && bytes->start == 0 && count > 0) {
        lc_result_ptr block = lc_allocator_reallocate(bytes->allocator, bytes->data, bytes->capacity, capacity,
                                                      LD_BUFFER_ALIGNMENT);
        if (lc_ptr_is_err(block)) return lc_err(LC_ERR_NOMEM);
        bytes->data = block.value;
    } else {
        lc_result_ptr block = lc_allocator_allocate(bytes->allocator, capacity, LD_BUFFER_ALIGNMENT);
        if (lc_ptr_is_err(block)) return lc_err(LC_ERR_NOMEM);
        if (bytes->data != NULL) {
            if (count > 0) lc_bytes_copy(block.value, bytes->data + bytes->start, count);
            lc_allocator_free(bytes->allocator, bytes->data, bytes->capacity);
        }
        bytes->data  = block.value;
        bytes->start = 0;
        bytes->end   = count;
    }
    bytes->capacity = capacity;
    return lc_ok(0);
}

/* Make the block hold need bytes from the first readable one, count + n +
 * 1, which bytes_within found within the limits, in the order of the
 * section's comment. The readable bytes may move, and the byte at end is
 * then not yet the NUL. LC_ERR_NOMEM, with the buffer as it was, when the
 * block cannot grow and does not hold need bytes either. */
static lc_result bytes_make_room(ld_bytes *bytes, size_t need) {
    size_t count = bytes->end - bytes->start;
    if (bytes->capacity - bytes->start >= need) return lc_ok(0);   /* the back holds n + 1 */
    if (bytes->start >= count && need <= bytes->capacity) {
        bytes_compact(bytes);
        return lc_ok(0);
    }
    size_t capacity = bytes->capacity == 0 ? BYTES_INITIAL_CAPACITY
                    : bytes->capacity > SIZE_MAX / 2 ? need : bytes->capacity * 2;
    while (capacity < need) {
        /* Doubling past SIZE_MAX / 2 would wrap: ask for what is needed,
         * and let the allocator decide. */
        if (capacity > SIZE_MAX / 2) {
            capacity = need;
            break;
        }
        capacity *= 2;
    }
    capacity = bytes_fitted(bytes, capacity);   /* still at least need: need <= max_bytes */
    if (capacity <= bytes->capacity) {
        /* At max_bytes, which holds need: the room at the front makes it. */
        bytes_compact(bytes);
        return lc_ok(0);
    }
    lc_result grown = bytes_move_to(bytes, capacity);
    if (lc_is_err(grown) && need <= bytes->capacity) {
        /* 4: refused, but the block holds it once the front is given back;
         * start > 0 here, as the back did not hold it. */
        bytes_compact(bytes);
        return lc_ok(0);
    }
    return grown;
}

lc_result ld_bytes_append(ld_bytes *bytes, const void *src, size_t n) {
    BYTES_PARANOID(bytes);
    if (n == 0) return lc_ok(0);
    /* Where the bytes at src lie: outside the block, or all in its
     * readable bytes, at `at` from the first, which a move keeps; else
     * the range is refused, before any byte is read. */
    uintptr_t from = (uintptr_t)src, to;
    if (__builtin_add_overflow(from, n, &to)) return lc_err(LC_ERR_INVAL);
    size_t at = SIZE_MAX;
    if (bytes->data != NULL) {
        uintptr_t base = (uintptr_t)bytes->data;   /* the block is in memory: none of these wraps */
        if (from < base + bytes->capacity && to > base) {
            if (from < base + bytes->start || to > base + bytes->end) return lc_err(LC_ERR_INVAL);
            at = (size_t)(from - (base + bytes->start));
        }
    }
    size_t need;
    lc_result r = bytes_within(bytes, n, &need);
    if (lc_is_err(r)) return r;
    r = bytes_make_room(bytes, need);
    if (lc_is_err(r)) return r;
    /* The readable bytes may have moved, and src with them. Either way it
     * lies before end, so it does not overlap where it goes. */
    const uint8_t *copy = at != SIZE_MAX ? bytes->data + bytes->start + at : src;
    lc_bytes_copy(bytes->data + bytes->end, copy, n);
    bytes->end += n;
    bytes->data[bytes->end] = 0;
    bytes->reserved = 0;
    return lc_ok(0);
}

lc_result_ptr ld_bytes_reserve(ld_bytes *bytes, size_t n, size_t *room) {
    BYTES_PARANOID(bytes);
    size_t need;
    lc_result r = bytes_within(bytes, n, &need);
    if (lc_is_err(r)) return lc_err_ptr(r.error);
    r = bytes_make_room(bytes, need);
    if (lc_is_err(r)) return lc_err_ptr(r.error);
    /* The block holds the NUL after the room, and the limit counts the
     * room as readable. Both are at least n, as checked. */
    size_t given = bytes->capacity - bytes->end - 1;
    size_t left = bytes->max_count - (bytes->end - bytes->start);
    if (left < given) given = left;
    bytes->reserved = given;
    /* A reserve of 0 that gives no room is no reserve going on: the NUL
     * stays, as nothing may be written over it. */
    if (given == 0) bytes->data[bytes->end] = 0;
    if (room != NULL) *room = given;
    return lc_ok_ptr(bytes->data + bytes->end);
}

void ld_bytes_commit(ld_bytes *bytes, size_t n) {
    BYTES_PARANOID(bytes);
    if (n > bytes->reserved)
        ld_trap("ld_bytes_commit", "n is more than the room the last reserve gave, or no reserve is going on");
    if (bytes->data == NULL) return;   /* n == 0, with no block */
    bytes->end += n;
    bytes->data[bytes->end] = 0;
    bytes->reserved = 0;
}

lc_result ld_bytes_consume(ld_bytes *bytes, size_t n) {
    BYTES_PARANOID(bytes);
    if (n > bytes->end - bytes->start) return lc_err(LC_ERR_INVAL);
    if (n == 0) return lc_ok(0);
    /* n > 0 readable bytes: there is a block. */
    bytes_end_reserve(bytes);
    bytes->start += n;
    if (bytes->start == bytes->end) {
        /* The last readable byte: the front again, with nothing to move. */
        bytes->start = 0;
        bytes->end   = 0;
        bytes->data[0] = 0;
    }
    return lc_ok(0);
}

void ld_bytes_clear(ld_bytes *bytes) {
    BYTES_PARANOID(bytes);
    bytes->start    = 0;
    bytes->end      = 0;
    bytes->reserved = 0;
    if (bytes->data != NULL) bytes->data[0] = 0;
}

/* The block goes down to count + 1 bytes, fitted to the allocator, which
 * is no more than the capacity, itself within max_bytes. A move that
 * fails leaves the block as it was, as lightc's allocator promises, and so
 * the buffer, its reserve too. */
lc_result ld_bytes_shrink(ld_bytes *bytes) {
    BYTES_PARANOID(bytes);
    if (bytes->data == NULL) return lc_ok(0);
    size_t count = bytes->end - bytes->start;
    if (count == 0) {
        bytes_free(bytes);
        return lc_ok(0);
    }
    size_t capacity = bytes_fitted(bytes, count + 1);
    if (capacity < bytes->capacity) {
        lc_result r = bytes_move_to(bytes, capacity);
        if (lc_is_err(r)) return r;
        bytes->data[bytes->end] = 0;
        bytes->reserved = 0;
        return lc_ok(0);
    }
    bytes_end_reserve(bytes);
    return lc_ok(0);
}

/* The buffer may be past the new limits only when it is past the old: the
 * checks below are those of ld_bytes_check, with no reserve, which this
 * ends. */
lc_result ld_bytes_set_limits(ld_bytes *bytes, ld_limits limits) {
    BYTES_PARANOID(bytes);
    if (limits.max_count == 0 || limits.max_bytes == 0) return lc_err(LC_ERR_INVAL);
    if (bytes->end - bytes->start > limits.max_count || bytes->capacity > limits.max_bytes)
        return lc_err(LC_ERR_NOSPC);
    bytes_end_reserve(bytes);
    bytes->max_count = limits.max_count;
    bytes->max_bytes = limits.max_bytes;
    return lc_ok(0);
}

uint8_t *ld_bytes_data(const ld_bytes *bytes) {
    return bytes->data != NULL ? bytes->data + bytes->start : NULL;
}

const char *ld_bytes_text(const ld_bytes *bytes) {
    if (bytes->reserved != 0)
        ld_trap("ld_bytes_text", "a reserve is going on, so the byte after the readable ones may be no NUL");
    return bytes->data != NULL ? (const char *)bytes->data + bytes->start : "";
}

size_t ld_bytes_count(const ld_bytes *bytes) {
    return bytes->end - bytes->start;
}

bool ld_bytes_is_empty(const ld_bytes *bytes) {
    return bytes->end == bytes->start;
}

/* The invariants of the comment at the top, in the order <lightdata/bytes.h>
 * lists them. Each is checked only once those before it hold, so that no
 * difference below wraps and the byte read is in the block. */
void ld_bytes_check(const ld_bytes *bytes) {
    if (!ld_allocator_sound(bytes->allocator))
        ld_trap("ld_bytes_check", "an allocator that is none of lightc's: a kind it does not have, or a context that does not fit its kind");
    if (bytes->data == NULL) {
        if (bytes->capacity != 0) ld_trap("ld_bytes_check", "no block, but a capacity");
        if (bytes->start != 0 || bytes->end != 0 || bytes->reserved != 0)
            ld_trap("ld_bytes_check", "no block, but readable bytes, a start or a reserve");
        return;
    }
    if (bytes->capacity == 0) ld_trap("ld_bytes_check", "a block, but a capacity of 0");
    if (bytes->start > bytes->end) ld_trap("ld_bytes_check", "a first readable byte past the end of them");
    if (bytes->end >= bytes->capacity) ld_trap("ld_bytes_check", "an end that leaves no room in the block for the NUL");
    if (bytes->reserved > bytes->capacity - bytes->end - 1)
        ld_trap("ld_bytes_check", "a reserve whose room runs past the block, or into the byte its NUL needs");
    size_t count = bytes->end - bytes->start;
    if (bytes->capacity > bytes->max_bytes) ld_trap("ld_bytes_check", "a block whose size in bytes is above the limit, max_bytes");
    if (count > bytes->max_count) ld_trap("ld_bytes_check", "more readable bytes than the limit, max_count");
    if (bytes->reserved > bytes->max_count - count)
        ld_trap("ld_bytes_check", "readable bytes and a reserve's room more than the limit, max_count");
    if (count == 0 && bytes->start != 0) ld_trap("ld_bytes_check", "an empty buffer that does not start at the front of its block");
    if (bytes->reserved == 0 && bytes->data[bytes->end] != 0)
        ld_trap("ld_bytes_check", "no NUL after the readable bytes");
}
