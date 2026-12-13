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
 */

typedef struct {
    uint8_t *data;          /* heap-allocated buffer */
    size_t   element_size;  /* size of each element */
    size_t   count;         /* number of elements */
    size_t   capacity;      /* allocated capacity (elements) */
} ld_array;

/* An empty array of elements of `element_size` bytes. It allocates nothing yet. */
ld_array ld_array_create(size_t element_size);

/* Free the array's buffer. */
void ld_array_destroy(ld_array *arr);

/* Add element to the end. value = pointer to the new element. */
[[nodiscard]] lc_result_ptr ld_array_push(ld_array *arr, const void *element);

/* Remove and copy last element. Returns false if empty. */
bool ld_array_pop(ld_array *arr, void *out);

/* Get pointer to element at index. No bounds check. */
void *ld_array_get(const ld_array *arr, size_t index);

/* Get number of elements. */
size_t ld_array_count(const ld_array *arr);

/* Is the array empty? */
bool ld_array_is_empty(const ld_array *arr);

/* Remove all elements (keeps allocated memory). */
void ld_array_clear(ld_array *arr);

/* Ensure capacity for at least `min_capacity` elements. */
[[nodiscard]] lc_result ld_array_reserve(ld_array *arr, size_t min_capacity);

/* Insert element at index, shifting others right. value = pointer to inserted element. */
[[nodiscard]] lc_result_ptr ld_array_insert(ld_array *arr, size_t index, const void *element);

/* Remove element at index, shifting others left. */
void ld_array_remove(ld_array *arr, size_t index);

/* Get pointer to underlying data. */
void *ld_array_data(const ld_array *arr);

#endif
