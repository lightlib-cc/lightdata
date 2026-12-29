/*
 * containers.c — implementations for array, hashmap, ringbuf, list.
 */

#include <lightdata/array.h>
#include <lightdata/hashmap.h>
#include <lightdata/ringbuf.h>
#include <lightdata/list.h>
#include <lightc/allocator.h>
#include <lightc/random.h>
#include <lightc/string.h>
#include <stdatomic.h>

#include "internal.h"

/* ========================================================================
 * Helpers
 * ======================================================================== */

static size_t next_power_of_2(size_t n) {
    if (n == 0) return 1;
    n--;
    n |= n >> 1;
    n |= n >> 2;
    n |= n >> 4;
    n |= n >> 8;
    n |= n >> 16;
#if __SIZE_MAX__ > 0xffffffffu
    n |= n >> 32;   /* only on a 64-bit size_t; `>> 32` would be UB on 32-bit */
#endif
    return n + 1;
}

/* ========================================================================
 * The checkers, and LD_PARANOID
 *
 * Each structure has a checker, ld_array_check, ld_hashmap_check,
 * ld_ringbuf_check and ld_list_check, at the end of its section here, whose
 * header says what it checks. Each walks its structure, allocates nothing,
 * changes nothing, and stops the program with ld_trap, naming itself and
 * the invariant that broke, on any that does not hold.
 *
 * A build with LD_PARANOID defined also calls a structure's checker each
 * time a public function that takes the structure by pointer and may
 * change it returns, on every path, an error's among them. Each such
 * function starts with its structure's PARANOID line, which declares a
 * pointer to the structure with a cleanup, a GNU extension, that calls the
 * checker once the function's return value is computed. A function that
 * stops the program never returns, so it checks nothing. A call inside
 * another, as ld_array_push's of ld_array_reserve, checks the structure as
 * it returns too, where the structure is whole. Without LD_PARANOID each
 * PARANOID line is empty, and the code is what it was without them: the
 * checkers cost a program nothing but the calls it makes itself.
 *
 * The ring's push, pop, clear, push_n, pop_n, commit and release promise
 * to make no system call, so their line is RINGBUF_PARANOID_NO_SYSCALL,
 * whose check stops the program with ld_trap_no_syscall, naming nothing;
 * <lightdata/ringbuf.h> says so.
 * ======================================================================== */

/* ========================================================================
 * ld_array — Dynamic growable array
 *
 * An array of element_size 0 never gets a buffer: push, insert and
 * reserve refuse it before they size one. Once an array has a buffer, it
 * holds capacity elements, capacity * element_size bytes, a product that
 * ld_array_reserve checked before it allocated them. So that product,
 * and each count * element_size and index * element_size below, with
 * index <= count <= capacity, fits in a size_t.
 *
 * The buffer comes from the array's allocator, the one it was made with,
 * which it keeps through destroy. It was allocated, or last reallocated,
 * with exactly capacity * element_size bytes, so that product is the old
 * size each reallocate and free of it passes, as lightc's allocator asks.
 *
 * The limits bound the buffer, the one thing the array holds from its
 * allocator: capacity <= max_count, and capacity * element_size <=
 * max_bytes, which ld_array_reserve, every growth's path, keeps by
 * cutting its doubling down to them, and ld_array_set_limits by refusing
 * limits the buffer is already past. So a push or an insert onto an array
 * that is not full needs no look at the limits: the count is below the
 * capacity, and so below max_count. Only a growth looks at them, and a
 * limit of 0, which only ld_array_create_with keeps, leaves a capacity of
 * 0, so every call that adds an element meets it there.
 * ======================================================================== */

#define ARRAY_INITIAL_CAPACITY 8

/* LD_PARANOID: ld_array_check as each call that may change arr returns
 * (see "The checkers, and LD_PARANOID" above). */
#ifdef LD_PARANOID
static void array_check_on_return(ld_array *const *arr) {
    ld_array_check(*arr);
}
#define ARRAY_PARANOID(arr) [[gnu::cleanup(array_check_on_return)]] ld_array *const array_paranoid = (arr)
#else
#define ARRAY_PARANOID(arr)
#endif

ld_array ld_array_create_with(size_t element_size, lc_allocator allocator, ld_limits limits) {
    /* create cannot fail, so it keeps an element_size of 0, and a limit of
     * 0, and the first call that would size a buffer for it refuses it. */
    return (ld_array){
        .data         = NULL,
        .element_size = element_size,
        .count        = 0,
        .capacity     = 0,
        .allocator    = allocator,
        .max_count    = limits.max_count,
        .max_bytes    = limits.max_bytes,
    };
}

/* The allocator and the limits stay, as the header says. */
void ld_array_destroy(ld_array *arr) {
    ARRAY_PARANOID(arr);
    if (arr->data != NULL)
        lc_allocator_free(arr->allocator, arr->data, arr->capacity * arr->element_size);
    arr->data     = NULL;
    arr->count    = 0;
    arr->capacity = 0;
}

/* The most elements the array's buffer may have room for under its
 * limits, for a growth to min elements, more than its capacity, of
 * element_size bytes each, above 0: max_count, and with a limit on bytes
 * max_bytes / element_size, the fewer, in *most. Error LC_ERR_INVAL for a
 * limit of 0; LC_ERR_NOMEM when min elements' size in bytes does not fit
 * in a size_t, which no memory holds, past a limit or not; LC_ERR_NOSPC
 * when min is more than *most. With no limit on bytes, LD_NO_LIMIT, *most
 * is max_count alone, so that an array with no limits grows as it did
 * before it had them. No product here wraps: min's is checked, and a
 * quotient is no more than what it divides. */
static lc_result array_room(const ld_array *arr, size_t min, size_t *most) {
    size_t size = arr->element_size, bytes;
    if (arr->max_count == 0 || arr->max_bytes == 0) return lc_err(LC_ERR_INVAL);
    if (__builtin_mul_overflow(min, size, &bytes)) return lc_err(LC_ERR_NOMEM);
    size_t room = arr->max_count;
    if (arr->max_bytes != LD_NO_LIMIT && arr->max_bytes / size < room) room = arr->max_bytes / size;
    if (min > room) return lc_err(LC_ERR_NOSPC);
    *most = room;
    return lc_ok(0);
}

lc_result ld_array_reserve(ld_array *arr, size_t min_capacity) {
    ARRAY_PARANOID(arr);
    /* Elements of 0 bytes need a buffer of 0 bytes, which no element is
     * in: lightc's heap once took a reallocation to 0 bytes as a free, so
     * the buffer went while capacity still claimed room in it. */
    if (arr->element_size == 0) return lc_err(LC_ERR_INVAL);
    if (min_capacity <= arr->capacity) return lc_ok(0);
    size_t most;
    lc_result room = array_room(arr, min_capacity, &most);
    if (lc_is_err(room)) return room;

    size_t new_cap = arr->capacity ? arr->capacity : ARRAY_INITIAL_CAPACITY;
    while (new_cap < min_capacity) {
        /* Doubling past SIZE_MAX/2 would wrap to 0 and loop forever — clamp to
         * the requested capacity and let the allocation decide. */
        if (new_cap > SIZE_MAX / 2) { new_cap = min_capacity; break; }
        new_cap *= 2;
    }
    /* Cut down to the limits, which still hold min_capacity. */
    if (new_cap > most) new_cap = most;

    /* new_cap * element_size wrapping would under-allocate while reporting a
     * huge capacity, making every subsequent push an out-of-bounds write. */
    size_t new_size;
    if (__builtin_mul_overflow(new_cap, arr->element_size, &new_size))
        return lc_err(LC_ERR_NOMEM);
    /* With no buffer yet this allocates one; with one, the allocator keeps
     * it as it was when it cannot give the new size. */
    lc_result_ptr alloc = lc_allocator_reallocate(arr->allocator, arr->data,
                                                  arr->capacity * arr->element_size, new_size,
                                                  LD_BUFFER_ALIGNMENT);
    if (lc_ptr_is_err(alloc)) return lc_err(LC_ERR_NOMEM);

    arr->data     = alloc.value;
    arr->capacity = new_cap;
    return lc_ok(0);
}

/* Byte offset of `p` inside the array's buffer, its spare capacity
 * included, or SIZE_MAX if `p` does not point into it. Lets push and
 * insert copy the right bytes from an `element` in the buffer: a live one,
 * as in ld_array_push(&a, ld_array_get(&a, 0)), which a growth can move,
 * or one past the count, such as an element just popped, which an
 * insert's shift can overwrite. */
static size_t array_alias_offset(const ld_array *arr, const void *p) {
    if (arr->data == NULL) return SIZE_MAX;
    uintptr_t base = (uintptr_t)arr->data, q = (uintptr_t)p;
    if (q < base || q - base >= arr->capacity * arr->element_size) return SIZE_MAX;
    return (size_t)(q - base);
}

/* Swap the size bytes at a with the size bytes at b, which do not overlap,
 * a piece at a time through the stack. */
static void array_swap_bytes(uint8_t *a, uint8_t *b, size_t size) {
    uint8_t piece[64];
    while (size > 0) {
        size_t n = size < sizeof piece ? size : sizeof piece;
        lc_bytes_copy(piece, a, n);
        lc_bytes_copy(a, b, n);
        lc_bytes_copy(b, piece, n);
        a += n;
        b += n;
        size -= n;
    }
}

lc_result_ptr ld_array_push(ld_array *arr, const void *element) {
    ARRAY_PARANOID(arr);
    if (arr->element_size == 0) return lc_err_ptr(LC_ERR_INVAL);
    size_t off = array_alias_offset(arr, element);
    if (arr->count == arr->capacity) {
        lc_result r = ld_array_reserve(arr, arr->count + 1);
        if (lc_is_err(r)) return lc_err_ptr(r.error);
        /* The growth may have moved the buffer, and the element with it. */
        if (off != SIZE_MAX) element = arr->data + off;
    }
    uint8_t *dst = arr->data + arr->count * arr->element_size;
    /* An element in the buffer may overlap the slot it goes to: an element
     * just popped is that slot. */
    if (off != SIZE_MAX)
        lc_bytes_move(dst, element, arr->element_size);
    else
        lc_bytes_copy(dst, element, arr->element_size);
    arr->count++;
    return lc_ok_ptr(dst);
}

bool ld_array_pop(ld_array *arr, void *out) {
    ARRAY_PARANOID(arr);
    if (arr->count == 0) return false;
    arr->count--;
    uint8_t *src = arr->data + arr->count * arr->element_size;
    /* out may be in the buffer, the slot popped included. */
    lc_bytes_move(out, src, arr->element_size);
    return true;
}

void *ld_array_get(const ld_array *arr, size_t index) {
    if (index >= arr->count) return NULL;
    return arr->data + index * arr->element_size;
}

size_t ld_array_count(const ld_array *arr) {
    return arr->count;
}

bool ld_array_is_empty(const ld_array *arr) {
    return arr->count == 0;
}

void ld_array_clear(ld_array *arr) {
    ARRAY_PARANOID(arr);
    arr->count = 0;
}

lc_result_ptr ld_array_insert(ld_array *arr, size_t index, const void *element) {
    ARRAY_PARANOID(arr);
    if (arr->element_size == 0 || index > arr->count) return lc_err_ptr(LC_ERR_INVAL);
    size_t off = array_alias_offset(arr, element);
    if (arr->count == arr->capacity) {
        lc_result r = ld_array_reserve(arr, arr->count + 1);
        if (lc_is_err(r)) return lc_err_ptr(r.error);
    }
    /* The tail, the bytes [start, end), moves right by size, into the
     * slot at end, which the reserve made sure of. */
    size_t size = arr->element_size;
    size_t start = index * size, end = arr->count * size;
    uint8_t *slot = arr->data + start;
    if (off != SIZE_MAX) {
        /* The element is in the buffer, which the growth may have moved.
         * Each comparison below is of offsets in it, so none wraps. */
        bool in_tail = off >= start && off < end && end - off >= size;
        bool before  = off < start && start - off >= size;
        bool past    = off >= end && off - end >= size;
        if (!in_tail && !before && !past) {
            /* It lies across start or end, or in the slot at end: the
             * shift would overwrite some of its bytes before the copy read
             * them. So move it into the slot at end first, and carry it
             * down to index, swapping it with each element before it. */
            lc_bytes_move(arr->data + end, arr->data + off, size);
            for (size_t at = end; at > start; at -= size)
                array_swap_bytes(arr->data + at - size, arr->data + at, size);
            arr->count++;
            return lc_ok_ptr(slot);
        }
        /* In the tail, the shift moves it with the rest, to off + size,
         * below end + size, the buffer's size or less. Before the slot,
         * or past the slot at end, the shift does not touch it. Either way
         * it no longer overlaps the slot it is copied to. */
        if (in_tail) off += size;
        element = arr->data + off;
    }
    if (end > start) lc_bytes_move(slot + size, slot, end - start);
    lc_bytes_copy(slot, element, size);
    arr->count++;
    return lc_ok_ptr(slot);
}

lc_result ld_array_remove(ld_array *arr, size_t index) {
    ARRAY_PARANOID(arr);
    if (index >= arr->count) return lc_err(LC_ERR_INVAL);
    uint8_t *slot = arr->data + index * arr->element_size;
    size_t tail_bytes = (arr->count - index - 1) * arr->element_size;
    if (tail_bytes > 0) {
        lc_bytes_move(slot, slot + arr->element_size, tail_bytes);
    }
    arr->count--;
    return lc_ok(0);
}

void *ld_array_data(const ld_array *arr) {
    return arr->data;
}

/* ------------------------------------------------------------------------
 * Ranges: append, insert_range, remove_range, swap_remove and shrink.
 *
 * A range of n elements is n * element_size bytes. append and
 * insert_range check that product, and that the bytes at elements end
 * before the end of the address space, before they read any of them: a
 * range whose size wraps is no range of memory, and is refused with
 * LC_ERR_INVAL, as is one that lies across the edge of the array's buffer,
 * partly in it and partly out, which no object of the caller's can. A
 * range wholly in the buffer, its spare capacity included, is the array's
 * own: the growth may move it with the buffer, and the shift of the tail
 * may write over it, so it is found again by its offset after the growth,
 * as push finds an element of its own. remove_range checks that index + n,
 * which it never computes, is at most the count: index <= count and
 * n <= count - index, which neither wraps.
 *
 * Their growth is ld_array_reserve's, to count + n elements, doubling the
 * capacity as a run of pushes would: n elements appended cost O(n s)
 * whatever n is, and O(s) each over a run of appends.
 * ------------------------------------------------------------------------ */

/* Where the bytes bytes at p lie against the array's buffer, its spare
 * capacity included, for append and insert_range. */
typedef enum {
    ARRAY_APART,    /* none in the buffer, or bytes is 0 */
    ARRAY_INSIDE,   /* all in it, from *off on */
    ARRAY_ACROSS,   /* partly in it and partly out, or past the end of the address space */
} array_range;

