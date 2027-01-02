/*
 * containers.c — implementations for array, ringbuf, list. The hash
 * maps, ld_bytemap and ld_hashmap, are in src/bytemap.c.
 */

#include <lightdata/array.h>
#include <lightdata/ringbuf.h>
#include <lightdata/list.h>
#include <lightc/allocator.h>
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
 * Each structure has a checker, ld_array_check, ld_ringbuf_check and
 * ld_list_check, at the end of its section here, and ld_bytemap_check and
 * ld_hashmap_check, of src/bytemap.c, which keeps to the same rules; each
 * header says what its checker checks. Each walks its structure,
 * allocates nothing, changes nothing, and stops the program with ld_trap,
 * naming itself and the invariant that broke, on any that does not hold.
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
