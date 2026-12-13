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
 * Misuse, and the answer each function gives it, the same in every build;
 * README.md's "Misuse" gives the rule. An error is an lc_result's .error.
 * An answer after "From 0.1.0" is one that a change before that release
 * makes, in place of the answer before it, which the code gives until
 * then.
 *
 *   A NULL arr or element    Undefined: each is declared nonnull.
 *   A NULL out               pop: false when the array is empty, else
 *                            undefined. From 0.1.0, undefined: out is
 *                            declared nonnull.
 *   An index out of range    get: NULL. insert, past the count:
 *                            LC_ERR_INVAL. remove: nothing happens.
 *                            From 0.1.0, remove: LC_ERR_INVAL.
 *   An element size of 0     Undefined. From 0.1.0, push, insert and
 *                            reserve: LC_ERR_INVAL.
 *   A size that does not     push, insert and reserve: LC_ERR_NOMEM, when
 *   fit                      the buffer's size in bytes would not fit in
 *                            a size_t; the array is as it was.
 *   No memory                push, insert and reserve: LC_ERR_NOMEM; the
 *                            array is as it was.
 *   A full array             None: it grows, or fails as above.
 *   An empty array           pop: false.
 *   A broken count found     Not looked for: undefined.
 *   A change during a pass   The array has no pass of its own.
 *   Threads                  One thread at a time, or any number that
 *                            only read, with get, count, is_empty and
 *                            data. Calls that overlap otherwise are a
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

/* An empty array of elements of `element_size` bytes. It allocates nothing yet. */
ld_array ld_array_create(size_t element_size);

/* Free the array's buffer. A NULL arr is undefined. */
[[gnu::nonnull(1)]]
void ld_array_destroy(ld_array *arr);

/* Add element to the end. value = pointer to the new element. error =
 * LC_ERR_NOMEM when the buffer cannot grow. A NULL arr or element is
 * undefined. */
[[nodiscard, gnu::nonnull(1, 2)]]
lc_result_ptr ld_array_push(ld_array *arr, const void *element);

/* Remove and copy last element. Returns false if empty. A NULL arr is
 * undefined, as is a NULL out unless the array is empty. */
[[gnu::nonnull(1)]]
bool ld_array_pop(ld_array *arr, void *out);

/* Get pointer to element at index. No bounds check. A NULL arr is
 * undefined. */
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
 * LC_ERR_NOMEM when the buffer cannot grow to it. A NULL arr is
 * undefined. */
[[nodiscard, gnu::nonnull(1)]]
lc_result ld_array_reserve(ld_array *arr, size_t min_capacity);

/* Insert element at index, shifting others right. value = pointer to
 * inserted element. error = LC_ERR_INVAL when index is past the count,
 * LC_ERR_NOMEM when the buffer cannot grow. A NULL arr or element is
 * undefined. */
[[nodiscard, gnu::nonnull(1, 3)]]
lc_result_ptr ld_array_insert(ld_array *arr, size_t index, const void *element);

/* Remove element at index, shifting others left. A NULL arr is
 * undefined. */
[[gnu::nonnull(1)]]
void ld_array_remove(ld_array *arr, size_t index);

/* Get pointer to underlying data. A NULL arr is undefined. */
[[gnu::nonnull(1)]]
void *ld_array_data(const ld_array *arr);

#endif