static array_range array_range_of(const ld_array *arr, const void *p, size_t bytes, size_t *off) {
    uintptr_t q = (uintptr_t)p, q_end;
    if (__builtin_add_overflow(q, bytes, &q_end)) return ARRAY_ACROSS;
    if (bytes == 0 || arr->data == NULL) return ARRAY_APART;
    uintptr_t base = (uintptr_t)arr->data;
    uintptr_t end = base + arr->capacity * arr->element_size;   /* the buffer is in memory: no wrap */
    if (q_end <= base || q >= end) return ARRAY_APART;
    if (q < base || q_end > end) return ARRAY_ACROSS;
    *off = (size_t)(q - base);
    return ARRAY_INSIDE;
}

/* Rotate the a + b bytes at p so that the b bytes after the first a come
 * first, and the a after them: [A B] becomes [B A], by swaps of pieces
 * that do not overlap (Gries and Mills, 1981). Each round swaps the
 * shorter part into its place and leaves a smaller rotation of the rest,
 * so every byte is swapped once or twice, with 64 bytes of stack. */
static void array_rotate(uint8_t *p, size_t a, size_t b) {
    while (a > 0 && b > 0) {
        if (a <= b) {
            /* [A B1 B2], |B2| = |A|: swap A and B2, which leaves A last,
             * in its place, and [B2 B1] to rotate into [B1 B2]. */
            array_swap_bytes(p, p + b, a);
            b -= a;
        } else {
            /* [A1 A2 B], |A1| = |B|: swap A1 and B, which leaves B first,
             * in its place, and [A2 A1] to rotate into [A1 A2]. */
            array_swap_bytes(p, p + a, b);
            p += b;
            a -= b;
        }
    }
}

lc_result ld_array_append(ld_array *arr, const void *elements, size_t n) {
    ARRAY_PARANOID(arr);
    if (arr->element_size == 0) return lc_err(LC_ERR_INVAL);
    if (n == 0) return lc_ok(0);
    size_t size = arr->element_size, bytes, total, off = 0;
    if (__builtin_mul_overflow(n, size, &bytes)) return lc_err(LC_ERR_INVAL);
    array_range at = array_range_of(arr, elements, bytes, &off);
    if (at == ARRAY_ACROSS) return lc_err(LC_ERR_INVAL);
    if (__builtin_add_overflow(arr->count, n, &total)) return lc_err(LC_ERR_NOMEM);
    lc_result r = ld_array_reserve(arr, total);
    if (lc_is_err(r)) return r;
    uint8_t *dst = arr->data + arr->count * size;
    /* The array's own elements may lie in the spare capacity the new ones
     * go to: lc_bytes_move copies them as they were. */
    if (at == ARRAY_INSIDE) lc_bytes_move(dst, arr->data + off, bytes);
    else lc_bytes_copy(dst, elements, bytes);
    arr->count = total;
    return lc_ok(0);
}

lc_result ld_array_insert_range(ld_array *arr, size_t index, const void *elements, size_t n) {
    ARRAY_PARANOID(arr);
    if (arr->element_size == 0 || index > arr->count) return lc_err(LC_ERR_INVAL);
    if (n == 0) return lc_ok(0);
    size_t size = arr->element_size, bytes, total, off = 0;
    if (__builtin_mul_overflow(n, size, &bytes)) return lc_err(LC_ERR_INVAL);
    array_range at = array_range_of(arr, elements, bytes, &off);
    if (at == ARRAY_ACROSS) return lc_err(LC_ERR_INVAL);
    if (__builtin_add_overflow(arr->count, n, &total)) return lc_err(LC_ERR_NOMEM);
    lc_result r = ld_array_reserve(arr, total);
    if (lc_is_err(r)) return r;
    /* The tail, the bytes [start, end), goes to [start + bytes, end +
     * bytes), which the reserve made sure of. */
    uint8_t *data = arr->data;
    size_t start = index * size, end = arr->count * size;
    if (at == ARRAY_INSIDE) {
        /* The elements are the array's own, at off in the buffer, which
         * the growth may have moved: the shift could write over them
         * before they were read. So they go past the count first, at end,
         * whatever of them lies there, then the tail and they trade
         * places. */
        lc_bytes_move(data + end, data + off, bytes);
        array_rotate(data + start, end - start, bytes);
    } else {
        if (end > start) lc_bytes_move(data + start + bytes, data + start, end - start);
        lc_bytes_copy(data + start, elements, bytes);
    }
    arr->count = total;
    return lc_ok(0);
}

lc_result ld_array_remove_range(ld_array *arr, size_t index, size_t n) {
    ARRAY_PARANOID(arr);
    if (index > arr->count || n > arr->count - index) return lc_err(LC_ERR_INVAL);
    if (n == 0) return lc_ok(0);
    size_t size = arr->element_size;
    size_t start = index * size, gap = n * size, end = arr->count * size;
    if (end - start > gap) lc_bytes_move(arr->data + start, arr->data + start + gap, end - start - gap);
    arr->count -= n;
    return lc_ok(0);
}

lc_result ld_array_swap_remove(ld_array *arr, size_t index) {
    ARRAY_PARANOID(arr);
    if (index >= arr->count) return lc_err(LC_ERR_INVAL);
    arr->count--;
    size_t size = arr->element_size;
    if (index != arr->count) lc_bytes_copy(arr->data + index * size, arr->data + arr->count * size, size);
    return lc_ok(0);
}

/* The buffer goes down to the count: freed when there is none, else
 * reallocated to count * element_size bytes, which fits as the capacity's
 * product did. A reallocation that fails leaves the buffer as it was, as
 * lightc's allocator promises, and so the array. An array of element size
 * 0 has no buffer, and its count and capacity are 0. */
lc_result ld_array_shrink(ld_array *arr) {
    ARRAY_PARANOID(arr);
    if (arr->count == arr->capacity) return lc_ok(0);   /* no buffer, or a full one */
    size_t size = arr->element_size;
    if (arr->count == 0) {
        lc_allocator_free(arr->allocator, arr->data, arr->capacity * size);
        arr->data = NULL;
        arr->capacity = 0;
        return lc_ok(0);
    }
    lc_result_ptr alloc = lc_allocator_reallocate(arr->allocator, arr->data, arr->capacity * size,
                                                  arr->count * size, LD_BUFFER_ALIGNMENT);
    if (lc_ptr_is_err(alloc)) return lc_err(LC_ERR_NOMEM);
    arr->data = alloc.value;
    arr->capacity = arr->count;
    return lc_ok(0);
}

/* The buffer may be past the new limits only when it is past the old:
 * the check below is that of ld_array_check, on the new ones. The product
 * fits, as the buffer's size does. */
lc_result ld_array_set_limits(ld_array *arr, ld_limits limits) {
    ARRAY_PARANOID(arr);
    if (limits.max_count == 0 || limits.max_bytes == 0) return lc_err(LC_ERR_INVAL);
    if (arr->capacity > limits.max_count || arr->capacity * arr->element_size > limits.max_bytes)
        return lc_err(LC_ERR_NOSPC);
    arr->max_count = limits.max_count;
    arr->max_bytes = limits.max_bytes;
    return lc_ok(0);
}

/* The invariants of the section's comment, in the order <lightdata/array.h>
 * lists them. Nothing here is undefined for any value of the fields. */
void ld_array_check(const ld_array *arr) {
    if (!ld_allocator_sound(arr->allocator))
        ld_trap("ld_array_check", "an allocator that is none of lightc's: a kind it does not have, or a context that does not fit its kind");
    if (arr->data == NULL) {
        if (arr->capacity != 0) ld_trap("ld_array_check", "no buffer, but a capacity");
    } else {
        if (arr->capacity == 0) ld_trap("ld_array_check", "a buffer, but a capacity of 0");
        if (arr->element_size == 0) ld_trap("ld_array_check", "a buffer, for elements of size 0");
    }
    size_t bytes;
    if (__builtin_mul_overflow(arr->capacity, arr->element_size, &bytes))
        ld_trap("ld_array_check", "a capacity whose size in bytes, times the element size, does not fit in a size_t");
    if (arr->capacity > arr->max_count) ld_trap("ld_array_check", "a capacity above the limit on the count, max_count");
    if (bytes > arr->max_bytes) ld_trap("ld_array_check", "a buffer whose size in bytes is above the limit, max_bytes");
    if (arr->count > arr->capacity) ld_trap("ld_array_check", "a count above the capacity");
}

/* ========================================================================
 * ld_hashmap — Hash map with Robin Hood open addressing
 *
 * Each map hashes its keys with SipHash-1-3 under a key of its own, for
 * the reasons <lightdata/hashmap.h> gives: where a key lands looks random
 * to whoever does not know the map's key, so the cost of an operation
 * does not depend on the keys chosen, and two maps place the same keys
 * differently. The hash is 64 bits, and each entry caches it, with its
 * key's length. A key's home slot is the hash's low bits, as many as the
 * table has slots, a power of two; slot indexes and distances are size_t.
 * An entry's distance, how many slots past its home slot it lies, is not
 * stored: it is its slot's index less its hash, modulo the capacity
 * (hashmap_distance), so an entry moved back a slot is one nearer home
 * with no field to change.
 *
 * A probe compares an entry's hash with the key's, then its length, then
 * its bytes: so no probe scans a key for its end, and only an entry of
 * the same 64-bit hash and length has its bytes read.
 *
 * The table and the keys' copies come from the map's allocator, the one
 * it was made with, which it keeps through destroy. A table of capacity
 * slots was allocated with exactly capacity * sizeof an entry bytes, and a
 * key's copy with its length + 1, its NUL, which its entry keeps: those
 * are the old sizes each free passes, as lightc's allocator asks. Its
 * tables are allocated zeroed, which every kind of allocator does.
 *
 * Two invariants bound the arithmetic below, beside the checks in
 * ld_hashmap_grown_size:
 *   - A table of capacity slots was allocated, so capacity * sizeof an
 *     entry fits in a size_t, and capacity is far below SIZE_MAX.
 *   - count stays at most 3/4 of capacity, as only a set of a key the map
 *     does not hold adds an entry, and it grows the table first when it
 *     must, and a shrink makes a table that holds the entries so. So
 *     count + 1 does not wrap, every table has an empty slot, and
 *     each walk along the slots below meets one, or stops sooner, within
 *     capacity steps: a distance is below capacity.
 *
 * A set of a key the map holds looks for it before anything else, and
 * replaces its value in its slot: it copies, allocates and moves nothing,
 * so it cannot fail, and leaves the generation where it was. A set of a
 * key the map does not hold makes each allocation it needs, and takes the
 * map's key when it has none, before it changes the map, so a failure of
 * any of them leaves the map as it was.
 *
 * The limits. key_bytes is the sum of length + 1 over the entries, the
 * size of each key's copy, which a set of a new key adds to and each
 * removal takes from; so the map holds capacity * sizeof an entry +
 * key_bytes bytes of its allocator's, which ld_hashmap_check sums again.
 * A set of a new key looks at the limits before it allocates anything,
 * with the table it will have, the larger one when it grows
 * (hashmap_within_limits): count + 1 entries against max_count, and that
 * table's bytes, key_bytes and the new copy's against max_bytes, a sum
 * that saturates at SIZE_MAX rather than wrap, and so passes every limit
 * but LD_NO_LIMIT. Nothing else makes the map hold more: a rekey's table
 * is of the size it replaces, and a shrink's smaller, so neither looks at
 * them, and the bytes held after either are no more than before.
 *
 * The longest distance. longest is at least the distance of every entry:
 * each write of an entry into a slot, by hashmap_place, gives the distance
 * it writes, and the most of them is kept. A growth, a shrink and a rekey
 * place every entry anew, into a table of no entries, and longest is then
 * the most of those, the table's own; ld_hashmap_clear empties the table and
 * sets it to 0. A removal moves entries back, each a slot nearer home, and
 * leaves longest as it was: an upper bound, not the table's own, which a
 * probe needs no more than. Where a set of a new key takes it past the
 * probe bound, hashmap_bound_passed rekeys the map, or counts it skipped,
 * once for each table: rekey_spent says the table did, and only a growth
 * or a shrink, which make a new table, set it back. So a rekey, at a cost
 * in proportion to the table, comes at most once for each growth or
 * shrink, whose own cost is of the same order, whatever keys are set. A
 * shrink that passes a bound spends its table's rekey at once, as a set
 * would ("The shrink", below). A rekey moves every entry, as a growth
 * does, and comes, as a growth does, only in a set of a key the map does
 * not hold or in a shrink, which no pass allows: never inside a pass.
 *
 * The stretches. A stretch is a run of entries in consecutive slots, each
 * past its home slot, with an entry in its home slot or an empty slot on
 * either side. A removal moves back the entries after its slot up to an
 * empty slot or one in its home slot: those of one stretch. A set of a new
 * key moves on the entries from where its probe stopped up to the next
 * empty slot, and leaves each of them, and itself unless it lies in its
 * home slot, past its home, in the one stretch that ends at that empty
 * slot. So the work of each is that of a stretch, and the stretches are
 * held to the shift bound, LD_HASHMAP_SHIFT_BOUND, as distances are to the
 * probe bound: a set of a new key that leaves a stretch longer than it
 * takes the map's key as known (hashmap_stretch_past), and calls for the
 * table's rekey, the same one the probe bound calls for. Only a set of a
 * new key makes a stretch longer, as a removal splits or shortens the one
 * it moves, and a clear leaves none; a shrink makes a new table, whose
 * stretches it measures ("The shrink", below). A growth places every entry anew, and
 * needs no look at its new table's stretches while the old table's rekey
 * was not spent. An entry lies past its home slot just when an entry of a
 * home slot before its own is carried into its slot, and how many are
 * carried into each slot of a run, which starts after an empty slot,
 * depends only on how many entries have each slot of it for their home.
 * Under the same hash, slot j of the old table, of c slots, is home to the
 * entries of slots j and j + c of the new one; so along a stretch of the
 * new table, folded onto the old, each slot is home to as many entries or
 * more, as many or more are carried into each, and the old table had a
 * stretch at least as long there. A run of the new table is shorter than
 * c, as it holds at most 3c/4 entries, so no slot is folded onto twice.
 * When the old table's rekey was spent, a growth walks the new table for
 * a stretch past the bound (hashmap_move_to). A rekey spends the table's
 * turn, whatever stretches it leaves. So, until a table's rekey is spent,
 * a removal moves, and a set of a new key moves on, at most the bound's
 * entries; the one set that passes the bound may have moved up to the
 * table's, as its rekey then moves every entry anyway.
 *
 * A pass, <lightdata/hashmap.h> says, is ld_hashmap_iterate,
 * ld_hashmap_remove_if or ld_hashmap_clear while it calls the caller's
 * function, or a cursor's, from the ld_hashmap_next that begins it to the
 * ld_hashmap_next or ld_hashmap_stop that ends it ("The cursor", below).
 * passes counts those going on, one inside another, and each call that
 * would add, remove or move an entry refuses, by ld_trap, while it is not
 * 0, but one: ld_hashmap_remove of the slot in pass_slot, which the one
 * pass of ld_hashmap_iterate sets before each call of its function, as a
 * cursor's pass begun alone does as ld_hashmap_next gives each entry, and
 * the removal then sets to SIZE_MAX, so the pass knows to look at that
 * slot again. A new value for a key the map holds moves no entry, so the
 * passes of ld_hashmap_iterate and ld_hashmap_remove_if allow it. That of
 * ld_hashmap_clear allows no change at all, a new value among them, while
 * clearing is set, which is from its first call of value_free to its last,
 * and so through any pass value_free makes inside it: value_free would
 * never be given a value set for an entry it was given, nor the value
 * replaced for one it was not given yet. clearing is a flag, not a count,
 * as ld_hashmap_clear is refused inside any other pass, its own among
 * them. generation moves on with each entry added or removed but that one
 * removal, and with each shrink, which moves every entry, so a pass that
 * finds it moved after its function returned, or a cursor at its next
 * call, knows the map changed by a path that did not check passes, and
 * stops the program too.
 *
 * Between the map's calls, and whenever a pass calls the caller's
 * function, the map also holds these, which ld_hashmap_check reads: an
 * empty slot is all zero, as the table is allocated zeroed and every
 * slot emptied is zeroed; a map with no key has a key of zeros; no pass
 * goes on over a map with no table, as each pass returns at once from an
 * empty map; pass_slot is SIZE_MAX but in a pass of ld_hashmap_iterate
 * begun outside any other, where it is the slot of the entry given until
 * that is removed; clearing is set only in ld_hashmap_clear's pass,
 * which leaves pass_slot SIZE_MAX, as ld_hashmap_remove_if's does; no
 * entry lies further from its home slot than longest, which is below the
 * capacity, and passes the probe bound only once rekey_spent is set; no
 * stretch is longer than the shift bound but once rekey_spent is set; and
 * rekeys and rekeys_skipped count one for each table that spent its
 * rekey, none for a map with no table, and no rekey made with the
 * caller's key.
 * ======================================================================== */

