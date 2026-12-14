#ifndef LIGHTDATA_ARRAY_H
#define LIGHTDATA_ARRAY_H

#include <lightc/types.h>

/*
 * Dynamic array — contiguous growable buffer.
 * Cache-friendly: elements stored contiguously for sequential access.
 * Geometric growth (2x) for amortized O(1) push.
 *
 *   ld_array arr = ld_array_create(sizeof(int32_t));
 *   int32_t val = 42;
 *   ld_array_push(&arr, &val);
 *   int32_t *p = ld_array_get(&arr, 0);  // → 42
 *   ld_array_destroy(&arr);
 *
 * The element that push and insert copy may be in the array's own buffer:
 * one of its elements, or one in the capacity past them, such as an
 * element just popped or removed, or one that clear left there. They copy
 * the bytes it holds when they are called. pop's out may be in the buffer
 * too, as an element to overwrite with the last one.
 *
 * Misuse, and the answer each function gives it, the same in every build
 * but for what LD_PARANOID adds; README.md's "Misuse" gives the rule. An
 * error is an lc_result's .error; a trap is lc_panic, which names the call
 * and ends the process.
 *
 *   A NULL arr, element or   Undefined: each is declared nonnull.
 *   out
 *   An index out of range    get: NULL. insert, past the count, and
 *                            remove, at the count or past it:
 *                            LC_ERR_INVAL; the array is as it was.
 *   An element size of 0     create: an array that push, insert and
 *                            reserve refuse, with LC_ERR_INVAL, so it
 *                            stays empty and allocates nothing.
 *   A size that does not     push, insert and reserve: LC_ERR_NOMEM, when
 *   fit                      the buffer's size in bytes would not fit in
 *                            a size_t; the array is as it was.
 *   No memory                push, insert and reserve: LC_ERR_NOMEM; the
 *                            array is as it was.
 *   A full array             None: it grows, or fails as above.
 *   An empty array           pop: false.
 *   A broken struct, such    check: a trap, which names the invariant
 *   as a count above the     that broke. The other functions do not
 *   capacity                 look for one: undefined. In a build with
 *                            LD_PARANOID each that may change the array
 *                            checks it as it returns, and traps so.
 *   A change during a pass   The array has no pass of its own.
 *   Threads                  One thread at a time, or any number that
 *                            only read, with get, count, is_empty, data
 *                            and check. Calls that overlap otherwise are a
 *                            data race: undefined, and not detected.
 *   After destroy            Empty, with no buffer, as create made it: it
 *                            may be used, and destroyed, again.
 *   Never made               Undefined.
 */

typedef struct {
    uint8_t *data;          /* heap-allocated buffer */
    size_t   element_size;  /* size of each element */
    size_t   count;         /* number of elements */
    size_t   capacity;      /* allocated capacity (elements) */
} ld_array;

/* An empty array of elements of `element_size` bytes. It allocates nothing
 * yet, and cannot fail: an element_size of 0 gives an array that push,
 * insert and reserve refuse with LC_ERR_INVAL. */
ld_array ld_array_create(size_t element_size);

/* Free the array's buffer. A NULL arr is undefined. */
[[gnu::nonnull(1)]]
void ld_array_destroy(ld_array *arr);

/* Add a copy of the element at `element` to the end. value = pointer to
 * the new element. error = LC_ERR_INVAL when the element size is 0, or
 * LC_ERR_NOMEM when the buffer cannot grow; the array is then as it was.
 * element may be in the array's own buffer, as the comment at the top
 * says. A NULL arr or element is undefined. */
[[nodiscard, gnu::nonnull(1, 2)]]
lc_result_ptr ld_array_push(ld_array *arr, const void *element);

/* Remove the last element and copy it to out. Returns false, and leaves
 * out as it was, if the array is empty. out may be in the array's own
 * buffer. A NULL arr or out is undefined. */
[[gnu::nonnull(1, 2)]]
bool ld_array_pop(ld_array *arr, void *out);

/* Get a pointer to the element at index, or NULL when index is out of
 * range, not below the count. A NULL arr is undefined. */
[[gnu::nonnull(1)]]
void *ld_array_get(const ld_array *arr, size_t index);

/* Get number of elements. A NULL arr is undefined. */
[[gnu::nonnull(1)]]
size_t ld_array_count(const ld_array *arr);

/* Is the array empty? A NULL arr is undefined. */
[[gnu::nonnull(1)]]
bool ld_array_is_empty(const ld_array *arr);

/* Remove all elements (keeps allocated memory). A NULL arr is undefined. */
[[gnu::nonnull(1)]]
void ld_array_clear(ld_array *arr);

/* Ensure capacity for at least `min_capacity` elements. error =
 * LC_ERR_INVAL when the element size is 0, whatever min_capacity is, or
 * LC_ERR_NOMEM when the buffer cannot grow to it; the array is then as it
 * was. A NULL arr is undefined. */
[[nodiscard, gnu::nonnull(1)]]
lc_result ld_array_reserve(ld_array *arr, size_t min_capacity);

/* Insert a copy of the element at `element` at index, shifting those
 * from index on right. value = pointer to the inserted element. error =
 * LC_ERR_INVAL when index is past the count or the element size is 0, or
 * LC_ERR_NOMEM when the buffer cannot grow; the array is then as it was.
 * element may be in the array's own buffer, as the comment at the top
 * says. A NULL arr or element is undefined. */
[[nodiscard, gnu::nonnull(1, 3)]]
lc_result_ptr ld_array_insert(ld_array *arr, size_t index, const void *element);

/* Remove the element at index, shifting those after it left. error =
 * LC_ERR_INVAL when index is out of range, not below the count; the array
 * is then as it was. A NULL arr is undefined. */
[[nodiscard, gnu::nonnull(1)]]
lc_result ld_array_remove(ld_array *arr, size_t index);

/* Get pointer to underlying data. A NULL arr is undefined. */
[[gnu::nonnull(1)]]
void *ld_array_data(const ld_array *arr);

/*
 * Check the array's invariants: return when each holds, and stop the
 * program with lc_panic, naming ld_array_check and the invariant that does
 * not, when one does not, as a stray write into the struct can make. They
 * are, in the order it checks them:
 *
 *   - An array with no buffer has a capacity of 0; one with a buffer has
 *     a capacity above 0, and an element size above 0, as push, insert
 *     and reserve give no buffer to elements of size 0.
 *   - The capacity times the element size, the buffer's size in bytes,
 *     fits in a size_t.
 *   - The count is at most the capacity.
 *
 * It cannot see whether the buffer is as large as that product, as
 * lightc's heap does not say how large a block is, nor anything of the
 * elements, which are the caller's bytes.
 *
 * It takes constant time, reads only the struct, allocates nothing,
 * changes nothing and makes no system call but lc_panic's. It may be
 * called whenever ld_array_count may: from the one thread that uses the
 * array, or from any of the threads that only read it. A build with
 * LD_PARANOID defined calls it as each function that may change the array
 * returns, as README.md says. A NULL arr is undefined.
 */
[[gnu::nonnull(1)]]
void ld_array_check(const ld_array *arr);

#endif