#define HASHMAP_INITIAL_CAPACITY 16

/* LD_PARANOID: ld_hashmap_check as each call that may change map returns
 * (see "The checkers, and LD_PARANOID" above), inside a pass too. */
#ifdef LD_PARANOID
static void hashmap_check_on_return(ld_hashmap *const *map) {
    ld_hashmap_check(*map);
}
#define HASHMAP_PARANOID(map) [[gnu::cleanup(hashmap_check_on_return)]] ld_hashmap *const hashmap_paranoid = (map)
#else
#define HASHMAP_PARANOID(map)
#endif

/* What a call that changes the map says, after its name, when it is made
 * inside a pass over the map, which it refuses with ld_trap. */
#define HASHMAP_IN_A_PASS                                                          \
    "called inside a pass over the same map, of ld_hashmap_iterate, "              \
    "ld_hashmap_remove_if, ld_hashmap_clear or a cursor of ld_hashmap_next, "      \
    "which allows no change but a new value for a key the map holds, outside "     \
    "ld_hashmap_clear's pass, and the removal of the key ld_hashmap_iterate "      \
    "gave its function, or ld_hashmap_next gave last, in the one pass going on"

/* What a pass that calls a function of the caller's says, after its name,
 * when the function returns with more or fewer passes going on than when
 * it was called: it began a cursor's pass that it did not end, which the
 * changes of the pass that called it would then skew, or ended one that
 * began outside it. */
#define HASHMAP_PASS_LEFT                                                          \
    "its function began a cursor's pass over the same map that was not over "     \
    "when it returned, or ended one that began outside it"

/* What ld_hashmap_set says, after its name, inside ld_hashmap_clear's pass,
 * which allows no change at all, a new value for a key the map holds
 * among them. */
#define HASHMAP_IN_CLEAR                                                           \
    "called inside ld_hashmap_clear's pass over the same map, which allows no "    \
    "change at all: value_free would never be given a new value set for an "       \
    "entry it was given, nor the value replaced for one it was not given yet"

/* The most entries a table of capacity slots holds: 3/4 of them, exactly,
 * as capacity is a power of two of at least 16. */
static size_t hashmap_limit(size_t capacity) {
    return capacity - capacity / 4;
}

/*
 * The probe bound of a table of capacity slots, a power of two of at least
 * 16: 2 log2(capacity) + 64. A set of a new key that leaves an entry more
 * slots than this past its home slot takes the map's key as known to
 * whoever chose the keys, and rekeys the map (hashmap_bound_passed).
 *
 * Why this bound. Under a key that whoever chooses the keys does not know,
 * each key's home slot is as good as random. An entry whose home slot is h
 * and which lies d or more slots past it means that every slot from the
 * start s of its run up to h + d holds an entry, and Robin Hood keeps the
 * entries of a run in the order of their home slots: so the L = h - s + 1
 * home slots from s to h are those of L + d keys or more. Of n keys in c
 * slots, those of L home slots are Binomial(n, L / c), whose tail at
 * L + d is at most that of a Poisson of mean nL / c (Anderson and Samuels,
 * 1967), and n is at most 3c/4. Summed over L, and over the c home slots,
 * the chance that any entry lies d or more past its home is at most c S(d),
 * where log2 S(d) is close to 2.98 - 0.794 d: each slot more divides it by
 * 1.73, and each doubling of the table needs 1.26 slots more for the same
 * odds. At this bound, c S(d) is below 2^-50 for every capacity, 2^-51.9
 * at 128 slots and 2^-66.6 at 2^32, and falls as the table grows, since
 * the bound grows by 2 with each doubling. A removal leaves the table that
 * its keys would make, so the chance holds after each set, however many
 * keys were removed before it: a billion sets pass the bound with a chance
 * below 2^-20, and a pass costs one rekey. Tables of up to 64 slots hold
 * at most 48 entries, so they never pass it.
 *
 * Measured on 2026-12-14, in 2.8 million maps of ld_hashmap_create of 16
 * to 2^22 slots, filled to 3/4 and then a quarter of them churned there,
 * a removal and a new key at a time, 724 million sets in all: no entry
 * lay further past its home than 49 slots, in a table of 2^20 slots,
 * whose bound is 104; and filled once, a table's longest was below 40 at
 * every size. The sum above is far from tight: at 1,024 slots it gives
 * 2^-2.9 for a longest of 20 or more, where 1 table in 2^11 reached it,
 * and the measured tail halves with each slot, where the sum's falls by
 * 1.73.
 *
 * What the margin costs: should the key be known, keys that all share a
 * home slot make a probe cost up to the bound before the rekey, some 100
 * slots at 2^20, against 2 or 3 under a secret key, and their sets spend
 * about bound^2 / 2 probes in all to reach it.
 */
static size_t hashmap_probe_bound(size_t capacity) {
    return 2 * (size_t)__builtin_ctzll((unsigned long long)capacity) + 64;
}

/*
 * The shift bound, LD_HASHMAP_SHIFT_BOUND of src/internal.h: no stretch of
 * more than 1,152 entries, at every capacity (see "The stretches" above).
 * A set of a new key that leaves a longer one takes the map's key as
 * known, as at the probe bound, and calls for the same rekey.
 *
 * Why this bound, and not the probe bound. A run of slots between two
 * empty ones is long far more often than an entry lies far past its home:
 * a run of w slots needs only w keys of home slots among them, where an
 * entry d past its home needs d more than that. Under a key that whoever
 * chooses the keys does not know, a stretch of m entries or more, left by
 * a set of a key whose home slot is h, lies in a run that starts after an
 * empty slot, at t, and ends at the slot e the set filled, of w = e - t + 1
 * slots, w > m, as the stretch starts after an entry in its home slot.
 * Every entry of slots t to e has its home slot among them, as none goes
 * past an empty slot; so w keys have their home slots in those w slots,
 * the set's own among them, at h. Of the n - 1 others, n at most 3c/4,
 * those of a window of w slots are Binomial(n - 1, w / c), whose tail at
 * w - 1 is at most that of a Poisson of mean 3w/4 (Anderson and Samuels,
 * 1967). Summed over w and over the w windows of w slots that hold h, the
 * chance is at most T(m), the sum for w past m of w P(Poisson(3w/4) >=
 * w - 1), where log2 T(m) falls by some 0.054 a slot, a halving of the
 * odds every 18 slots: far slower than a distance's 0.794. It is one
 * set's chance, which the table's size does not change. At 1,152, T is
 * 2^-51.7, and with the probe bound's chance a set passes either below
 * 2^-50: a billion sets pass one with a chance below 2^-20. A removal only
 * shortens or splits a stretch, and a growth from a table whose rekey is
 * not spent makes none longer than the old table had, so neither needs a
 * chance of its own. Tables of up to 1,024 slots hold at most 768 entries,
 * so they never pass it.
 *
 * Measured on 2026-12-15, in 3.73 million maps of ld_hashmap_create of 16
 * to 2^22 slots, each filled to 3/4 and then churned there, a removal and
 * a new key at a time, half as many again, 644 million sets in all: the
 * longest stretch a set left was 410 entries, in a table of 2^17 slots,
 * and the most a removal moved 361; none rekeyed. A set left a stretch of
 * 100 or more once in 730 sets, of 200 or more once in 2^15.7, of 300 once
 * in 2^21.2, and of 400 four times: about 2^-6 for each 100 entries more,
 * near the sum's own slope, which is far from tight in its constant.
 *
 * What the margin costs: should the key be known, keys laid out one to a
 * slot along a run, each in its home slot or one past it, make a set or a
 * removal move up to 1,152 entries of 32 bytes, against a few under a
 * secret key, before the rekey. And the bound has a cost of its own: a
 * set of a new key that lies past its home slot, in a map of more than
 * 1,152 entries, also reads back from its home slot over the entries past
 * theirs, to find where its stretch starts, at most 1,152 slots. Under a
 * secret key at a load near 3/4, that is some 6 slots, 4 for each set of
 * a new key, against the 8 or 9 its walk on to an empty slot reads: on a
 * laptop of 2018, a removal and a set of a new key took some 8 per cent
 * longer for it, 192 ns against 178, in a map of 12,000 entries, and a
 * fill of 100,000 keys some 3 per cent.
 */

size_t ld_hashmap_probe_bound(size_t capacity) {
    return hashmap_probe_bound(capacity);
}

/* The home slot of hash in a table of capacity slots: its low bits. */
static size_t hashmap_home(uint64_t hash, size_t capacity) {
    return (size_t)hash & (capacity - 1);
}

/* The slot after slot i, the first after the last. i < capacity. */
static size_t hashmap_next(size_t i, size_t capacity) {
    return (i + 1) & (capacity - 1);
}

/* How many slots past its home slot the entry in slot i lies, counting on
 * from the home slot and round the end of the table: below capacity. */
static size_t hashmap_distance(const ld_hashmap_entry *entries, size_t i, size_t capacity) {
    return (i - (size_t)entries[i].hash) & (capacity - 1);
}

/* The hash of the length bytes of key, under the map's key. */
static uint64_t hashmap_hash(const ld_hashmap *map, const char *key, size_t length) {
    return ld_siphash13(map->hash_key, key, length);
}

/* A copy of key, its length bytes and its NUL, from the map's allocator,
 * or NULL. Those bytes are in memory, so length + 1 does not wrap. */
static char *hashmap_copy_key(const ld_hashmap *map, const char *key, size_t length) {
    lc_result_ptr alloc = lc_allocator_allocate(map->allocator, length + 1, 1);
    if (lc_ptr_is_err(alloc)) return NULL;
    char *copy = alloc.value;
    lc_bytes_copy(copy, key, length + 1);
    return copy;
}

/* Where a probe for a key stopped: at the key's slot, when found, or else
 * at the slot a new key of its hash goes to, an empty slot or an entry
 * nearer its home than the key would be, with the key's distance there. */
typedef struct {
    size_t slot;
    size_t distance;
    bool   found;
} hashmap_probe;

/* Look for key, of length bytes and hash hash, in the map's table, which
 * it has. The walk from its home slot stops at an empty slot or at an
 * entry nearer its own home than key would be to its: Robin Hood would
 * have put key before that entry.
 *
 * This, hashmap_slot_of and hashmap_remove_slot are always inlined: called,
 * with the probe returned through memory, they cost a set and a removal
 * about 8 ns more than the code before them did (bench_containers'
 * set+remove), where inlined they cost about what it did. */
[[gnu::always_inline]]
static inline hashmap_probe hashmap_look(const ld_hashmap *map, const char *key, size_t length,
                                         uint64_t hash) {
    size_t capacity = map->capacity;
    size_t i = hashmap_home(hash, capacity);
    for (size_t distance = 0;; distance++) {
        const ld_hashmap_entry *entry = &map->entries[i];
        if (entry->key == NULL || distance > hashmap_distance(map->entries, i, capacity))
            return (hashmap_probe){ .slot = i, .distance = distance, .found = false };
        if (entry->hash == hash && entry->length == length &&
            lc_bytes_compare(entry->key, key, length) == 0)
            return (hashmap_probe){ .slot = i, .distance = distance, .found = true };
        i = hashmap_next(i, capacity);
    }
}

/* The slot that holds key, or SIZE_MAX, which is no slot, when the map
 * does not hold it. */
[[gnu::always_inline]]
static inline size_t hashmap_slot_of(const ld_hashmap *map, const char *key) {
    if (map->count == 0) return SIZE_MAX;
    size_t length = lc_string_length(key);
    hashmap_probe at = hashmap_look(map, key, length, hashmap_hash(map, key, length));
    return at.found ? at.slot : SIZE_MAX;
}

/* What hashmap_place did: the most slots past its home of any entry it
 * wrote, and the slot it wrote last, the empty one its walk stopped at. */
typedef struct {
    size_t reach;
    size_t end;
} hashmap_placed;

/* Put incoming, which no entry of the table has the key of, in slot i,
 * where its distance is distance: its home slot with 0, or where a probe
 * for its key stopped. Each entry from there on that lies nearer its home
 * than the one carried does gives its slot up to it and is carried on, as
 * Robin Hood places them, up to the first empty slot. Returns that slot,
 * and the most slots past its home of any entry it wrote: the distance
 * carried grows by one a slot and drops only at a write, so that is the
 * most of the distances at each write and at the last. */
static hashmap_placed hashmap_place(ld_hashmap_entry *entries, size_t capacity, size_t i,
                                    size_t distance, ld_hashmap_entry incoming) {
    size_t reach = 0;
    while (entries[i].key != NULL) {
        size_t resident = hashmap_distance(entries, i, capacity);
        if (distance > resident) {
            ld_hashmap_entry carried = entries[i];
            entries[i] = incoming;
            incoming = carried;
            if (distance > reach) reach = distance;
            distance = resident;
        }
        distance++;
        i = hashmap_next(i, capacity);
    }
    entries[i] = incoming;
    return (hashmap_placed){ .reach = distance > reach ? distance : reach, .end = i };
}

/* The first empty slot of a table that holds an entry. There is one, as
 * count stays below capacity. */
static size_t hashmap_first_empty(const ld_hashmap *map) {
    size_t slot = 0;
    while (map->entries[slot].key != NULL) slot++;
    return slot;
}

/* Whether the entry in slot i lies past its home slot: an entry, and not
 * in its home slot. */
static bool hashmap_displaced(const ld_hashmap_entry *entries, size_t i, size_t capacity) {
    return entries[i].key != NULL && hashmap_distance(entries, i, capacity) != 0;
}

/*
 * Whether the stretch that a set of a new key left is longer than the
 * shift bound. The set placed a key of home slot home, and wrote last into
 * slot end, the empty slot its walk stopped at. A table of no more entries
 * than the bound has no such stretch. When the key lies in its home slot,
 * it found that slot empty, end is that slot, and the set made no stretch.
 * Otherwise every slot from the one after home on to end holds an entry
 * past its home, the key's among them: those up to the key's slot, as its
 * probe went on past them, and the rest, as each was carried on a slot or
 * passed over. The stretch is those, and the entries before them, back
 * from home, that lie past their own home slots. The walk back reads a
 * slot at a time and stops as soon as the stretch is known to pass the
 * bound, so it reads no more slots than the bound.
 */
static bool hashmap_stretch_past(const ld_hashmap *map, size_t home, size_t end) {
    if (map->count <= LD_HASHMAP_SHIFT_BOUND) return false;
    const ld_hashmap_entry *entries = map->entries;
    size_t capacity = map->capacity;
    if (hashmap_distance(entries, end, capacity) == 0) return false;
    size_t length = (end - home) & (capacity - 1);
    for (size_t i = home; length <= LD_HASHMAP_SHIFT_BOUND; i = (i - 1) & (capacity - 1)) {
        if (!hashmap_displaced(entries, i, capacity)) return false;
        length++;
    }
    return true;
}

/* Whether any stretch of the map's table is longer than the shift bound:
 * a walk of every slot, from the one after an empty slot round to it, as
 * no stretch goes past an empty slot. For a growth from a table whose
 * rekey was spent, so it is rare. */
[[gnu::noinline, gnu::cold]]
static bool hashmap_has_stretch_past(const ld_hashmap *map) {
    if (map->count <= LD_HASHMAP_SHIFT_BOUND) return false;
    size_t capacity = map->capacity, start = hashmap_first_empty(map), length = 0;
    for (size_t i = hashmap_next(start, capacity); i != start; i = hashmap_next(i, capacity)) {
        if (!hashmap_displaced(map->entries, i, capacity)) length = 0;
        else if (++length > LD_HASHMAP_SHIFT_BOUND) return true;
    }
    return false;
}

bool ld_hashmap_grown_size(size_t capacity, size_t *slots, size_t *bytes) {
    size_t grown = HASHMAP_INITIAL_CAPACITY, size;
    if (capacity != 0 && __builtin_mul_overflow(capacity, (size_t)2, &grown)) return false;
    if (__builtin_mul_overflow(grown, sizeof(ld_hashmap_entry), &size)) return false;
    *slots = grown;
    *bytes = size;
    return true;
}

/* The size in bytes of the map's table, of capacity slots, which was
 * allocated, so it fits; 0 with no table. */
static size_t hashmap_table_bytes(const ld_hashmap *map) {
    return map->capacity * sizeof(ld_hashmap_entry);
}

/* A table of slots slots, all empty, from the map's allocator, or NULL
 * when it cannot give it. bytes is its size, which fits. */
static ld_hashmap_entry *hashmap_allocate_table(const ld_hashmap *map, size_t bytes) {
    lc_result_ptr alloc = lc_allocator_allocate_zeroed(map->allocator, bytes, _Alignof(ld_hashmap_entry));
    return lc_ptr_is_err(alloc) ? NULL : alloc.value;
}

/* Free a table that the map's allocator gave, of slots slots. */
static void hashmap_free_table(const ld_hashmap *map, ld_hashmap_entry *table, size_t slots) {
    lc_allocator_free(map->allocator, table, slots * sizeof(ld_hashmap_entry));
}

/* Free the copy of the key of entry, which holds one. */
static void hashmap_free_key(const ld_hashmap *map, const ld_hashmap_entry *entry) {
    lc_allocator_free(map->allocator, entry->key, entry->length + 1);
}

/* The bytes the map holds from its allocator: its table and its keys'
 * copies. Both are in memory, so the sum fits in a size_t. */
static size_t hashmap_held_bytes(const ld_hashmap *map) {
    return hashmap_table_bytes(map) + map->key_bytes;
}

/* Whether a set of a new key of length bytes, with the map's table then
 * of table_bytes, keeps the map within its limits: error 0;
 * LC_ERR_INVAL when a limit is 0; LC_ERR_NOSPC when the map would hold
 * more entries than max_count, or more bytes than max_bytes. The key is in
 * memory, so length + 1 does not wrap; the sums saturate, as the section's
 * comment says. */
static lc_result hashmap_within_limits(const ld_hashmap *map, size_t table_bytes, size_t length) {
    if (map->max_count == 0 || map->max_bytes == 0) return lc_err(LC_ERR_INVAL);
    if (map->count >= map->max_count) return lc_err(LC_ERR_NOSPC);
    size_t bytes;
    if (__builtin_add_overflow(map->key_bytes, length + 1, &bytes) ||
        __builtin_add_overflow(bytes, table_bytes, &bytes))
        bytes = SIZE_MAX;
    if (bytes > map->max_bytes) return lc_err(LC_ERR_NOSPC);
    return lc_ok(0);
}

/* Place each entry of the map's table in table, of slots slots, all empty:
 * by the hash it holds when key is NULL, else by its hash under key, which
 * it then holds. Returns the most slots past its home slot of any entry
 * of table: an entry only moves on as others are placed, so that is the
 * most hashmap_place gave. The map's own table is not changed. */
static size_t hashmap_place_all(const ld_hashmap *map, ld_hashmap_entry *table, size_t slots,
                                const uint8_t *key) {
    size_t longest = 0;
    for (size_t i = 0; i < map->capacity; i++) {
        ld_hashmap_entry entry = map->entries[i];
        if (entry.key == NULL) continue;
        if (key != NULL) entry.hash = ld_siphash13(key, entry.key, entry.length);
        size_t reach = hashmap_place(table, slots, hashmap_home(entry.hash, slots), 0, entry).reach;
        if (reach > longest) longest = reach;
    }
    return longest;
}

/* Move each entry of the map to its place in table, of slots slots, which
 * hashmap_new_table made for it, then free the old table. The new table
 * has a longest distance of its own, and a rekey not spent. Returns
 * whether it has a stretch past the shift bound, which only a table whose
 * rekey was spent can leave it (see "The stretches" above), so only then
 * is it looked for. It cannot fail. */
static bool hashmap_move_to(ld_hashmap *map, ld_hashmap_entry *table, size_t slots) {
    bool spent = map->rekey_spent;
    size_t longest = hashmap_place_all(map, table, slots, NULL);
    if (map->entries != NULL) hashmap_free_table(map, map->entries, map->capacity);
    map->entries     = table;
    map->capacity    = slots;
    map->longest     = longest;
    map->rekey_spent = false;
    return spent && hashmap_has_stretch_past(map);
}

/*
 * The rekey: move every entry to a new table of the map's size, placed by
 * its hash under a new key from lc_random_bytes, then free the old table
 * and wipe the old key, with ld_wipe, before the new one takes its place.
 * The new key is drawn into this frame, which ld_wipe wipes too once it is
 * copied. True when done; false when the table or the key cannot be had,
 * and then the map is as it was, with nothing allocated.
 *
 * A new table rather than the old one reworked in place, which would need
 * no second table but either a mark on each entry moved, for which an
 * entry has no room, or a sort of the entries by their new home slots and
 * care where a run wraps round the end: a rekey comes at most once a
 * growth, so the plainer way is taken. Its cost is a second table, for as
 * long as the rekey takes, as a growth has one; a hash of each key, in
 * time in proportion to its length; and a placement of each entry, about
 * what a growth of the table takes.
 */
static bool hashmap_rehash_under_a_new_key(ld_hashmap *map) {
    /* A table of map->capacity slots was allocated: its size fits. */
    ld_hashmap_entry *table = hashmap_allocate_table(map, hashmap_table_bytes(map));
    if (table == NULL) return false;
    uint8_t key[sizeof map->hash_key];
    if (lc_is_err(lc_random_bytes(key, sizeof key))) {
        ld_wipe(key, sizeof key);   /* none of it is to be used */
        hashmap_free_table(map, table, map->capacity);
        return false;
    }
    map->longest = hashmap_place_all(map, table, map->capacity, key);
    hashmap_free_table(map, map->entries, map->capacity);
    map->entries = table;
    ld_wipe(map->hash_key, sizeof map->hash_key);
    lc_bytes_copy(map->hash_key, key, sizeof key);
    ld_wipe(key, sizeof key);
    return true;
}

/* A set of a new key took the map's longest distance past the probe bound,
 * or left a stretch past the shift bound, or grew the table into one that
 * has such a stretch, or a shrink made one that passes either, and the
 * table's rekey is not spent: spend it, by a rekey, which places every
 * entry anew under the new key, or by a skip when the key is the caller's,
 * which the map never replaces, or the rekey cannot be done. Each count
 * stays below 2^8, at most one for each table since the map was made,
 * destroyed or shrunk, each larger than the one before: a capacity is a
 * power of two from 16 whose table's size in bytes fits in a size_t, so
 * there are at most 55 of them, 2^4 to 2^58 slots of 32 bytes. Kept out
 * of ld_hashmap_set's code, as it is rare. */
[[gnu::noinline, gnu::cold]]
static void hashmap_bound_passed(ld_hashmap *map) {
    map->rekey_spent = true;
    if (!map->callers_key && hashmap_rehash_under_a_new_key(map)) map->rekeys++;
    else map->rekeys_skipped++;
}

size_t ld_hashmap_rekeys(const ld_hashmap *map, size_t *skipped) {
    *skipped = map->rekeys_skipped;
    return map->rekeys;
}

ld_hashmap ld_hashmap_create_with(lc_allocator allocator, ld_limits limits) {
    ld_hashmap map = {
        .entries    = NULL,
        .capacity   = 0,
        .count      = 0,
        .generation = 0,
        .passes     = 0,
        .pass_slot  = SIZE_MAX,
        .longest    = 0,
        .hash_key   = {0},
        .keyed      = false,
        .clearing   = false,
        .callers_key = false,
        .rekey_spent = false,
        .rekeys     = 0,
        .rekeys_skipped = 0,
        .allocator  = allocator,
        .max_count  = limits.max_count,
        .max_bytes  = limits.max_bytes,
        .key_bytes  = 0,
    };
    return map;
}

ld_hashmap ld_hashmap_create_keyed_with(const uint8_t key[16], lc_allocator allocator, ld_limits limits) {
    ld_hashmap map = ld_hashmap_create_with(allocator, limits);
    lc_bytes_copy(map.hash_key, key, sizeof map.hash_key);
    map.keyed = true;
    map.callers_key = true;
    return map;
}

/* The generation goes on counting, and is not set back to 0, so that what
 * held the map's generation before sees a change. The allocator and the
 * limits stay. */
void ld_hashmap_destroy(ld_hashmap *map) {
    HASHMAP_PARANOID(map);
    if (map->passes != 0) ld_trap("ld_hashmap_destroy", HASHMAP_IN_A_PASS);
    if (map->entries) {
        for (size_t i = 0; i < map->capacity; i++) {
            if (map->entries[i].key != NULL) hashmap_free_key(map, &map->entries[i]);
        }
        hashmap_free_table(map, map->entries, map->capacity);
    }
    map->entries  = NULL;
    map->capacity = 0;
    map->count    = 0;
    map->key_bytes = 0;
    map->generation++;
    map->pass_slot = SIZE_MAX;
    map->longest  = 0;
    ld_wipe(map->hash_key, sizeof map->hash_key);
    map->keyed    = false;
    map->callers_key = false;
    map->rekey_spent = false;
    map->rekeys   = 0;
    map->rekeys_skipped = 0;
}

lc_result ld_hashmap_set(ld_hashmap *map, const char *key, void *value) {
    HASHMAP_PARANOID(map);
    size_t length = lc_string_length(key);

    /* A key the map holds: its value is replaced in its slot, and nothing
     * else changes, so this is no change the passes of ld_hashmap_iterate
     * and ld_hashmap_remove_if forbid; ld_hashmap_clear's allows none. A
     * map with a table has its key. Each check of clearing is on a path of
     * its own, so a set outside a pass pays for one test of it at most. */
    bool hashed = map->capacity != 0;
    uint64_t hash = 0;
    hashmap_probe at = { .slot = 0, .distance = 0, .found = false };
    if (hashed) {
        hash = hashmap_hash(map, key, length);
        at = hashmap_look(map, key, length, hash);
        if (at.found) {
            if (map->clearing) ld_trap("ld_hashmap_set", HASHMAP_IN_CLEAR);
            map->entries[at.slot].value = value;
            return lc_ok(0);
        }
    }

    /* A new key, which every pass forbids. */
    if (map->passes != 0) {
        if (map->clearing) ld_trap("ld_hashmap_set", HASHMAP_IN_CLEAR);
        ld_trap("ld_hashmap_set", HASHMAP_IN_A_PASS);
    }

    /* What can fail comes first, before the map changes: the size of the
     * larger table, when one more entry would fill more than 3/4 of the
     * slots, and the limits, which allocate nothing; then the key's copy,
     * that table, and, for a map of ld_hashmap_create with no table yet,
     * its key. Each failure gives back what came before it. */
    bool grows = map->capacity == 0 || map->count + 1 > hashmap_limit(map->capacity);
    size_t slots = 0, table_bytes = hashmap_table_bytes(map);
    if (grows && !ld_hashmap_grown_size(map->capacity, &slots, &table_bytes)) return lc_err(LC_ERR_NOMEM);
    lc_result within = hashmap_within_limits(map, table_bytes, length);
    if (lc_is_err(within)) return within;
    char *copy = hashmap_copy_key(map, key, length);
    if (copy == NULL) return lc_err(LC_ERR_NOMEM);
    const ld_hashmap_entry copied = { .key = copy, .length = length };
    ld_hashmap_entry *table = NULL;
    if (grows) {
        table = hashmap_allocate_table(map, table_bytes);
        if (table == NULL) {
            hashmap_free_key(map, &copied);
            return lc_err(LC_ERR_NOMEM);
        }
    }
    if (!map->keyed) {
        lc_result drawn = lc_random_bytes(map->hash_key, sizeof map->hash_key);
        if (lc_is_err(drawn)) {
            ld_wipe(map->hash_key, sizeof map->hash_key);   /* none of it is to be used */
            if (table != NULL) hashmap_free_table(map, table, slots);
            hashmap_free_key(map, &copied);
            return drawn;
        }
        map->keyed = true;
    }

    /* Nothing fails from here: a rekey that cannot be done is skipped. */
    if (!hashed) hash = hashmap_hash(map, key, length);
    ld_hashmap_entry incoming = { .key = copy, .value = value, .hash = hash, .length = length };
    hashmap_placed placed;
    bool inherited = false;   /* a stretch past the shift bound, from a growth */
    if (table != NULL) {
        inherited = hashmap_move_to(map, table, slots);
        placed = hashmap_place(map->entries, map->capacity, hashmap_home(hash, map->capacity), 0, incoming);
    } else {
        placed = hashmap_place(map->entries, map->capacity, at.slot, at.distance, incoming);
    }
    map->count++;
    map->key_bytes += length + 1;   /* within max_bytes, so no wrap */
    map->generation++;
    if (placed.reach > map->longest) map->longest = placed.reach;
    if (!map->rekey_spent && (map->longest > hashmap_probe_bound(map->capacity) || inherited ||
                              hashmap_stretch_past(map, hashmap_home(hash, map->capacity), placed.end)))
        hashmap_bound_passed(map);
    return lc_ok(0);
}

bool ld_hashmap_find(const ld_hashmap *map, const char *key, void **value) {
    size_t slot = hashmap_slot_of(map, key);
    *value = slot == SIZE_MAX ? NULL : map->entries[slot].value;
    return slot != SIZE_MAX;
}

/* Remove the entry in slot idx, free its key's copy, and give its value.
 * The entries after it, up to an empty slot or one in its home slot, move
 * back a slot each, as Robin Hood keeps them, each one slot nearer its
 * home: so none moves past an empty slot, and no empty slot is filled.
 * They are those of one stretch, so at most the shift bound's entries
 * while the table's rekey is not spent, and that stretch only shortens, or
 * splits where an entry comes to its home slot. longest stays as it was,
 * an upper bound still, as no entry moves further from its home. */
[[gnu::always_inline]]
static inline void *hashmap_remove_slot(ld_hashmap *map, size_t idx) {
    void *removed_value = map->entries[idx].value;
    map->key_bytes -= map->entries[idx].length + 1;
    hashmap_free_key(map, &map->entries[idx]);

    size_t empty = idx;
    size_t next  = hashmap_next(idx, map->capacity);
    while (map->entries[next].key != NULL && hashmap_distance(map->entries, next, map->capacity) > 0) {
        map->entries[empty] = map->entries[next];
        empty = next;
        next = hashmap_next(next, map->capacity);
    }
    map->entries[empty].key    = NULL;
    map->entries[empty].value  = NULL;
    map->entries[empty].hash   = 0;
    map->entries[empty].length = 0;

    map->count--;
    return removed_value;
}

bool ld_hashmap_remove(ld_hashmap *map, const char *key, void **value) {
    HASHMAP_PARANOID(map);
    size_t idx = hashmap_slot_of(map, key);
    if (idx == SIZE_MAX) {
        if (value != NULL) *value = NULL;
        return false;
    }

    if (map->passes == 0) {
        map->generation++;
    } else {
        /* The one removal a pass allows: the function of the one pass of
         * ld_hashmap_iterate removes the key it was given. The removal
         * does not move the generation, and tells the pass it was made. */
        if (map->passes != 1 || idx != map->pass_slot)
            ld_trap("ld_hashmap_remove", HASHMAP_IN_A_PASS);
        map->pass_slot = SIZE_MAX;
    }
    void *removed = hashmap_remove_slot(map, idx);
    if (value != NULL) *value = removed;
    return true;
}

bool ld_hashmap_contains(const ld_hashmap *map, const char *key) {
    return hashmap_slot_of(map, key) != SIZE_MAX;
}

size_t ld_hashmap_count(const ld_hashmap *map) {
    return map->count;
}

/*
 * The pass starts after an empty slot, start, and ends when it comes back
 * to it. No run of entries crosses start: a run ends at an empty slot.
 * Nor does a removal, the one change of the table the pass allows, fill
 * start, or move an entry the pass gave: it moves back only the entries
 * of the run after the slot removed, which the pass has not reached, and
 * stops at an empty slot, start at the latest. One of those moves into the
 * slot removed, which the pass then looks at again. So it gives each entry
 * it started with once. A new value for a key the map holds, the other
 * change the pass allows, moves no entry at all. A pass inside another
 * leaves pass_slot to the outer one, and ld_hashmap_remove refuses every
 * removal while two are going on.
 */
void ld_hashmap_iterate(ld_hashmap *map,
                        bool (*func)(const char *key, void *value, void *user_data),
                        void *user_data) {
    HASHMAP_PARANOID(map);
    if (map->count == 0) return;
    size_t start = hashmap_first_empty(map);
    bool inner = map->passes != 0;
    uint64_t generation = map->generation;
    size_t passes = ++map->passes;

    size_t i = hashmap_next(start, map->capacity);
    while (i != start) {
        const ld_hashmap_entry *entry = &map->entries[i];
        if (entry->key == NULL) {
            i = hashmap_next(i, map->capacity);
            continue;
        }
        if (!inner) map->pass_slot = i;
        bool go_on = func(entry->key, entry->value, user_data);
        if (map->generation != generation)
            ld_trap("ld_hashmap_iterate", "the map changed inside the pass, other than by a new "
                                          "value for a key it holds or the removal of the key "
                                          "it gave its function");
        if (map->passes != passes) ld_trap("ld_hashmap_iterate", HASHMAP_PASS_LEFT);
        bool removed = !inner && map->pass_slot == SIZE_MAX;
        if (!go_on) break;
        if (!removed) i = hashmap_next(i, map->capacity);
    }

    map->passes--;
    if (!inner) map->pass_slot = SIZE_MAX;
}

/* Like ld_hashmap_iterate's pass, from an empty slot, but the removals are
 * its own, and none of predicate's. A new value that predicate gives the
 * key of slot i stays in slot i, so the removal of slot i takes it. */
size_t ld_hashmap_remove_if(ld_hashmap *map,
                            bool (*predicate)(const char *key, void *value, void *context),
                            void *context) {
    HASHMAP_PARANOID(map);
    if (map->passes != 0) ld_trap("ld_hashmap_remove_if", HASHMAP_IN_A_PASS);
    if (map->count == 0) return 0;
    size_t start = hashmap_first_empty(map), removed = 0;
    uint64_t generation = map->generation;
    map->passes = 1;
    map->pass_slot = SIZE_MAX;     /* so ld_hashmap_remove refuses every key */

    size_t i = hashmap_next(start, map->capacity);
    while (i != start) {
        const ld_hashmap_entry *entry = &map->entries[i];
        if (entry->key == NULL) {
            i = hashmap_next(i, map->capacity);
            continue;
        }
        bool goes = predicate(entry->key, entry->value, context);
        if (map->generation != generation)
            ld_trap("ld_hashmap_remove_if", "the map changed inside the pass");
        if (map->passes != 1) ld_trap("ld_hashmap_remove_if", HASHMAP_PASS_LEFT);
        if (goes) {
            (void)hashmap_remove_slot(map, i);
            removed++;              /* and look at slot i again */
        } else {
            i = hashmap_next(i, map->capacity);
        }
    }

    map->passes = 0;
    if (removed != 0) map->generation++;
    return removed;
}

/* value_free sees every entry before any is removed; then every slot is
 * emptied, with no entry to move. While it runs, clearing makes
 * ld_hashmap_set refuse even a new value, so each value value_free is
 * given is one the map held when the call began, and each of those is
 * given. */
void ld_hashmap_clear(ld_hashmap *map, void (*value_free)(void *value)) {
    HASHMAP_PARANOID(map);
    if (map->passes != 0) ld_trap("ld_hashmap_clear", HASHMAP_IN_A_PASS);
    if (map->count == 0) {
        map->longest = 0;   /* no entry: the table's own, as below */
        return;
    }

    if (value_free != NULL) {
        uint64_t generation = map->generation;
        map->passes = 1;
        map->pass_slot = SIZE_MAX;
        map->clearing = true;
        for (size_t i = 0; i < map->capacity; i++) {
            if (map->entries[i].key == NULL) continue;
            value_free(map->entries[i].value);
            if (map->generation != generation)
                ld_trap("ld_hashmap_clear", "the map changed inside the pass");
            if (map->passes != 1) ld_trap("ld_hashmap_clear", HASHMAP_PASS_LEFT);
        }
        map->clearing = false;
        map->passes = 0;
    }

    for (size_t i = 0; i < map->capacity; i++) {
        if (map->entries[i].key != NULL) hashmap_free_key(map, &map->entries[i]);
        map->entries[i].key    = NULL;
        map->entries[i].value  = NULL;
        map->entries[i].hash   = 0;
        map->entries[i].length = 0;
    }
    map->count = 0;
    map->key_bytes = 0;
    map->longest = 0;      /* the table's own; its rekey stays as it was */
    map->generation++;
}

/* ------------------------------------------------------------------------
 * The cursor. Its pass is ld_hashmap_iterate's, from an empty slot round
 * to it, cut into calls: the first ld_hashmap_next that finds an entry
 * begins it, in the map's passes as iterate's is, and the one that comes
 * back to the empty slot, or ld_hashmap_stop, ends it. Between the calls
 * the caller does what iterate's function may, under the same rules, as
 * the map counts the pass: a pass begun outside any other is the one whose
 * slot pass_slot holds, so the removal of the key it gave last is the one
 * it allows, and that removal tells it to look at the slot again. Its
 * phase says which it is:
 *
 *   CURSOR_NEW     all zero: no pass begun
 *   CURSOR_ALONE   a pass begun outside any other, that marks its slot
 *   CURSOR_INSIDE  a pass begun inside another, that marks none
 *   CURSOR_OVER    the pass ended, or none was begun over an empty map
 *
 * A pass of a cursor may end before or after the passes around it, as the
 * caller ends it, where iterate's ends inside the one that called its
 * function: so the passes that call a function of the caller's check, as
 * it returns, that it left as many passes going on as it found
 * (HASHMAP_PASS_LEFT), so that a cursor begun inside remove_if's predicate
 * is over before remove_if moves an entry. Passes begun outside them may
 * end in any order: none but the one alone marks a slot, and while a pass
 * is going on no other begins alone, so the slot is that one's.
 * ------------------------------------------------------------------------ */

enum { CURSOR_NEW = 0, CURSOR_ALONE = 1, CURSOR_INSIDE = 2, CURSOR_OVER = 3 };

/* What next and stop say, after their names, of a cursor that is not one
 * of these phases, or whose pass is not over the map they are given. */
#define CURSOR_NOT_THE_MAPS                                                       \
    "the cursor's pass is not over this map: a cursor of another map, one "     \
    "never set to zero, or a map made again during the pass"
#define CURSOR_CHANGED                                                            \
    "the map changed during the cursor's pass, other than by a new value for "  \
    "a key it holds or the removal of the key the cursor gave last"

/* The cursor's pass going on over map, as each call on it checks: its
 * map, a pass going on and the generation it began with. CALL is a string
 * literal, the public function's name. */
#define HASHMAP_CURSOR_GOING_ON(map, cursor, CALL)                                       \
    do {                                                                                 \
        if ((cursor)->map != (map) || (map)->passes == 0 || (cursor)->slot >= (map)->capacity) \
            ld_trap(CALL, CURSOR_NOT_THE_MAPS);                                          \
        if ((map)->generation != (cursor)->generation) ld_trap(CALL, CURSOR_CHANGED);    \
    } while (0)

static void hashmap_cursor_end(ld_hashmap *map, ld_hashmap_cursor *cursor) {
    map->passes--;
    if (cursor->phase == CURSOR_ALONE) map->pass_slot = SIZE_MAX;
    cursor->phase = CURSOR_OVER;
}

bool ld_hashmap_next(ld_hashmap *map, ld_hashmap_cursor *cursor, const char **key, void **value) {
    HASHMAP_PARANOID(map);
    size_t i;
    switch (cursor->phase) {
    case CURSOR_NEW:
        if (map->count == 0) {
            cursor->phase = CURSOR_OVER;   /* no entry to give, and no pass, as iterate */
            break;
        }
        cursor->map        = map;
        cursor->start      = hashmap_first_empty(map);
        cursor->slot       = cursor->start;
        cursor->generation = map->generation;
        cursor->phase      = map->passes == 0 ? CURSOR_ALONE : CURSOR_INSIDE;
        map->passes++;
        i = hashmap_next(cursor->start, map->capacity);
        goto walk;
    case CURSOR_ALONE:
    case CURSOR_INSIDE:
        HASHMAP_CURSOR_GOING_ON(map, cursor, "ld_hashmap_next");
        i = cursor->slot;
        /* The removal of the key given last empties its slot, or moves the
         * next entry of its run into it: look at it again. */
        if (cursor->phase != CURSOR_ALONE || map->pass_slot != SIZE_MAX) i = hashmap_next(i, map->capacity);
        goto walk;
    case CURSOR_OVER:
        break;
    default:
        ld_trap("ld_hashmap_next", CURSOR_NOT_THE_MAPS);
    }
    *key = NULL;
    if (value != NULL) *value = NULL;
    return false;

walk:
    for (; i != cursor->start; i = hashmap_next(i, map->capacity)) {
        const ld_hashmap_entry *entry = &map->entries[i];
        if (entry->key == NULL) continue;
        cursor->slot = i;
        if (cursor->phase == CURSOR_ALONE) map->pass_slot = i;
        *key = entry->key;
        if (value != NULL) *value = entry->value;
        return true;
    }
    hashmap_cursor_end(map, cursor);
    *key = NULL;
    if (value != NULL) *value = NULL;
    return false;
}

void ld_hashmap_stop(ld_hashmap *map, ld_hashmap_cursor *cursor) {
    HASHMAP_PARANOID(map);
    switch (cursor->phase) {
    case CURSOR_NEW:
    case CURSOR_OVER:
        cursor->phase = CURSOR_OVER;
        return;
    case CURSOR_ALONE:
    case CURSOR_INSIDE:
        HASHMAP_CURSOR_GOING_ON(map, cursor, "ld_hashmap_stop");
        hashmap_cursor_end(map, cursor);
        return;
    default:
        ld_trap("ld_hashmap_stop", CURSOR_NOT_THE_MAPS);
    }
}

/* ------------------------------------------------------------------------
 * The shrink. The smallest table that holds the entries, no more than 3/4
 * full, a power of two of at least 16, or none for no entries: so its
 * slots are fewer than 8/3 for each entry, or 16, as just after a growth.
 *
 * The entries move to the new table by the hash each holds, under the
 * map's key, as in a growth, and nothing moves until the table is had: a
 * shrink that cannot have it leaves the map as it was. A growth needs no
 * look at its new table's stretches while the old table's rekey was not
 * spent, but a shrink folds several slots of the old table onto one of the
 * new, and so may make an entry lie further from home, or a stretch
 * longer, than any of the old: it measures both, as its walk of every
 * slot costs what its placement does. The new table has a rekey of its
 * own, not spent, as a growth's has; one that passes either bound spends
 * it at once, by hashmap_bound_passed, as a set of a new key would: a map
 * of ld_hashmap_create rekeys, and one of the caller's key counts it
 * skipped. Keys placed at random pass with the chance a set has, below
 * 2^-50, as a table holds the same keys alike however it came by them.
 *
 * A shrink begins the count of rekeys anew, as destroy does: rekeys and
 * rekeys_skipped count those of the tables since the map was made,
 * destroyed or shrunk, which are of 16 slots or more up to its capacity,
 * one of each size, so their count stays within what ld_hashmap_check
 * allows, and below 2^8.
 * ------------------------------------------------------------------------ */

/* The slots of the smallest table that holds count entries, or 0 for
 * none. count is at most 3/4 of a table the map has, so the walk stops at
 * or below that table's size. */
static size_t hashmap_fitted_size(size_t count) {
    if (count == 0) return 0;
    size_t slots = HASHMAP_INITIAL_CAPACITY;
    while (hashmap_limit(slots) < count) slots *= 2;
    return slots;
}

lc_result ld_hashmap_shrink(ld_hashmap *map) {
    HASHMAP_PARANOID(map);
    if (map->passes != 0) ld_trap("ld_hashmap_shrink", HASHMAP_IN_A_PASS);
    size_t slots = hashmap_fitted_size(map->count);
    if (slots >= map->capacity) return lc_ok(0);   /* no smaller table, or no table */

    ld_hashmap_entry *table = NULL;
    size_t longest = 0;
    if (slots != 0) {
        /* Smaller than a table the map has: its size fits. */
        table = hashmap_allocate_table(map, slots * sizeof(ld_hashmap_entry));
        if (table == NULL) return lc_err(LC_ERR_NOMEM);
        longest = hashmap_place_all(map, table, slots, NULL);
    }
    hashmap_free_table(map, map->entries, map->capacity);
    map->entries        = table;
    map->capacity       = slots;
    map->longest        = longest;
    map->rekey_spent    = false;
    map->rekeys         = 0;
    map->rekeys_skipped = 0;
    map->generation++;
    if (slots != 0 && (longest > hashmap_probe_bound(slots) || hashmap_has_stretch_past(map)))
        hashmap_bound_passed(map);
    return lc_ok(0);
}

/* No entry moves and no value changes, so a pass allows it, and the
 * generation stays. */
lc_result ld_hashmap_set_limits(ld_hashmap *map, ld_limits limits) {
    HASHMAP_PARANOID(map);
    if (limits.max_count == 0 || limits.max_bytes == 0) return lc_err(LC_ERR_INVAL);
    if (map->count > limits.max_count || hashmap_held_bytes(map) > limits.max_bytes) return lc_err(LC_ERR_NOSPC);
    map->max_count = limits.max_count;
    map->max_bytes = limits.max_bytes;
    return lc_ok(0);
}

#define HASHMAP_KEY_BYTES "a count of the keys' copies' bytes that is not the sum of their lengths and NULs"

/* The invariants of the section's comment, in the order
 * <lightdata/hashmap.h> lists them. The table is read only once its
 * capacity, its pointer and pass_slot are known to agree, so a broken
 * field of the map stops the program before a read past the table. */
void ld_hashmap_check(const ld_hashmap *map) {
    size_t capacity = map->capacity;
    size_t counted = (size_t)map->rekeys + map->rekeys_skipped;
    if (!ld_allocator_sound(map->allocator))
        ld_trap("ld_hashmap_check", "an allocator that is none of lightc's: a kind it does not have, or a context that does not fit its kind");
    if (capacity == 0) {
        if (map->entries != NULL) ld_trap("ld_hashmap_check", "a capacity of 0, but a table");
        if (map->count != 0) ld_trap("ld_hashmap_check", "no table, but a count of entries");
        if (map->passes != 0) ld_trap("ld_hashmap_check", "a pass going on over a map with no table");
        if (map->longest != 0) ld_trap("ld_hashmap_check", "no table, but a longest distance");
        if (map->rekey_spent || counted != 0) ld_trap("ld_hashmap_check", "no table, but a rekey spent or counted");
    } else {
        if (map->entries == NULL) ld_trap("ld_hashmap_check", "a capacity, but no table");
        if (!map->keyed) ld_trap("ld_hashmap_check", "a table, but no key");
        if (capacity < HASHMAP_INITIAL_CAPACITY || (capacity & (capacity - 1)) != 0)
            ld_trap("ld_hashmap_check", "a capacity that is not a power of two of at least 16");
        if (capacity > SIZE_MAX / sizeof(ld_hashmap_entry))
            ld_trap("ld_hashmap_check", "a capacity whose table's size in bytes does not fit in a size_t");
        if (map->count > hashmap_limit(capacity))
            ld_trap("ld_hashmap_check", "more entries than 3/4 of the slots");
        if (map->longest >= capacity)
            ld_trap("ld_hashmap_check", "a longest distance not below the capacity");

        /* The probe bound: a set that takes longest past it spends the
         * table's rekey, and each table spends at most one. The tables
         * before this one, since the map was made, destroyed or shrunk,
         * are of 16 slots up to half the capacity, one of each size at
         * most. */
        if (map->longest > hashmap_probe_bound(capacity) && !map->rekey_spent)
            ld_trap("ld_hashmap_check", "a longest distance past the probe bound, with the table's rekey not spent");
        if (map->rekey_spent && counted == 0)
            ld_trap("ld_hashmap_check", "the table's rekey spent, but no rekey made or skipped");
        size_t tables_before = (size_t)__builtin_ctzll((unsigned long long)capacity) - 4;
        if (counted > tables_before + map->rekey_spent)
            ld_trap("ld_hashmap_check", "more rekeys made and skipped than tables that spent their rekey");
    }
    if (!map->keyed) {
        uint8_t any = 0;
        for (size_t i = 0; i < sizeof map->hash_key; i++) any |= map->hash_key[i];
        if (any != 0) ld_trap("ld_hashmap_check", "no key, but a key that is not all zero");
        if (map->callers_key) ld_trap("ld_hashmap_check", "the caller's key, but no key");
    }
    if (map->callers_key && map->rekeys != 0)
        ld_trap("ld_hashmap_check", "a rekey made with the caller's key, which the map never replaces");

    if (map->passes == 0 && map->pass_slot != SIZE_MAX)
        ld_trap("ld_hashmap_check", "a pass slot, with no pass going on");
    if (map->passes == 0 && map->clearing)
        ld_trap("ld_hashmap_check", "ld_hashmap_clear's pass marked, with no pass going on");
    if (map->clearing && map->pass_slot != SIZE_MAX)
        ld_trap("ld_hashmap_check", "a pass slot inside ld_hashmap_clear's pass, which sets none");
    if (map->pass_slot != SIZE_MAX) {
        if (map->pass_slot >= capacity) ld_trap("ld_hashmap_check", "a pass slot past the table");
        if (map->entries[map->pass_slot].key == NULL)
            ld_trap("ld_hashmap_check", "a pass slot that holds no entry");
    }

    /* Each slot in turn: an empty one is all zero; an entry's length and
     * hash are its key's; and it lies no further from its home slot than
     * longest, nor than one past the entry before it, which with the empty
     * slot before each run gives Robin Hood's order, on which a probe's
     * early stop relies. stretch counts the entries past their home slots
     * up to slot i, longest_stretch the most it has counted, and leading
     * those from slot 0 on, set at the first slot that ends a stretch: a
     * stretch at the end of the table goes on into the one at its start. */
    size_t occupied = 0, stretch = 0, longest_stretch = 0, leading = SIZE_MAX, copied = 0;
    for (size_t i = 0; i < capacity; i++) {
        const ld_hashmap_entry *entry = &map->entries[i];
        if (entry->key == NULL) {
            if (entry->value != NULL || entry->hash != 0 || entry->length != 0)
                ld_trap("ld_hashmap_check", "an empty slot that is not all zero");
            if (leading == SIZE_MAX) leading = stretch;
            stretch = 0;
            continue;
        }
        occupied++;
        /* Reads no more than length + 1 bytes of the key, nor past its NUL. */
        size_t length = entry->length;
        if (length == SIZE_MAX || lc_string_find_byte(entry->key, length + 1, '\0') != (int64_t)length)
            ld_trap("ld_hashmap_check", "an entry's length is not its key's");
        /* A sum past SIZE_MAX is no size_t's, so not key_bytes. */
        if (__builtin_add_overflow(copied, length + 1, &copied))
            ld_trap("ld_hashmap_check", HASHMAP_KEY_BYTES);
        if (entry->hash != hashmap_hash(map, entry->key, length))
            ld_trap("ld_hashmap_check", "an entry's hash is not its key's SipHash-1-3 under the map's key");
        size_t distance = hashmap_distance(map->entries, i, capacity);
        if (distance > map->longest)
            ld_trap("ld_hashmap_check", "an entry further from its home slot than the map's longest distance");
        if (distance == 0) {
            if (leading == SIZE_MAX) leading = stretch;
            stretch = 0;
            continue;
        }
        size_t before = (i - 1) & (capacity - 1);
        if (map->entries[before].key == NULL)
            ld_trap("ld_hashmap_check", "an entry past its home slot, after an empty slot, where a probe for its key stops");
        if (distance > hashmap_distance(map->entries, before, capacity) + 1)
            ld_trap("ld_hashmap_check", "an entry further from its home slot than one past the entry before it, "
                                        "where a probe for its key stops");
        if (++stretch > longest_stretch) longest_stretch = stretch;
    }
    if (occupied != map->count) ld_trap("ld_hashmap_check", "a count that is not the number of entries");
    if (copied != map->key_bytes) ld_trap("ld_hashmap_check", HASHMAP_KEY_BYTES);
    if (map->count > map->max_count) ld_trap("ld_hashmap_check", "more entries than the limit on the count, max_count");
    size_t held;
    if (__builtin_add_overflow(capacity * sizeof(ld_hashmap_entry), copied, &held) || held > map->max_bytes)
        ld_trap("ld_hashmap_check", "more bytes, the table's and the keys' copies', than the limit, max_bytes");

    /* The shift bound: a set of a new key that leaves a stretch past it
     * spends the table's rekey, and a removal or a growth from a table
     * whose rekey is not spent never makes one. The count holds, so some
     * slot ended a stretch, and leading is set. */
    if (capacity != 0 && stretch + leading > longest_stretch) longest_stretch = stretch + leading;
    if (longest_stretch > LD_HASHMAP_SHIFT_BOUND && !map->rekey_spent)
        ld_trap("ld_hashmap_check", "a stretch of entries past their home slots longer than the shift bound, "
                                    "with the table's rekey not spent");
}

/* ========================================================================
 * ld_ringbuf — Fixed-size ring buffer
 *
 * A ring has a buffer, or none. With one, made by an init that succeeded,
 * it holds capacity slots of element_size bytes, capacity * element_size
 * bytes in all: capacity is a power of 2, mask is capacity - 1, and init
 * checked, before it allocated them, that the product fits in a size_t.
 * So each offset below, (index & mask) * element_size, at most
 * (capacity - 1) * element_size, fits as well, and lies in the buffer.
 * tail - head, the elements it holds, is never above max_count, which is
 * never above the capacity, as push refuses a ring that holds max_count,
 * and push_n, reserve and commit count their room from it.
 *
 * The limits: init keeps max_bytes, which the buffer's size is at most, as
 * it refuses a larger one, and the lower of the limit on the count and
 * the capacity as max_count, from 1, so that the producer's calls compare
 * the elements held with one field, as they compared them with the
 * capacity before: a push of an unlimited ring costs what it did. Only
 * init writes them, before any other thread is in the ring, so the
 * producer, the consumer and the observers read them plainly.
 *
 * With none, as destroy and an init that fails leave a ring, and as a
 * zeroed one is, every field is 0, its allocator's and its limits too.
 * head and tail are equal, so pop and peek find the ring empty and never
 * reach data, and the observers count 0. Push, which would write through
 * data, stops the program.
 *
 * The buffer comes from the allocator that init was given, which the ring
 * keeps while it has the buffer: allocated with exactly capacity *
 * element_size bytes, the old size destroy's free passes, as lightc's
 * allocator asks.
 * ======================================================================== */

/* Leave the ring with no buffer: every field 0, as a zeroed ring has
 * them. Relaxed, as destroy and init need every other thread out of the
 * ring, and whatever lets one in later orders these stores before it. */
static void ringbuf_set_none(ld_ringbuf *ring) {
    ring->data         = NULL;
    ring->element_size = 0;
    ring->capacity     = 0;
    ring->mask         = 0;
    ring->max_count    = 0;
    ring->max_bytes    = 0;
    ring->allocator    = (lc_allocator){ .kind = 0, .context = NULL };
    atomic_store_explicit(&ring->head, 0, memory_order_relaxed);
    atomic_store_explicit(&ring->tail, 0, memory_order_relaxed);
}

/* What ringbuf_fault_of finds: the first invariant of the section's
 * comment that the ring breaks, in the order <lightdata/ringbuf.h> lists
 * them, or none. */
typedef enum {
    RINGBUF_SOUND,          /* every invariant holds */
    RINGBUF_NONE_SIZED,     /* no buffer, but an element size, a capacity or a mask */
    RINGBUF_NONE_LIMITS,    /* no buffer, but a limit */
    RINGBUF_NONE_ALLOCATOR, /* no buffer, but an allocator */
    RINGBUF_NONE_HELD,      /* no buffer, but a head or a tail */
    RINGBUF_ALLOCATOR,      /* a buffer, but an allocator that is none of lightc's */
    RINGBUF_SIZE_0,         /* a buffer, for elements of size 0 */
    RINGBUF_CAPACITY,       /* a capacity that is not a power of 2 */
    RINGBUF_MASK,           /* a mask that is not the capacity less 1 */
    RINGBUF_BYTES,          /* capacity * element_size does not fit in a size_t */
    RINGBUF_MAX_COUNT,      /* a max_count of 0, or above the capacity */
    RINGBUF_MAX_BYTES,      /* capacity * element_size above max_bytes */
    RINGBUF_HELD,           /* tail - head above the capacity */
    RINGBUF_OVER_COUNT,     /* tail - head above max_count */
} ringbuf_fault;

/* The ring's invariants, for ld_ringbuf_check and for the LD_PARANOID
 * checks of the calls that make no system call: this makes
 * none, and writes nothing. It reads head, then tail, each with acquire,
 * as ld_ringbuf_count does, so to the producer and the consumer tail -
 * head is never above the capacity, as count's comment says. */
static ringbuf_fault ringbuf_fault_of(const ld_ringbuf *ring) {
    size_t head = atomic_load_explicit(&ring->head, memory_order_acquire);
    size_t tail = atomic_load_explicit(&ring->tail, memory_order_acquire);
    if (ring->data == NULL) {
        if (ring->element_size != 0 || ring->capacity != 0 || ring->mask != 0) return RINGBUF_NONE_SIZED;
        if (ring->max_count != 0 || ring->max_bytes != 0) return RINGBUF_NONE_LIMITS;
        if (ring->allocator.kind != 0 || ring->allocator.context != NULL) return RINGBUF_NONE_ALLOCATOR;
        if (head != 0 || tail != 0) return RINGBUF_NONE_HELD;
        return RINGBUF_SOUND;
    }
    if (!ld_allocator_sound(ring->allocator)) return RINGBUF_ALLOCATOR;
    if (ring->element_size == 0) return RINGBUF_SIZE_0;
    size_t capacity = ring->capacity, bytes;
    if (capacity == 0 || (capacity & (capacity - 1)) != 0) return RINGBUF_CAPACITY;
    if (ring->mask != capacity - 1) return RINGBUF_MASK;
    if (__builtin_mul_overflow(capacity, ring->element_size, &bytes)) return RINGBUF_BYTES;
    if (ring->max_count == 0 || ring->max_count > capacity) return RINGBUF_MAX_COUNT;
    if (bytes > ring->max_bytes) return RINGBUF_MAX_BYTES;
    if (tail - head > capacity) return RINGBUF_HELD;
    if (tail - head > ring->max_count) return RINGBUF_OVER_COUNT;
    return RINGBUF_SOUND;
}

/* LD_PARANOID: ld_ringbuf_check as each call that may change ring returns
 * (see "The checkers, and LD_PARANOID" above). Push, pop and clear promise
 * no system call, so theirs traps with ld_trap_no_syscall, which names
 * nothing: ld_ringbuf_check, called on the ring, names the invariant. */
#ifdef LD_PARANOID
static void ringbuf_check_on_return(ld_ringbuf *const *ring) {
    ld_ringbuf_check(*ring);
}
static void ringbuf_check_no_syscall_on_return(ld_ringbuf *const *ring) {
    if (ringbuf_fault_of(*ring) != RINGBUF_SOUND)
        ld_trap_no_syscall("ld_ringbuf_check", "the ring breaks an invariant, which ld_ringbuf_check names");
}
#define RINGBUF_PARANOID(ring) [[gnu::cleanup(ringbuf_check_on_return)]] ld_ringbuf *const ringbuf_paranoid = (ring)
#define RINGBUF_PARANOID_NO_SYSCALL(ring) \
    [[gnu::cleanup(ringbuf_check_no_syscall_on_return)]] ld_ringbuf *const ringbuf_paranoid = (ring)
#else
#define RINGBUF_PARANOID(ring)
#define RINGBUF_PARANOID_NO_SYSCALL(ring)
#endif

lc_result ld_ringbuf_init_with(ld_ringbuf *ring, size_t element_size, size_t min_capacity,
                               lc_allocator allocator, ld_limits limits) {
    RINGBUF_PARANOID(ring);
    /* First, so that each failure below leaves a ring that destroy
     * accepts. init reads nothing of what the ring held. */
    ringbuf_set_none(ring);

    /* Elements of 0 bytes would need a buffer of 0 bytes, which no
     * element is in, and peek would point at no element. */
    if (element_size == 0) return lc_err(LC_ERR_INVAL);
    if (limits.max_count == 0 || limits.max_bytes == 0) return lc_err(LC_ERR_INVAL);

    /* next_power_of_2 wraps to 0 above SIZE_MAX / 2 + 1, and capacity *
     * element_size can wrap, which would put a small buffer behind a ring
     * that claims a large capacity: no buffer has either size. No memory
     * holds such a buffer, as none holds one the heap refuses, so the
     * answer is LC_ERR_NOMEM, the heap's, as in the array and the map: a
     * caller has one answer for a buffer too large to have, whichever side
     * of SIZE_MAX its size is. */
    if (min_capacity > SIZE_MAX / 2 + 1) return lc_err(LC_ERR_NOMEM);
    size_t capacity = next_power_of_2(min_capacity);
    size_t bytes;
    if (__builtin_mul_overflow(capacity, element_size, &bytes)) return lc_err(LC_ERR_NOMEM);
    if (bytes > limits.max_bytes) return lc_err(LC_ERR_NOSPC);

    lc_result_ptr alloc = lc_allocator_allocate(allocator, bytes, LD_BUFFER_ALIGNMENT);
    if (lc_ptr_is_err(alloc)) return lc_err(LC_ERR_NOMEM);

    ring->data         = alloc.value;
    ring->element_size = element_size;
    ring->capacity     = capacity;
    ring->mask         = capacity - 1;
    ring->max_count    = limits.max_count < capacity ? limits.max_count : capacity;
    ring->max_bytes    = limits.max_bytes;
    ring->allocator    = allocator;
    return lc_ok(0);
}

void ld_ringbuf_destroy(ld_ringbuf *ring) {
    RINGBUF_PARANOID(ring);
    if (ring->data != NULL)
        lc_allocator_free(ring->allocator, ring->data, ring->capacity * ring->element_size);
    ringbuf_set_none(ring);
}

lc_result ld_ringbuf_push(ld_ringbuf *ring, const void *element) {
    RINGBUF_PARANOID_NO_SYSCALL(ring);
    /* A ring with no buffer was destroyed, or never made: only a mistake
     * of the program pushes onto one. LC_ERR_FULL, the answer of a ring of
     * capacity 0, would have its producer wait for room that never comes.
     * push promises to make no system call, so the trap is
     * __builtin_trap(). */
    if (ring->data == NULL)
        ld_trap_no_syscall("ld_ringbuf_push", "the ring has no buffer: destroyed, or not made by an init that succeeded");

    /* Producer owns `tail` (relaxed); it needs an acquire view of the
     * consumer's `head` to know whether a slot is free. */
    size_t tail = atomic_load_explicit(&ring->tail, memory_order_relaxed);
    size_t head = atomic_load_explicit(&ring->head, memory_order_acquire);
    /* max_count is the capacity, or the limit below it: one compare, as
     * before the limits, and a second only to say which was met. */
    if (tail - head >= ring->max_count)
        return lc_err(tail - head >= ring->capacity ? LC_ERR_FULL : LC_ERR_NOSPC);

    size_t offset = (tail & ring->mask) * ring->element_size;
    lc_bytes_copy(ring->data + offset, element, ring->element_size);
    /* Release: the slot write above must be visible before the consumer sees
     * the bumped tail. */
    atomic_store_explicit(&ring->tail, tail + 1, memory_order_release);
    return lc_ok(0);
}

bool ld_ringbuf_pop(ld_ringbuf *ring, void *out) {
    RINGBUF_PARANOID_NO_SYSCALL(ring);
    /* Consumer owns `head` (relaxed); acquire on `tail` pairs with the
     * producer's release so both the count and the slot data are visible. */
    size_t head = atomic_load_explicit(&ring->head, memory_order_relaxed);
    size_t tail = atomic_load_explicit(&ring->tail, memory_order_acquire);
    if (head == tail) return false;

    size_t offset = (head & ring->mask) * ring->element_size;
    lc_bytes_copy(out, ring->data + offset, ring->element_size);
    /* Release: signal the slot is free only after the read completes, so the
     * producer does not overwrite it early. */
    atomic_store_explicit(&ring->head, head + 1, memory_order_release);
    return true;
}

void *ld_ringbuf_peek(const ld_ringbuf *ring) {
    /* The consumer's own call, as pop's: head is its own, so relaxed. */
    size_t head = atomic_load_explicit(&ring->head, memory_order_relaxed);
    size_t tail = atomic_load_explicit(&ring->tail, memory_order_acquire);
    if (head == tail) return NULL;

    size_t offset = (head & ring->mask) * ring->element_size;
    return ring->data + offset;
}

/* ------------------------------------------------------------------------
 * Spans, and n elements at once.
 *
 * reserve and commit are push cut in two, and peek_span and release pop:
 * reserve gives the producer the free slots from tail on, as far as the
 * end of the buffer, to write in place, and commit makes the first n of
 * them elements, with the release store of tail that push makes after its
 * copy; peek_span gives the consumer the elements from head on, as far as
 * the end of the buffer, to read in place, and release frees the first n,
 * with the release store of head that pop makes after its copy. reserve
 * and peek_span load their own index relaxed and the other's with
 * acquire, as push and pop do before they copy, so the orders that make
 * push and pop safe make these safe: the consumer's acquire of tail sees
 * every byte written before the commit, and the producer's acquire of
 * head sees every read of a slot done before its release. None waits,
 * spins or takes a lock.
 *
 * The ring keeps nothing of a span between the two calls, so commit and
 * release check n against what a reserve or a peek_span would give at
 * once: no more than the slots from the index to the end of the buffer,
 * and than the free slots, or the elements. A span given before only
 * grows meanwhile, as the other side frees slots or adds elements, so an n
 * within what was given passes, and one past it may pass only when the
 * other side has moved since: so n past the span is a mistake of the
 * program, which the check catches when it would write or read past what
 * is there, and traps, with no system call, as push and pop promise none.
 *
 * push_n and pop_n copy as many of n elements as there are free slots, or
 * elements, in two pieces where they wrap round the end of the buffer.
 * The bytes at elements and out are the caller's, n of them in a range of
 * n * element_size bytes, a product checked before either is touched: one
 * that wraps is no range of memory, and is refused with LC_ERR_INVAL. The
 * bytes copied are fewer than the buffer's, so their product fits.
 * ------------------------------------------------------------------------ */

/* What commit and release say, with no system call, when n is past what a
 * span could hold. */
#define RINGBUF_PAST_SPAN "n is more than the span from the index to the end of the buffer holds"

void *ld_ringbuf_reserve(ld_ringbuf *ring, size_t *count) {
    if (ring->data == NULL)
        ld_trap_no_syscall("ld_ringbuf_reserve", "the ring has no buffer: destroyed, or not made by an init that succeeded");
    size_t tail = atomic_load_explicit(&ring->tail, memory_order_relaxed);
    size_t head = atomic_load_explicit(&ring->head, memory_order_acquire);
    size_t room = ring->max_count - (tail - head);
    size_t to_end = ring->capacity - (tail & ring->mask);
    *count = room < to_end ? room : to_end;
    if (*count == 0) return NULL;
    return ring->data + (tail & ring->mask) * ring->element_size;
}

void ld_ringbuf_commit(ld_ringbuf *ring, size_t n) {
    RINGBUF_PARANOID_NO_SYSCALL(ring);
    if (ring->data == NULL)
        ld_trap_no_syscall("ld_ringbuf_commit", "the ring has no buffer: destroyed, or not made by an init that succeeded");
    /* The check needs a head no older than the one reserve read, which
     * any load of it after that gives, as head is one atomic object: the
     * writes into the span were ordered after the consumer's reads by
     * reserve's acquire. */
    size_t tail = atomic_load_explicit(&ring->tail, memory_order_relaxed);
    size_t head = atomic_load_explicit(&ring->head, memory_order_relaxed);
    size_t room = ring->max_count - (tail - head);
    size_t to_end = ring->capacity - (tail & ring->mask);
    if (n > room || n > to_end) ld_trap_no_syscall("ld_ringbuf_commit", RINGBUF_PAST_SPAN);
    /* Release: the producer's writes into the span come before the
     * consumer sees them counted. */
    atomic_store_explicit(&ring->tail, tail + n, memory_order_release);
}

void *ld_ringbuf_peek_span(const ld_ringbuf *ring, size_t *count) {
    size_t head = atomic_load_explicit(&ring->head, memory_order_relaxed);
    size_t tail = atomic_load_explicit(&ring->tail, memory_order_acquire);
    size_t held = tail - head;
    size_t to_end = ring->capacity - (head & ring->mask);
    *count = held < to_end ? held : to_end;
    if (*count == 0) return NULL;   /* empty, or no buffer: capacity 0 */
    return ring->data + (head & ring->mask) * ring->element_size;
}

void ld_ringbuf_release(ld_ringbuf *ring, size_t n) {
    RINGBUF_PARANOID_NO_SYSCALL(ring);
    /* As in commit: a tail no older than the one peek_span read, whose
     * acquire ordered the reads of the span after the producer's writes. */
    size_t head = atomic_load_explicit(&ring->head, memory_order_relaxed);
    size_t tail = atomic_load_explicit(&ring->tail, memory_order_relaxed);
    size_t held = tail - head;
    size_t to_end = ring->capacity - (head & ring->mask);
    if (n > held || n > to_end) ld_trap_no_syscall("ld_ringbuf_release", RINGBUF_PAST_SPAN);
    /* Release: the consumer's reads of the span come before the producer
     * sees its slots free. */
    atomic_store_explicit(&ring->head, head + n, memory_order_release);
}

lc_result ld_ringbuf_push_n(ld_ringbuf *ring, const void *elements, size_t n) {
    RINGBUF_PARANOID_NO_SYSCALL(ring);
    if (ring->data == NULL)
        ld_trap_no_syscall("ld_ringbuf_push_n", "the ring has no buffer: destroyed, or not made by an init that succeeded");
    size_t size = ring->element_size, bytes;
    if (__builtin_mul_overflow(n, size, &bytes)) return lc_err(LC_ERR_INVAL);
    size_t tail = atomic_load_explicit(&ring->tail, memory_order_relaxed);
    size_t head = atomic_load_explicit(&ring->head, memory_order_acquire);
    size_t room = ring->max_count - (tail - head);
    if (n > room) n = room;
    if (n == 0) return lc_ok(0);
    size_t at = tail & ring->mask, first = ring->capacity - at;
    if (first > n) first = n;
    lc_bytes_copy(ring->data + at * size, elements, first * size);
    if (n > first) lc_bytes_copy(ring->data, (const uint8_t *)elements + first * size, (n - first) * size);
    atomic_store_explicit(&ring->tail, tail + n, memory_order_release);
    return lc_ok((int64_t)n);
}

lc_result ld_ringbuf_pop_n(ld_ringbuf *ring, void *out, size_t n) {
    RINGBUF_PARANOID_NO_SYSCALL(ring);
    size_t size = ring->element_size, bytes;
    if (__builtin_mul_overflow(n, size, &bytes)) return lc_err(LC_ERR_INVAL);
    size_t head = atomic_load_explicit(&ring->head, memory_order_relaxed);
    size_t tail = atomic_load_explicit(&ring->tail, memory_order_acquire);
    size_t held = tail - head;
    if (n > held) n = held;
    if (n == 0) return lc_ok(0);   /* empty, or no buffer: head == tail */
    size_t at = head & ring->mask, first = ring->capacity - at;
    if (first > n) first = n;
    lc_bytes_copy(out, ring->data + at * size, first * size);
    if (n > first) lc_bytes_copy((uint8_t *)out + first * size, ring->data, (n - first) * size);
    atomic_store_explicit(&ring->head, head + n, memory_order_release);
    return lc_ok((int64_t)n);
}

/*
 * The observers, count, is_empty and is_full, read head, then tail, each
 * with acquire, in two statements, so that neither the compiler nor the
 * machine reads tail first. What that order gives a third thread:
 *
 * - The difference never wraps. The consumer stores head = h only after
 *   its acquire load of tail, in pop, read at least h. An observer's
 *   acquire load of head that reads h synchronizes with that release
 *   store, so its later load of tail reads at least as much, by the
 *   coherence of tail, which only grows between clears: tail - head >= 0.
 *   This needs the acquire on head: on aarch64 it is an LDAR, which keeps
 *   the later load after it; on x86_64 no load passes an earlier one.
 * - The difference is never less than what the buffer held at any moment
 *   between the two loads, since head, read first, can only have grown by
 *   then, and tail, read second, can only have been smaller: a floor that
 *   the producer and the consumer keep is a floor for every observer.
 *   Both arches make a store visible to every other thread at once, so
 *   such a moment is well defined; the floor alone follows from C11's
 *   orders, as the first point does.
 * - It can be more than the buffer ever held at once: pushes made between
 *   the loads count, and pops made between them do not. A head read long
 *   before tail can put the difference far above the capacity, so count
 *   clamps it there.
 *
 * To the producer and the consumer one of the two indices is their own,
 * which no other thread moves, so for them the order changes nothing.
 * is_empty once compared the two loads in one ==, which leaves their order
 * to the compiler; read tail first, it told a third thread that a buffer
 * was empty when it never was.
 */
size_t ld_ringbuf_count(const ld_ringbuf *ring) {
    size_t head = atomic_load_explicit(&ring->head, memory_order_acquire);
    size_t tail = atomic_load_explicit(&ring->tail, memory_order_acquire);
    size_t n = tail - head;
    return n > ring->capacity ? ring->capacity : n;
}

bool ld_ringbuf_is_empty(const ld_ringbuf *ring) {
    size_t head = atomic_load_explicit(&ring->head, memory_order_acquire);
    size_t tail = atomic_load_explicit(&ring->tail, memory_order_acquire);
    return tail == head;
}

/* count is at most the capacity, and max_count at most the capacity too,
 * but count may be above max_count to a third thread, as count's excess;
 * with no buffer both are 0. */
bool ld_ringbuf_is_full(const ld_ringbuf *ring) {
    return ld_ringbuf_count(ring) >= ring->max_count;
}

/* Both sides are quiet, as ringbuf.h requires, and whatever orders them
 * after this call orders these stores too, so relaxed is enough. */
void ld_ringbuf_clear(ld_ringbuf *ring) {
    RINGBUF_PARANOID_NO_SYSCALL(ring);
    atomic_store_explicit(&ring->head, 0, memory_order_relaxed);
    atomic_store_explicit(&ring->tail, 0, memory_order_relaxed);
}

void ld_ringbuf_check(const ld_ringbuf *ring) {
    switch (ringbuf_fault_of(ring)) {
    case RINGBUF_SOUND:
        return;
    case RINGBUF_NONE_SIZED:
        ld_trap("ld_ringbuf_check", "no buffer, but an element size, a capacity or a mask other than 0");
    case RINGBUF_NONE_LIMITS:
        ld_trap("ld_ringbuf_check", "no buffer, but a limit other than 0");
    case RINGBUF_NONE_ALLOCATOR:
        ld_trap("ld_ringbuf_check", "no buffer, but an allocator other than 0");
    case RINGBUF_NONE_HELD:
        ld_trap("ld_ringbuf_check", "no buffer, but a head or a tail other than 0");
    case RINGBUF_ALLOCATOR:
        ld_trap("ld_ringbuf_check", "an allocator that is none of lightc's: a kind it does not have, or a context that does not fit its kind");
    case RINGBUF_SIZE_0:
        ld_trap("ld_ringbuf_check", "a buffer, for elements of size 0");
    case RINGBUF_CAPACITY:
        ld_trap("ld_ringbuf_check", "a capacity that is not a power of 2");
    case RINGBUF_MASK:
        ld_trap("ld_ringbuf_check", "a mask that is not the capacity less 1");
    case RINGBUF_BYTES:
        ld_trap("ld_ringbuf_check", "a capacity whose size in bytes, times the element size, does not fit in a size_t");
    case RINGBUF_MAX_COUNT:
        ld_trap("ld_ringbuf_check", "a limit on the count, max_count, of 0 or above the capacity");
    case RINGBUF_MAX_BYTES:
        ld_trap("ld_ringbuf_check", "a buffer whose size in bytes is above the limit, max_bytes");
    case RINGBUF_HELD:
        ld_trap("ld_ringbuf_check", "more elements than the capacity, or a head past the tail");
    case RINGBUF_OVER_COUNT:
        ld_trap("ld_ringbuf_check", "more elements than the limit on the count, max_count");
    }
}

/* ========================================================================
 * ld_list — Intrusive doubly-linked list
 * ======================================================================== */

/*
 * The list's links live in the caller's memory, where a stray write can
 * reach them, so each call that writes through a link checks it first, as
 * glibc's "corrupted double-linked list" check does: a linked node's
 * previous node links forward to it and its next node back to it, and the
 * head is linked as a node is, in the same cycle. A push checks the link
 * of the neighbour it writes through, a remove and a pop the links of
 * both of the node's neighbours, and each traps before it writes anything
 * when one does not point back. The traps are in the public functions,
 * not in a helper, so that each names the call the program made.
 *
 * A node is not linked when both its links are NULL: ld_list_node_init
 * and zeroing set them so, and an unlink leaves them so. A push takes only
 * such a node. The count cannot overflow: each node it counts is a
 * distinct ld_list_node in memory, as a push of a linked one traps, so
 * there are fewer than SIZE_MAX / sizeof(ld_list_node).
 *
 * So between calls the head and the count nodes are one cycle: from the
 * head, count steps forward along next reach each node once, the next
 * step comes back to the head, and each node's next node links back to it
 * by prev. ld_list_check walks it so.
 */

/* LD_PARANOID: ld_list_check as each call that may change list returns
 * (see "The checkers, and LD_PARANOID" above). */
#ifdef LD_PARANOID
static void list_check_on_return(ld_list *const *list) {
    ld_list_check(*list);
}
#define LIST_PARANOID(list) [[gnu::cleanup(list_check_on_return)]] ld_list *const list_paranoid = (list)
#define LIST_PARANOID_TOO(list) [[gnu::cleanup(list_check_on_return)]] ld_list *const list_paranoid_too = (list)
#else
#define LIST_PARANOID(list)
#define LIST_PARANOID_TOO(list)
#endif

void ld_list_init(ld_list *list) {
    LIST_PARANOID(list);
    list->head.prev = &list->head;
    list->head.next = &list->head;
    list->count     = 0;
}

void ld_list_node_init(ld_list_node *node) {
    node->prev = NULL;
    node->next = NULL;
}

/* Link node, which is not linked, between prev and next, which the caller
 * has checked link to each other. */
static void list_link(ld_list *list, ld_list_node *node,
                      ld_list_node *prev, ld_list_node *next) {
    node->prev = prev;
    node->next = next;
    prev->next = node;
    next->prev = node;
    list->count++;
}

/* Unlink node from between prev and next, its neighbours, which the
 * caller has checked link back to it, and leave it not linked. */
static void list_unlink(ld_list *list, ld_list_node *node,
                        ld_list_node *prev, ld_list_node *next) {
    prev->next = next;
    next->prev = prev;
    node->prev = NULL;
    node->next = NULL;
    list->count--;
}

#define LIST_NODE_LINKED "the node is linked, or was never initialized: its links are not both NULL"
#define LIST_COPIED      "the list was copied or moved, or a link overwritten"

void ld_list_push_front(ld_list *list, ld_list_node *node) {
    LIST_PARANOID(list);
    if (node->prev != NULL || node->next != NULL) ld_trap("ld_list_push_front", LIST_NODE_LINKED);
    ld_list_node *next = list->head.next;
    if (next->prev != &list->head)
        ld_trap("ld_list_push_front", "the list's first node does not link back to its head: " LIST_COPIED);
    list_link(list, node, &list->head, next);
}

void ld_list_push_back(ld_list *list, ld_list_node *node) {
    LIST_PARANOID(list);
    if (node->prev != NULL || node->next != NULL) ld_trap("ld_list_push_back", LIST_NODE_LINKED);
    ld_list_node *prev = list->head.prev;
    if (prev->next != &list->head)
        ld_trap("ld_list_push_back", "the list's last node does not link back to its head: " LIST_COPIED);
    list_link(list, node, prev, &list->head);
}

/*
 * Whether list may hold a node whose neighbours, prev and next, link back
 * to it, when neither of them is list's head: whether the node may be in
 * the middle of list, which only a walk could tell. In a list of fewer
 * than 3 nodes, each node is the first or the last, next to that list's
 * head. So the node is not in list when list has fewer than 3 nodes; nor
 * when its own list has fewer than 3, as one of its neighbours is then its
 * own list's head, which is not list's. Its own list has 1 node when its
 * two neighbours are one, that list's head, and 2 when they link to each
 * other, next->next == prev: prev, the node and next are then the whole
 * cycle of that list, its head and its 2 nodes.
 */
static bool list_may_hold(const ld_list *list, const ld_list_node *prev, const ld_list_node *next) {
    if (list->count < 3) return false;
    if (prev == next) return false;
    if (next->next == prev) return false;
    return true;
}

void ld_list_remove(ld_list *list, ld_list_node *node) {
    LIST_PARANOID(list);
    ld_list_node *prev = node->prev;
    ld_list_node *next = node->next;
    if (prev == NULL && next == NULL) return;       /* not linked: nothing to do */
    if (node == &list->head) ld_trap("ld_list_remove", "the node is the list's own head");
    if (prev == NULL || prev->next != node)
        ld_trap("ld_list_remove", "the node's previous node does not link back to it, or is NULL");
    if (next == NULL || next->prev != node)
        ld_trap("ld_list_remove", "the node's next node does not link back to it, or is NULL");
    if (prev != &list->head && next != &list->head && !list_may_hold(list, prev, next))
        ld_trap("ld_list_remove", "the node is not in this list");
    list_unlink(list, node, prev, next);
}

ld_list_node *ld_list_pop_front(ld_list *list) {
    LIST_PARANOID(list);
    if (list->count == 0) return NULL;
    ld_list_node *node = list->head.next;
    if (node == &list->head)
        ld_trap("ld_list_pop_front", "the count says the list has nodes, but its head links to itself");
    if (node->prev != &list->head)
        ld_trap("ld_list_pop_front", "the list's first node does not link back to its head: " LIST_COPIED);
    ld_list_node *next = node->next;
    if (next == NULL || next->prev != node)
        ld_trap("ld_list_pop_front", "the first node's next node does not link back to it, or is NULL");
    list_unlink(list, node, &list->head, next);
    return node;
}

ld_list_node *ld_list_pop_back(ld_list *list) {
    LIST_PARANOID(list);
    if (list->count == 0) return NULL;
    ld_list_node *node = list->head.prev;
    if (node == &list->head)
        ld_trap("ld_list_pop_back", "the count says the list has nodes, but its head links to itself");
    if (node->next != &list->head)
        ld_trap("ld_list_pop_back", "the list's last node does not link back to its head: " LIST_COPIED);
    ld_list_node *prev = node->prev;
    if (prev == NULL || prev->next != node)
        ld_trap("ld_list_pop_back", "the last node's previous node does not link back to it, or is NULL");
    list_unlink(list, node, prev, &list->head);
    return node;
}

/*
 * The position of insert_before, insert_after and splice: a node of list,
 * which is linked, not the list's head, and whose two neighbours link back
 * to it, as a remove checks of the node it removes, and which list may
 * hold, by list_may_hold, where the list can tell in O(1). Each traps,
 * naming CALL, a string literal, before anything is written: a macro, so
 * that the trap is in the public function, as the others are.
 */
#define LIST_POSITION(list, pos, CALL)                                                       \
    do {                                                                                     \
        const ld_list_node *pos_prev = (pos)->prev, *pos_next = (pos)->next;                 \
        if (pos_prev == NULL && pos_next == NULL)                                            \
            ld_trap(CALL, "the position is not linked: it is in no list");                   \
        if ((pos) == &(list)->head)                                                          \
            ld_trap(CALL, "the position is the list's own head, not a node of it");          \
        if (pos_prev == NULL || pos_prev->next != (pos))                                     \
            ld_trap(CALL, "the position's previous node does not link back to it, or is NULL"); \
        if (pos_next == NULL || pos_next->prev != (pos))                                     \
            ld_trap(CALL, "the position's next node does not link back to it, or is NULL");  \
        if (pos_prev != &(list)->head && pos_next != &(list)->head &&                        \
            !list_may_hold((list), pos_prev, pos_next))                                      \
            ld_trap(CALL, "the position is not in this list");                               \
    } while (0)

void ld_list_insert_before(ld_list *list, ld_list_node *pos, ld_list_node *node) {
    LIST_PARANOID(list);
    if (node->prev != NULL || node->next != NULL) ld_trap("ld_list_insert_before", LIST_NODE_LINKED);
    LIST_POSITION(list, pos, "ld_list_insert_before");
    list_link(list, node, pos->prev, pos);
}

void ld_list_insert_after(ld_list *list, ld_list_node *pos, ld_list_node *node) {
    LIST_PARANOID(list);
    if (node->prev != NULL || node->next != NULL) ld_trap("ld_list_insert_after", LIST_NODE_LINKED);
    LIST_POSITION(list, pos, "ld_list_insert_after");
    list_link(list, node, pos, pos->next);
}

/* other's nodes, first to last, go between pos's previous node and pos,
 * or the list's last node and its head: four links written, whatever
 * other holds. Its head and count then say it is empty. Neither count can
 * overflow, as each node counted is a distinct ld_list_node in memory. */
void ld_list_splice(ld_list *list, ld_list_node *pos, ld_list *other) {
    LIST_PARANOID(list);
    LIST_PARANOID_TOO(other);   /* the list spliced changes too */
    if (other == list) ld_trap("ld_list_splice", "the list spliced is the list it goes into");
    if (other->count == 0) {
        if (pos != NULL) LIST_POSITION(list, pos, "ld_list_splice");
        return;
    }
    ld_list_node *first = other->head.next, *last = other->head.prev;
    if (first == &other->head)
        ld_trap("ld_list_splice", "the count says the list spliced has nodes, but its head links to itself");
    if (first->prev != &other->head)
        ld_trap("ld_list_splice", "the spliced list's first node does not link back to its head: " LIST_COPIED);
    if (last->next != &other->head)
        ld_trap("ld_list_splice", "the spliced list's last node does not link back to its head: " LIST_COPIED);
    ld_list_node *next;
    if (pos == NULL) {
        next = &list->head;
        if (next->prev->next != next)
            ld_trap("ld_list_splice", "the list's last node does not link back to its head: " LIST_COPIED);
    } else {
        LIST_POSITION(list, pos, "ld_list_splice");
        /* A node of other links to other's head, first or last; and the
         * walk from first to last is other's, which only a walk tells. */
        if (pos->prev == &other->head || pos->next == &other->head)
            ld_trap("ld_list_splice", "the position is in the list spliced, not in the list it goes into");
        next = pos;
    }
    ld_list_node *prev = next->prev;
    prev->next  = first;
    first->prev = prev;
    last->next  = next;
    next->prev  = last;
    list->count += other->count;
    other->head.next = &other->head;
    other->head.prev = &other->head;
    other->count = 0;
}

ld_list_node *ld_list_front(const ld_list *list) {
    if (ld_list_is_empty(list)) return NULL;
    return list->head.next;
}

ld_list_node *ld_list_back(const ld_list *list) {
    if (ld_list_is_empty(list)) return NULL;
    return list->head.prev;
}

bool ld_list_is_empty(const ld_list *list) {
    return list->count == 0;
}

size_t ld_list_count(const ld_list *list) {
    return list->count;
}

/* The walk of the section's comment: forward from the head, at most count
 * steps and one more, each checking that the node it reaches links back to
 * the one it left, so the walk backward from the head, along prev, meets the
 * same nodes, and neither can go on for ever: a node met twice would link
 * back to two nodes. It writes nothing, and reads no node past one whose
 * link is NULL or does not point back. */
void ld_list_check(const ld_list *list) {
    const ld_list_node *head = &list->head, *node = head;
    for (size_t walked = 0;; walked++) {
        const ld_list_node *next = node->next;
        if (next == NULL) ld_trap("ld_list_check", "a NULL link: the list was never made, or a link overwritten");
        if (next == head) {
            if (walked != list->count)
                ld_trap("ld_list_check", "the walk came back to the head after fewer nodes than the count");
        } else if (walked == list->count) {
            ld_trap("ld_list_check", "the walk did not come back to the head after count nodes: "
                                     "more nodes than the count, or a link that leads out of the list");
        }
        if (next->prev != node) ld_trap("ld_list_check", "a node's next node does not link back to it");
        if (next == head) return;
        node = next;
    }
}
