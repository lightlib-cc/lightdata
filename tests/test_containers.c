/*
 * test_containers.c — tests for lightdata's containers (array, hashmap, ringbuf, list).
 */

#include "test.h"
#include "regress/misuse.h"   /* misuse_expect_panic and misuse_expect_trap, for the misuse lightdata stops */
#include "../src/internal.h"
#include <lightc/string.h>
#include <lightc/format.h>
#include <lightc/heap.h>
#include <lightc/random.h>
#include <lightdata/array.h>
#include <lightdata/hashmap.h>
#include <lightdata/ringbuf.h>
#include <lightdata/list.h>
#include <lightc/thread.h>
#include <lightc/time.h>
#include <stdatomic.h>

/* ========================================================================
 * ld_array tests
 * ======================================================================== */

static void test_array_create(void) {
    ld_array arr = ld_array_create(sizeof(int32_t));
    TEST_ASSERT_EQ(ld_array_count(&arr), 0);
    TEST_ASSERT(ld_array_is_empty(&arr));
    ld_array_destroy(&arr);
}

static void test_array_push_and_get(void) {
    ld_array arr = ld_array_create(sizeof(int32_t));
    int32_t val = 42;
    lc_result_ptr pr = ld_array_push(&arr, &val);
    TEST_ASSERT_PTR_OK(pr);
    TEST_ASSERT_EQ(ld_array_count(&arr), 1);
    TEST_ASSERT(!ld_array_is_empty(&arr));

    int32_t *got = ld_array_get(&arr, 0);
    TEST_ASSERT_EQ(*got, 42);
    ld_array_destroy(&arr);
}

static void test_array_push_multiple(void) {
    ld_array arr = ld_array_create(sizeof(int32_t));
    for (int32_t i = 0; i < 100; i++) {
        (void)ld_array_push(&arr, &i);
    }
    TEST_ASSERT_EQ(ld_array_count(&arr), 100);

    for (int32_t i = 0; i < 100; i++) {
        int32_t *got = ld_array_get(&arr, (size_t)i);
        TEST_ASSERT_EQ(*got, i);
    }
    ld_array_destroy(&arr);
}

static void test_array_pop(void) {
    ld_array arr = ld_array_create(sizeof(int32_t));
    int32_t val = 99;
    (void)ld_array_push(&arr, &val);

    int32_t out = 0;
    bool ok = ld_array_pop(&arr, &out);
    TEST_ASSERT(ok);
    TEST_ASSERT_EQ(out, 99);
    TEST_ASSERT_EQ(ld_array_count(&arr), 0);
    ld_array_destroy(&arr);
}

static void test_array_pop_empty(void) {
    ld_array arr = ld_array_create(sizeof(int32_t));
    int32_t out = 0;
    bool ok = ld_array_pop(&arr, &out);
    TEST_ASSERT(!ok);
    ld_array_destroy(&arr);
}

static void test_array_clear(void) {
    ld_array arr = ld_array_create(sizeof(int32_t));
    int32_t val = 1;
    (void)ld_array_push(&arr, &val);
    (void)ld_array_push(&arr, &val);
    (void)ld_array_push(&arr, &val);
    TEST_ASSERT_EQ(ld_array_count(&arr), 3);

    ld_array_clear(&arr);
    TEST_ASSERT_EQ(ld_array_count(&arr), 0);
    TEST_ASSERT(ld_array_is_empty(&arr));
    ld_array_destroy(&arr);
}

static void test_array_insert(void) {
    ld_array arr = ld_array_create(sizeof(int32_t));
    int32_t vals[] = {10, 20, 30};
    (void)ld_array_push(&arr, &vals[0]);
    (void)ld_array_push(&arr, &vals[2]);

    /* Insert 20 at index 1 */
    lc_result_ptr pr = ld_array_insert(&arr, 1, &vals[1]);
    TEST_ASSERT_PTR_OK(pr);
    TEST_ASSERT_EQ(ld_array_count(&arr), 3);

    TEST_ASSERT_EQ(*(int32_t *)ld_array_get(&arr, 0), 10);
    TEST_ASSERT_EQ(*(int32_t *)ld_array_get(&arr, 1), 20);
    TEST_ASSERT_EQ(*(int32_t *)ld_array_get(&arr, 2), 30);
    ld_array_destroy(&arr);
}

static void test_array_remove(void) {
    ld_array arr = ld_array_create(sizeof(int32_t));
    int32_t vals[] = {10, 20, 30};
    for (int i = 0; i < 3; i++) (void)ld_array_push(&arr, &vals[i]);

    TEST_ASSERT_OK(ld_array_remove(&arr, 1)); /* remove 20 */
    TEST_ASSERT_EQ(ld_array_count(&arr), 2);
    TEST_ASSERT_EQ(*(int32_t *)ld_array_get(&arr, 0), 10);
    TEST_ASSERT_EQ(*(int32_t *)ld_array_get(&arr, 1), 30);
    ld_array_destroy(&arr);
}

static void test_array_reserve(void) {
    ld_array arr = ld_array_create(sizeof(int32_t));
    TEST_ASSERT_OK(ld_array_reserve(&arr, 1024));
    /* Should be able to push without reallocation */
    for (int32_t i = 0; i < 1024; i++) {
        (void)ld_array_push(&arr, &i);
    }
    TEST_ASSERT_EQ(ld_array_count(&arr), 1024);
    ld_array_destroy(&arr);
}

/* Integer-overflow hardening (H3): oversized reserves must fail cleanly —
 * neither wrap new_cap * element_size into an under-allocation (making every
 * later push an OOB write) nor let the capacity-doubling loop wrap to 0 and
 * spin forever. The array must stay fully usable after the failed reserve. */
static void test_array_reserve_overflow(void) {
    ld_array arr = ld_array_create(sizeof(uint64_t));
    uint64_t v = 42;
    TEST_ASSERT_PTR_OK(ld_array_push(&arr, &v));

    /* new_cap * 8 overflows size_t → must report NOMEM, not under-allocate. */
    TEST_ASSERT_EQ(ld_array_reserve(&arr, SIZE_MAX / 4).error, (int32_t)LC_ERR_NOMEM);

    /* min_capacity beyond SIZE_MAX/2: unchecked doubling wraps to 0 and loops
     * forever. With the clamp this must terminate and fail (alloc rejects). */
    TEST_ASSERT_EQ(ld_array_reserve(&arr, SIZE_MAX - 1).error, (int32_t)LC_ERR_NOMEM);

    /* Array is intact and still functional after the failed reserves. */
    TEST_ASSERT_EQ(ld_array_count(&arr), 1);
    TEST_ASSERT_EQ(*(uint64_t *)ld_array_get(&arr, 0), (uint64_t)42);
    v = 43;
    TEST_ASSERT_PTR_OK(ld_array_push(&arr, &v));
    TEST_ASSERT_EQ(*(uint64_t *)ld_array_get(&arr, 1), (uint64_t)43);

    ld_array_destroy(&arr);
}

static void test_array_destroy(void) {
    ld_array arr = ld_array_create(sizeof(int32_t));
    int32_t val = 1;
    (void)ld_array_push(&arr, &val);
    ld_array_destroy(&arr);
    TEST_ASSERT_EQ(ld_array_count(&arr), 0);
    TEST_ASSERT_NULL(ld_array_data(&arr));
}

/* ===== The answers of <lightdata/array.h>'s Misuse =====
 *
 * Each error the header documents, and the NULL and false of a lookup or
 * a pop, with the array as it was after each error.
 */

/* An array whose buffer's size in bytes would not fit in a size_t: push,
 * insert and reserve say LC_ERR_NOMEM, and allocate nothing. With 8
 * elements of 2^61 bytes, the first growth is 2^64 bytes. */
static void test_array_size_that_does_not_fit_is_nomem(void) {
    ld_array arr = ld_array_create((size_t)1 << 61);
    uint8_t element = 7;
    TEST_ASSERT_EQ(ld_array_push(&arr, &element).error, (int32_t)LC_ERR_NOMEM);
    TEST_ASSERT_EQ(ld_array_insert(&arr, 0, &element).error, (int32_t)LC_ERR_NOMEM);
    TEST_ASSERT_EQ(ld_array_reserve(&arr, 1).error, (int32_t)LC_ERR_NOMEM);
    TEST_ASSERT_EQ(ld_array_count(&arr), (size_t)0);
    TEST_ASSERT_EQ(arr.capacity, (size_t)0);
    TEST_ASSERT_NULL(ld_array_data(&arr));
    ld_array_destroy(&arr);
}

/* A buffer the heap cannot give, of 2^62 bytes, which fits in a size_t:
 * LC_ERR_NOMEM again, and the array keeps its elements and its buffer. */
static void test_array_no_memory_is_nomem(void) {
    ld_array arr = ld_array_create(1);
    uint8_t element = 7;
    TEST_REQUIRE_PTR_OK(ld_array_push(&arr, &element));
    uint8_t *data = ld_array_data(&arr);
    size_t capacity = arr.capacity;
    TEST_ASSERT_EQ(ld_array_reserve(&arr, (size_t)1 << 62).error, (int32_t)LC_ERR_NOMEM);
    TEST_ASSERT(ld_array_data(&arr) == data);
    TEST_ASSERT_EQ(arr.capacity, capacity);
    TEST_ASSERT_EQ(ld_array_count(&arr), (size_t)1);
    TEST_ASSERT_EQ(*(uint8_t *)ld_array_get(&arr, 0), (uint8_t)7);
    ld_array_destroy(&arr);
}

/* insert past the count says LC_ERR_INVAL and changes nothing; at the
 * count it appends. */
static void test_array_insert_past_the_count_is_inval(void) {
    ld_array arr = ld_array_create(sizeof(int32_t));
    int32_t vals[] = { 10, 20, 30 };
    TEST_ASSERT_EQ(ld_array_insert(&arr, 1, &vals[0]).error, (int32_t)LC_ERR_INVAL);
    TEST_REQUIRE_PTR_OK(ld_array_push(&arr, &vals[0]));
    TEST_REQUIRE_PTR_OK(ld_array_push(&arr, &vals[1]));
    TEST_ASSERT_EQ(ld_array_insert(&arr, 3, &vals[2]).error, (int32_t)LC_ERR_INVAL);
    TEST_ASSERT_EQ(ld_array_insert(&arr, SIZE_MAX, &vals[2]).error, (int32_t)LC_ERR_INVAL);
    TEST_ASSERT_EQ(ld_array_count(&arr), (size_t)2);
    TEST_ASSERT_PTR_OK(ld_array_insert(&arr, 2, &vals[2]));
    TEST_ASSERT_EQ(*(int32_t *)ld_array_get(&arr, 2), 30);
    ld_array_destroy(&arr);
}

/* get out of range says NULL, on an empty array too; pop of an empty
 * array says false and leaves out as it was. */
static void test_array_get_out_of_range_and_pop_of_empty(void) {
    ld_array arr = ld_array_create(sizeof(int32_t));
    TEST_ASSERT_NULL(ld_array_get(&arr, 0));
    int32_t val = 5, out = 9;
    TEST_REQUIRE_PTR_OK(ld_array_push(&arr, &val));
    TEST_ASSERT_NOT_NULL(ld_array_get(&arr, 0));
    TEST_ASSERT_NULL(ld_array_get(&arr, 1));
    TEST_ASSERT_NULL(ld_array_get(&arr, SIZE_MAX));
    TEST_ASSERT(ld_array_pop(&arr, &out));
    TEST_ASSERT(!ld_array_pop(&arr, &out));
    TEST_ASSERT_EQ(out, 5);
    ld_array_destroy(&arr);
}

/* After destroy the array is empty, with no buffer, as create made it,
 * and its element size: it may be used, and destroyed, again. */
static void test_array_after_destroy_is_as_made(void) {
    ld_array arr = ld_array_create(sizeof(int32_t));
    int32_t val = 1;
    TEST_REQUIRE_PTR_OK(ld_array_push(&arr, &val));
    ld_array_destroy(&arr);
    ld_array_destroy(&arr);
    TEST_ASSERT_EQ(arr.element_size, sizeof(int32_t));
    TEST_ASSERT_EQ(arr.capacity, (size_t)0);
    for (int32_t i = 0; i < 20; i++) TEST_REQUIRE_PTR_OK(ld_array_push(&arr, &i));
    TEST_ASSERT_EQ(ld_array_count(&arr), (size_t)20);
    TEST_ASSERT_EQ(*(int32_t *)ld_array_get(&arr, 19), 19);
    ld_array_destroy(&arr);
    TEST_ASSERT_NULL(ld_array_data(&arr));
}

/* remove at the count or past it says LC_ERR_INVAL and changes nothing,
 * on an empty array too. */
static void test_array_remove_out_of_range_is_inval(void) {
    ld_array arr = ld_array_create(sizeof(int32_t));
    TEST_ASSERT_EQ(ld_array_remove(&arr, 0).error, (int32_t)LC_ERR_INVAL);
    int32_t vals[] = { 10, 20, 30 };
    for (int i = 0; i < 3; i++) TEST_REQUIRE_PTR_OK(ld_array_push(&arr, &vals[i]));
    TEST_ASSERT_EQ(ld_array_remove(&arr, 3).error, (int32_t)LC_ERR_INVAL);
    TEST_ASSERT_EQ(ld_array_remove(&arr, SIZE_MAX).error, (int32_t)LC_ERR_INVAL);
    TEST_ASSERT_EQ(ld_array_count(&arr), (size_t)3);
    for (size_t i = 0; i < 3; i++) TEST_ASSERT_EQ(*(int32_t *)ld_array_get(&arr, i), vals[i]);
    TEST_ASSERT_OK(ld_array_remove(&arr, 2));
    TEST_ASSERT_EQ(ld_array_count(&arr), (size_t)2);
    TEST_ASSERT_EQ(ld_array_remove(&arr, 2).error, (int32_t)LC_ERR_INVAL);
    ld_array_destroy(&arr);
}

/* An element size of 0: push, insert and reserve say LC_ERR_INVAL, every
 * time and whatever min_capacity is, so the array stays empty, with no
 * buffer, and the calls that read it see an empty array. */
static void test_array_element_size_of_zero_is_inval(void) {
    ld_array arr = ld_array_create(0);
    uint8_t element = 7, out = 9;
    for (int i = 0; i < 40; i++) {
        TEST_ASSERT_EQ(ld_array_push(&arr, &element).error, (int32_t)LC_ERR_INVAL);
        TEST_ASSERT_EQ(ld_array_insert(&arr, 0, &element).error, (int32_t)LC_ERR_INVAL);
    }
    TEST_ASSERT_EQ(ld_array_insert(&arr, 1, &element).error, (int32_t)LC_ERR_INVAL);
    TEST_ASSERT_EQ(ld_array_reserve(&arr, 0).error, (int32_t)LC_ERR_INVAL);
    TEST_ASSERT_EQ(ld_array_reserve(&arr, 1).error, (int32_t)LC_ERR_INVAL);
    TEST_ASSERT_EQ(ld_array_reserve(&arr, 1000).error, (int32_t)LC_ERR_INVAL);
    TEST_ASSERT_EQ(ld_array_reserve(&arr, SIZE_MAX).error, (int32_t)LC_ERR_INVAL);
    TEST_ASSERT_EQ(ld_array_count(&arr), (size_t)0);
    TEST_ASSERT(ld_array_is_empty(&arr));
    TEST_ASSERT_EQ(arr.capacity, (size_t)0);
    TEST_ASSERT_NULL(ld_array_data(&arr));
    TEST_ASSERT_NULL(ld_array_get(&arr, 0));
    TEST_ASSERT(!ld_array_pop(&arr, &out));
    TEST_ASSERT_EQ(out, (uint8_t)9);
    TEST_ASSERT_EQ(ld_array_remove(&arr, 0).error, (int32_t)LC_ERR_INVAL);
    ld_array_destroy(&arr);
    TEST_ASSERT_EQ(ld_array_push(&arr, &element).error, (int32_t)LC_ERR_INVAL);
}

/* An element past the count, left there by a pop, a remove or a clear:
 * insert copies the bytes it held, wherever it goes, with room to spare
 * and with one free slot only, which is the element's own. */
static void test_array_insert_of_an_element_past_the_count(void) {
    ld_array arr = ld_array_create(sizeof(int64_t));
    TEST_REQUIRE_OK(ld_array_reserve(&arr, 16));
    for (int64_t i = 0; i < 4; i++) TEST_REQUIRE_PTR_OK(ld_array_push(&arr, &(int64_t){ 10 * (i + 1) }));
    int64_t *last = ld_array_get(&arr, 3), out;
    TEST_REQUIRE(ld_array_pop(&arr, &out));
    TEST_REQUIRE_PTR_OK(ld_array_insert(&arr, 1, last));               /* 10 40 20 30 */
    TEST_ASSERT_EQ(*(int64_t *)ld_array_get(&arr, 0), (int64_t)10);
    TEST_ASSERT_EQ(*(int64_t *)ld_array_get(&arr, 1), (int64_t)40);
    TEST_ASSERT_EQ(*(int64_t *)ld_array_get(&arr, 2), (int64_t)20);
    TEST_ASSERT_EQ(*(int64_t *)ld_array_get(&arr, 3), (int64_t)30);
    TEST_ASSERT_EQ(ld_array_count(&arr), (size_t)4);
    ld_array_destroy(&arr);

    /* A full array of 8 less its last: the slot past the count is the only
     * free one, and holds the element. */
    arr = ld_array_create(sizeof(int64_t));
    for (int64_t i = 0; i < 8; i++) TEST_REQUIRE_PTR_OK(ld_array_push(&arr, &(int64_t){ 100 + i }));
    TEST_REQUIRE_EQ(arr.capacity, (size_t)8);
    last = ld_array_get(&arr, 7);
    TEST_REQUIRE(ld_array_pop(&arr, &out));
    TEST_REQUIRE_PTR_OK(ld_array_insert(&arr, 0, last));
    TEST_ASSERT_EQ(arr.capacity, (size_t)8);
    TEST_ASSERT_EQ(*(int64_t *)ld_array_get(&arr, 0), (int64_t)107);
    for (size_t i = 1; i < 8; i++) TEST_ASSERT_EQ(*(int64_t *)ld_array_get(&arr, i), (int64_t)(100 + i - 1));

    /* After a remove, the slot past the count holds the old last element;
     * after a clear, every slot holds what it did. Insert each at 0, the
     * first first, each then in the slot past the count, and the array is
     * reversed. */
    int64_t *slot[8];
    for (size_t i = 0; i < 8; i++) slot[i] = ld_array_get(&arr, i);
    TEST_REQUIRE_OK(ld_array_remove(&arr, 0));
    TEST_REQUIRE_PTR_OK(ld_array_insert(&arr, 0, slot[7]));
    TEST_ASSERT_EQ(*(int64_t *)ld_array_get(&arr, 0), (int64_t)106);
    TEST_ASSERT_EQ(*(int64_t *)ld_array_get(&arr, 7), (int64_t)106);
    int64_t was[8];
    for (size_t i = 0; i < 8; i++) was[i] = *slot[i];
    ld_array_clear(&arr);
    for (size_t i = 0; i < 8; i++) TEST_REQUIRE_PTR_OK(ld_array_insert(&arr, 0, slot[i]));
    for (size_t i = 0; i < 8; i++) TEST_ASSERT_EQ(*(int64_t *)ld_array_get(&arr, i), was[7 - i]);
    ld_array_destroy(&arr);
}

/* push of an element past the count copies the bytes it held: the one just
 * popped, which is the slot it goes to, and one further on. */
static void test_array_push_of_an_element_past_the_count(void) {
    ld_array arr = ld_array_create(sizeof(int64_t));
    for (int64_t i = 0; i < 5; i++) TEST_REQUIRE_PTR_OK(ld_array_push(&arr, &(int64_t){ 50 + i }));
    int64_t *third = ld_array_get(&arr, 3), *fourth = ld_array_get(&arr, 4), out;
    TEST_REQUIRE(ld_array_pop(&arr, &out));
    TEST_REQUIRE_PTR_OK(ld_array_push(&arr, fourth));
    TEST_ASSERT_EQ(*(int64_t *)ld_array_get(&arr, 4), (int64_t)54);
    TEST_REQUIRE(ld_array_pop(&arr, &out));
    TEST_REQUIRE(ld_array_pop(&arr, &out));
    TEST_REQUIRE_PTR_OK(ld_array_push(&arr, fourth));
    TEST_ASSERT_EQ(*(int64_t *)ld_array_get(&arr, 3), (int64_t)54);
    TEST_REQUIRE_PTR_OK(ld_array_push(&arr, third));
    TEST_ASSERT_EQ(*(int64_t *)ld_array_get(&arr, 4), (int64_t)54);
    TEST_ASSERT_EQ(ld_array_count(&arr), (size_t)5);
    ld_array_destroy(&arr);
}

/* pop's out may be in the buffer: an element to overwrite with the last
 * one, or the slot popped itself. */
static void test_array_pop_into_its_own_buffer(void) {
    ld_array arr = ld_array_create(sizeof(int64_t));
    for (int64_t i = 0; i < 4; i++) TEST_REQUIRE_PTR_OK(ld_array_push(&arr, &(int64_t){ 70 + i }));
    TEST_REQUIRE(ld_array_pop(&arr, ld_array_get(&arr, 1)));          /* 70 73 72 */
    TEST_ASSERT_EQ(ld_array_count(&arr), (size_t)3);
    TEST_ASSERT_EQ(*(int64_t *)ld_array_get(&arr, 1), (int64_t)73);
    TEST_REQUIRE(ld_array_pop(&arr, ld_array_get(&arr, 2)));          /* 70 73 */
    TEST_ASSERT_EQ(ld_array_count(&arr), (size_t)2);
    TEST_ASSERT_EQ(*(int64_t *)ld_array_get(&arr, 1), (int64_t)73);
    ld_array_destroy(&arr);
}

/* What push and insert add, against a model, for an element at every byte
 * offset of the buffer, on a slot's edge or across two, live or past the
 * count, at every index and every count up to the capacity, of 8: the
 * full array grows. The buffer's bytes are all different, those past the
 * count put there by pops, and the element's are read before the call.
 * Sizes of 1, 3, 8 and 72 bytes: 72 is more than the piece insert swaps
 * through at a time. */
enum { ARRAY_MODEL_CAP = 8, ARRAY_MODEL_MAX_SIZE = 72 };

static uint8_t array_model_byte(size_t at) {
    return (uint8_t)(at * 7 + at / 251 + 1);
}

/* An array of `size`-byte elements, capacity 8, whose buffer holds
 * array_model_byte(i) at each byte i, with count elements live. */
static bool array_model_make(ld_array *arr, size_t size, size_t count) {
    *arr = ld_array_create(size);
    if (lc_is_err(ld_array_reserve(arr, ARRAY_MODEL_CAP)) || arr->capacity != ARRAY_MODEL_CAP)
        return false;
    uint8_t element[ARRAY_MODEL_MAX_SIZE];
    for (size_t i = 0; i < ARRAY_MODEL_CAP; i++) {
        for (size_t b = 0; b < size; b++) element[b] = array_model_byte(i * size + b);
        if (lc_ptr_is_err(ld_array_push(arr, element))) return false;
    }
    while (ld_array_count(arr) > count)
        if (!ld_array_pop(arr, element)) return false;
    return true;
}

static void test_array_push_and_insert_of_every_offset_of_the_buffer(void) {
    static const size_t sizes[] = { 1, 3, 8, ARRAY_MODEL_MAX_SIZE };
    uint8_t element[ARRAY_MODEL_MAX_SIZE];
    uint8_t want[(ARRAY_MODEL_CAP + 1) * ARRAY_MODEL_MAX_SIZE];
    for (size_t s = 0; s < sizeof sizes / sizeof sizes[0]; s++) {
        size_t size = sizes[s];
        for (size_t count = 0; count <= ARRAY_MODEL_CAP; count++) {
            for (size_t off = 0; off + size <= ARRAY_MODEL_CAP * size; off++) {
                /* index == count + 1 stands for push. */
                for (size_t index = 0; index <= count + 1; index++) {
                    ld_array arr;
                    TEST_REQUIRE(array_model_make(&arr, size, count));
                    uint8_t *data = ld_array_data(&arr);
                    lc_bytes_copy(element, data + off, size);
                    bool push = index == count + 1;
                    size_t at = push ? count : index;
                    lc_bytes_copy(want, data, at * size);
                    lc_bytes_copy(want + at * size, element, size);
                    lc_bytes_copy(want + (at + 1) * size, data + at * size, (count - at) * size);
                    lc_result_ptr r = push ? ld_array_push(&arr, data + off)
                                           : ld_array_insert(&arr, index, data + off);
                    TEST_REQUIRE_PTR_OK(r);
                    TEST_ASSERT(r.value == ld_array_get(&arr, at));
                    TEST_REQUIRE_EQ(ld_array_count(&arr), count + 1);
                    if (lc_bytes_compare(ld_array_data(&arr), want, (count + 1) * size) != 0) {
                        /* Each of these fails, to print the case. */
                        TEST_ASSERT_EQ(size, SIZE_MAX);
                        TEST_ASSERT_EQ(count, SIZE_MAX);
                        TEST_ASSERT_EQ(off, SIZE_MAX);
                        TEST_ASSERT_EQ(index, SIZE_MAX);
                        ld_array_destroy(&arr);
                        return;
                    }
                    ld_array_destroy(&arr);
                }
            }
        }
    }
}

/* ========================================================================
 * ld_hashmap tests
 * ======================================================================== */

/* Whether the map holds key with value, NULL or not, as ld_hashmap_find
 * says it: true, and value written to its *value. That starts as the
 * variable's own address, which no map here holds, so a find that writes
 * nothing is seen. */
static bool holds(const ld_hashmap *map, const char *key, void *value) {
    void *found = &found;
    return ld_hashmap_find(map, key, &found) && found == value;
}

/* Whether the map does not hold key, as ld_hashmap_find says it: false,
 * and NULL written to its *value. */
static bool lacks(const ld_hashmap *map, const char *key) {
    void *found = &found;
    return !ld_hashmap_find(map, key, &found) && found == NULL;
}

static void test_hashmap_create(void) {
    ld_hashmap map = ld_hashmap_create();
    TEST_ASSERT_EQ(ld_hashmap_count(&map), 0);
    ld_hashmap_destroy(&map);
}

static void test_hashmap_set_and_find(void) {
    ld_hashmap map = ld_hashmap_create();
    TEST_ASSERT_OK(ld_hashmap_set(&map, "key1", (void *)100));
    TEST_ASSERT_EQ(ld_hashmap_count(&map), 1);

    void *val = NULL;
    TEST_ASSERT(ld_hashmap_find(&map, "key1", &val));
    TEST_ASSERT_EQ((uintptr_t)val, 100);
    ld_hashmap_destroy(&map);
}

static void test_hashmap_find_missing(void) {
    ld_hashmap map = ld_hashmap_create();
    void *val = (void *)1;
    TEST_ASSERT(!ld_hashmap_find(&map, "nonexistent", &val));
    TEST_ASSERT_NULL(val);
    ld_hashmap_destroy(&map);
}

static void test_hashmap_overwrite(void) {
    ld_hashmap map = ld_hashmap_create();
    (void)ld_hashmap_set(&map, "key", (void *)1);
    (void)ld_hashmap_set(&map, "key", (void *)2);
    TEST_ASSERT_EQ(ld_hashmap_count(&map), 1);
    void *val = NULL;
    TEST_ASSERT(ld_hashmap_find(&map, "key", &val));
    TEST_ASSERT_EQ((uintptr_t)val, 2);
    ld_hashmap_destroy(&map);
}

static void test_hashmap_remove(void) {
    ld_hashmap map = ld_hashmap_create();
    (void)ld_hashmap_set(&map, "key", (void *)42);
    void *removed = NULL;
    TEST_ASSERT(ld_hashmap_remove(&map, "key", &removed));
    TEST_ASSERT_EQ((uintptr_t)removed, 42);
    TEST_ASSERT_EQ(ld_hashmap_count(&map), 0);
    void *val = (void *)1;
    TEST_ASSERT(!ld_hashmap_find(&map, "key", &val));
    TEST_ASSERT_NULL(val);
    ld_hashmap_destroy(&map);
}

static void test_hashmap_remove_missing(void) {
    ld_hashmap map = ld_hashmap_create();
    void *removed = (void *)1;
    TEST_ASSERT(!ld_hashmap_remove(&map, "nope", &removed));
    TEST_ASSERT_NULL(removed);
    ld_hashmap_destroy(&map);
}

static void test_hashmap_contains(void) {
    ld_hashmap map = ld_hashmap_create();
    (void)ld_hashmap_set(&map, "present", (void *)1);
    TEST_ASSERT(ld_hashmap_contains(&map, "present"));
    TEST_ASSERT(!ld_hashmap_contains(&map, "absent"));
    ld_hashmap_destroy(&map);
}

static void test_hashmap_count(void) {
    ld_hashmap map = ld_hashmap_create();
    TEST_ASSERT_EQ(ld_hashmap_count(&map), 0);
    (void)ld_hashmap_set(&map, "a", (void *)1);
    TEST_ASSERT_EQ(ld_hashmap_count(&map), 1);
    (void)ld_hashmap_set(&map, "b", (void *)2);
    TEST_ASSERT_EQ(ld_hashmap_count(&map), 2);
    (void)ld_hashmap_remove(&map, "a", NULL);
    TEST_ASSERT_EQ(ld_hashmap_count(&map), 1);
    ld_hashmap_destroy(&map);
}

/* Callback for iterate test */
static bool _iterate_sum_cb(const char *key, void *value, void *user_data) {
    (void)key;
    uintptr_t *sum = user_data;
    *sum += (uintptr_t)value;
    return true;
}

static void test_hashmap_iterate(void) {
    ld_hashmap map = ld_hashmap_create();
    (void)ld_hashmap_set(&map, "a", (void *)10);
    (void)ld_hashmap_set(&map, "b", (void *)20);
    (void)ld_hashmap_set(&map, "c", (void *)30);

    uintptr_t sum = 0;
    ld_hashmap_iterate(&map, _iterate_sum_cb, &sum);
    TEST_ASSERT_EQ(sum, 60);
    ld_hashmap_destroy(&map);
}

static void test_hashmap_many_keys(void) {
    /*
     * Insert many keys to force hash collisions and table growth.
     * We generate keys like "key_000" .. "key_199" using the format builder.
     */
    ld_hashmap map = ld_hashmap_create();
    char keybuf[16];

    for (uintptr_t i = 0; i < 200; i++) {
        lc_format fmt = lc_format_start(keybuf, sizeof(keybuf));
        lc_format_add_text(&fmt, "key_");
        lc_format_add_unsigned_padded(&fmt, i, 3, '0');
        lc_format_finish(&fmt);

        TEST_ASSERT_OK(ld_hashmap_set(&map, keybuf, (void *)i));
    }
    TEST_ASSERT_EQ(ld_hashmap_count(&map), 200);

    /* Verify all keys are retrievable */
    for (uintptr_t i = 0; i < 200; i++) {
        lc_format fmt = lc_format_start(keybuf, sizeof(keybuf));
        lc_format_add_text(&fmt, "key_");
        lc_format_add_unsigned_padded(&fmt, i, 3, '0');
        lc_format_finish(&fmt);

        TEST_ASSERT(holds(&map, keybuf, (void *)i));
    }

    ld_hashmap_destroy(&map);
}

static void test_hashmap_destroy(void) {
    ld_hashmap map = ld_hashmap_create();
    (void)ld_hashmap_set(&map, "x", (void *)1);
    (void)ld_hashmap_set(&map, "y", (void *)2);
    ld_hashmap_destroy(&map);
    TEST_ASSERT_EQ(ld_hashmap_count(&map), 0);
}

/* ===== The map's key =====
 *
 * Each map hashes with SipHash-1-3 under a key of its own: from the
 * kernel's random pool, taken by the first ld_hashmap_set that allocates,
 * or the caller's, of ld_hashmap_create_keyed. These check that a map of
 * either kind holds its key as <lightdata/hashmap.h> says, that its
 * entries are placed by SipHash-1-3 of their strings under that key, and
 * what keying each map buys: two maps place the same keys differently,
 * keys chosen to collide under the map's earlier hash, FNV-1a, cost what
 * random keys do, and copying a map by iterating it costs what inserting
 * its keys in random order does. The costs are counted in probes, from
 * the entries' distances, so a slow machine does not change them.
 */

/* The SipHash reference's key, 00 01 .. 0f, and SipHash-1-3 of the empty
 * message under it, the first vector of tests/siphash_vectors.h, from
 * Rust's SipHasher13. */
static const uint8_t reference_key_bytes[16] = {
    0x00, 0x01, 0x02, 0x03, 0x04, 0x05, 0x06, 0x07, 0x08, 0x09, 0x0a, 0x0b, 0x0c, 0x0d, 0x0e, 0x0f,
};
#define HASH_OF_EMPTY_UNDER_REFERENCE_KEY 0xabac0158050fc4dcu

static const uint8_t *reference_key(void) {
    return reference_key_bytes;
}

static bool all_zero(const uint8_t *bytes, size_t length) {
    uint8_t any = 0;
    for (size_t i = 0; i < length; i++) any |= bytes[i];
    return any == 0;
}

static bool same_bytes(const uint8_t *a, const uint8_t *b, size_t length) {
    for (size_t i = 0; i < length; i++)
        if (a[i] != b[i]) return false;
    return true;
}

/* The key "<prefix><n>", padded to 6 digits, in buf. */
static const char *numbered_key(char *buf, size_t size, const char *prefix, uintptr_t n) {
    lc_format fmt = lc_format_start(buf, size);
    lc_format_add_text(&fmt, prefix);
    lc_format_add_unsigned_padded(&fmt, n, 6, '0');
    lc_format_finish(&fmt);
    return buf;
}

/* How far the entry in slot i of map lies past its home slot, the low bits
 * of its hash: the map keeps no distance, as these two give it. */
static size_t entry_distance(const ld_hashmap *map, size_t i) {
    return (i - (size_t)map->entries[i].hash) & (map->capacity - 1);
}

/* Every entry of map holds SipHash-1-3 of its string under the map's key,
 * which places it, and its string's length. */
static size_t entries_not_placed_by_their_hash(const ld_hashmap *map) {
    size_t wrong = 0;
    for (size_t i = 0; i < map->capacity; i++) {
        const ld_hashmap_entry *e = &map->entries[i];
        if (e->key == NULL) continue;
        size_t length = lc_string_length(e->key);
        if (e->hash != ld_siphash13(map->hash_key, e->key, length) || e->length != length) wrong++;
    }
    return wrong;
}

/* --- The probes of a map's inserts, from its entries' distances --- */

/* The sum of the distances of the map's entries from their home slots. */
static size_t distance_sum(const ld_hashmap *map) {
    size_t sum = 0;
    for (size_t i = 0; i < map->capacity; i++)
        if (map->entries[i].key != NULL) sum += entry_distance(map, i);
    return sum;
}

/*
 * An insert walks from its key's home slot to the first empty slot, and
 * every entry from there back to where the key goes moves one slot on, as
 * Robin Hood moves them: so it adds to the sum of the distances the slots
 * it walked past, and its probes are one more than that. A growth
 * rehashes the table, so the sum is read before each set that grows it,
 * and again after; the set that grows it counts one probe.
 */
typedef struct {
    size_t probes;   /* of the sets so far, but those since the last growth */
    size_t since;    /* the sum of distances after the last growth */
} probe_meter;

/* Set a new key, counting its probes: false when the set failed, or when
 * the map grew where the meter did not expect it to, which a change of
 * the map's rule of growth would make, and the meter must follow. */
static bool metered_set(ld_hashmap *map, probe_meter *m, const char *key, void *value) {
    /* The map grows before one more entry would fill more than 3/4 of
     * its slots. */
    bool grows = map->capacity == 0 || map->count + 1 > map->capacity - map->capacity / 4;
    size_t capacity = map->capacity;
    if (grows) m->probes += distance_sum(map) - m->since;
    if (lc_is_err(ld_hashmap_set(map, key, value))) return false;
    if ((map->capacity != capacity) != grows) return false;
    if (grows) m->since = distance_sum(map);
    m->probes++;
    return true;
}

/* The probes of every set so far. */
static size_t meter_total(const ld_hashmap *map, const probe_meter *m) {
    return m->probes + distance_sum(map) - m->since;
}

static void print_probes(const char *what, size_t probes, size_t keys) {
    _test_print_text("  ");
    _test_print_text(what);
    _test_print_text(": ");
    lc_print_unsigned(TEST_FD, probes);
    _test_print_text(" probes for ");
    lc_print_unsigned(TEST_FD, keys);
    _test_print_text(" keys\n");
}

/* The rekeys the map made, and skipped, as src/internal.h reads them: the
 * probe bound's, which keys that do not pile up never call for. */
static size_t rekeys_and_skips(const ld_hashmap *map) {
    size_t skipped;
    size_t rekeys = ld_hashmap_rekeys(map, &skipped);
    return rekeys + skipped;
}

/* --- The two kinds of map --- */

/* ld_hashmap_create allocates nothing and has no key yet; its first set
 * takes one, and a later set keeps it. */
static void test_hashmap_create_takes_its_key_at_its_first_set(void) {
    ld_hashmap map = ld_hashmap_create();
    TEST_ASSERT_NULL(map.entries);
    TEST_ASSERT_EQ(map.capacity, (size_t)0);
    TEST_ASSERT(!map.keyed);
    TEST_ASSERT(all_zero(map.hash_key, sizeof map.hash_key));
    TEST_ASSERT(!ld_hashmap_contains(&map, "a"));
    void *value = (void *)1;
    TEST_ASSERT(!ld_hashmap_find(&map, "a", &value));
    TEST_ASSERT_NULL(value);
    TEST_ASSERT(!ld_hashmap_remove(&map, "a", NULL));
    TEST_ASSERT(!map.keyed);

    TEST_REQUIRE_OK(ld_hashmap_set(&map, "a", (void *)1));
    TEST_ASSERT(map.keyed);
    TEST_ASSERT(!all_zero(map.hash_key, sizeof map.hash_key));   /* once in 2^128 runs */
    uint8_t first[16];
    lc_bytes_copy(first, map.hash_key, sizeof first);

    char buf[16];
    for (uintptr_t i = 0; i < 100; i++)
        TEST_REQUIRE_OK(ld_hashmap_set(&map, numbered_key(buf, sizeof buf, "k", i), (void *)(i + 2)));
    TEST_ASSERT(same_bytes(first, map.hash_key, sizeof first));
    TEST_ASSERT_EQ(entries_not_placed_by_their_hash(&map), (size_t)0);
    ld_hashmap_destroy(&map);
}

/* ld_hashmap_create_keyed copies the caller's key, allocates nothing, and
 * hashes with that key from its first set on. */
static void test_hashmap_create_keyed_copies_the_callers_key(void) {
    uint8_t key[16];
    lc_bytes_copy(key, reference_key(), sizeof key);
    ld_hashmap map = ld_hashmap_create_keyed(key);
    TEST_ASSERT_NULL(map.entries);
    TEST_ASSERT_EQ(map.capacity, (size_t)0);
    TEST_ASSERT(map.keyed);
    TEST_ASSERT(same_bytes(map.hash_key, reference_key(), 16));

    lc_bytes_fill(key, 0xee, sizeof key);   /* the map has its own copy */
    TEST_REQUIRE_OK(ld_hashmap_set(&map, "a", (void *)1));
    TEST_ASSERT(same_bytes(map.hash_key, reference_key(), 16));
    TEST_ASSERT_EQ(entries_not_placed_by_their_hash(&map), (size_t)0);
    ld_hashmap_destroy(&map);
}

/* A caller's key places keys the same way on every run: the empty string
 * lands where SipHash-1-3's known answer for it under the reference's key
 * says, every entry where its hash under that key says, and two maps of
 * the one key hold the same keys in the same slots. */
static void test_hashmap_callers_key_places_keys_alike_on_every_run(void) {
    uint64_t want = HASH_OF_EMPTY_UNDER_REFERENCE_KEY;
    ld_hashmap map = ld_hashmap_create_keyed(reference_key());
    TEST_REQUIRE_OK(ld_hashmap_set(&map, "", (void *)7));
    TEST_REQUIRE_EQ(map.capacity, (size_t)16);
    size_t slot = (size_t)(want & 15);
    TEST_REQUIRE_NOT_NULL(map.entries[slot].key);
    TEST_ASSERT_EQ(map.entries[slot].key[0], '\0');
    TEST_ASSERT_EQ(map.entries[slot].hash, want);
    TEST_ASSERT_EQ((uintptr_t)map.entries[slot].value, (uintptr_t)7);

    ld_hashmap other = ld_hashmap_create_keyed(reference_key());
    TEST_REQUIRE_OK(ld_hashmap_set(&other, "", (void *)7));
    char buf[16];
    for (uintptr_t i = 0; i < 1000; i++) {
        TEST_REQUIRE_OK(ld_hashmap_set(&map, numbered_key(buf, sizeof buf, "k", i), (void *)i));
        TEST_REQUIRE_OK(ld_hashmap_set(&other, buf, (void *)i));
    }
    TEST_ASSERT_EQ(entries_not_placed_by_their_hash(&map), (size_t)0);
    TEST_REQUIRE_EQ(map.capacity, other.capacity);
    size_t differ = 0;
    for (size_t i = 0; i < map.capacity; i++) {
        const char *a = map.entries[i].key, *b = other.entries[i].key;
        if ((a == NULL) != (b == NULL) ||
            (a != NULL && !lc_string_equal(a, lc_string_length(a), b, lc_string_length(b)))) differ++;
    }
    TEST_ASSERT_EQ(differ, (size_t)0);
    ld_hashmap_destroy(&other);
    ld_hashmap_destroy(&map);
}

/* The keys of both maps that are in the same slot in each. */
static size_t keys_in_the_same_slot(const ld_hashmap *a, const ld_hashmap *b) {
    size_t same = 0;
    for (size_t i = 0; i < a->capacity && i < b->capacity; i++) {
        const char *x = a->entries[i].key, *y = b->entries[i].key;
        if (x != NULL && y != NULL && lc_string_equal(x, lc_string_length(x), y, lc_string_length(y))) same++;
    }
    return same;
}

/* Two maps given the same 1,000 keys place them differently, whether each
 * took its key from the kernel or two callers gave them two: for random
 * placements, about one key of the 1,000 shares its slot in the two
 * tables of 2,048. */
static void test_hashmap_two_maps_place_the_same_keys_differently(void) {
    uint8_t second_key[16];
    lc_bytes_copy(second_key, reference_key(), sizeof second_key);
    second_key[15] ^= 1;
    ld_hashmap maps[4] = {
        ld_hashmap_create(), ld_hashmap_create(),
        ld_hashmap_create_keyed(reference_key()), ld_hashmap_create_keyed(second_key),
    };
    char buf[16];
    for (uintptr_t i = 0; i < 1000; i++)
        for (size_t m = 0; m < 4; m++)
            TEST_REQUIRE_OK(ld_hashmap_set(&maps[m], numbered_key(buf, sizeof buf, "k", i), (void *)i));

    TEST_ASSERT(!same_bytes(maps[0].hash_key, maps[1].hash_key, 16));   /* once in 2^128 runs */
    for (size_t m = 0; m < 4; m += 2) {
        TEST_REQUIRE_EQ(maps[m].capacity, (size_t)2048);
        TEST_ASSERT(keys_in_the_same_slot(&maps[m], &maps[m + 1]) <= 1000 / 8);
    }
    for (size_t m = 0; m < 4; m++) ld_hashmap_destroy(&maps[m]);
}

/* ld_hashmap_destroy wipes the key, of either kind, and leaves the map as
 * ld_hashmap_create makes it: its next set takes a new key. */
static void test_hashmap_destroy_wipes_the_key(void) {
    ld_hashmap map = ld_hashmap_create_keyed(reference_key());
    TEST_REQUIRE_OK(ld_hashmap_set(&map, "a", (void *)1));
    ld_hashmap_destroy(&map);
    TEST_ASSERT(!map.keyed);
    TEST_ASSERT(all_zero(map.hash_key, sizeof map.hash_key));
    TEST_ASSERT_NULL(map.entries);
    TEST_ASSERT_EQ(map.capacity, (size_t)0);
    TEST_ASSERT_EQ(ld_hashmap_count(&map), (size_t)0);

    TEST_REQUIRE_OK(ld_hashmap_set(&map, "a", (void *)2));
    TEST_ASSERT(map.keyed);
    TEST_ASSERT(!same_bytes(map.hash_key, reference_key(), 16));
    uint8_t taken[16];
    lc_bytes_copy(taken, map.hash_key, sizeof taken);
    ld_hashmap_destroy(&map);
    TEST_ASSERT(!map.keyed);
    TEST_ASSERT(all_zero(map.hash_key, sizeof map.hash_key));

    TEST_REQUIRE_OK(ld_hashmap_set(&map, "a", (void *)3));
    TEST_ASSERT(!same_bytes(map.hash_key, taken, 16));   /* once in 2^128 runs */
    TEST_ASSERT(holds(&map, "a", (void *)3));
    ld_hashmap_destroy(&map);
}

/* ld_wipe zeroes exactly the bytes it is given, at any length and offset,
 * and takes NULL with length 0. */
static void test_wipe_zeroes_the_bytes_it_is_given(void) {
    uint8_t buf[64];
    for (size_t offset = 0; offset < 8; offset++) {
        for (size_t length = 0; length <= 40; length++) {
            lc_bytes_fill(buf, 0xa5, sizeof buf);
            ld_wipe(buf + offset, length);
            size_t wrong = 0;
            for (size_t i = 0; i < sizeof buf; i++) {
                bool inside = i >= offset && i < offset + length;
                wrong += buf[i] != (inside ? 0 : 0xa5);
            }
            TEST_ASSERT_EQ(wrong, (size_t)0);
        }
    }
    ld_wipe(NULL, 0);
}

/* --- Without getrandom: a filter that refuses it --- */

#define SECCOMP_RET_KILL_PROCESS 0x80000000u
#define SECCOMP_RET_ERRNO        0x00050000u
#define SECCOMP_RET_ALLOW        0x7fff0000u
#define BPF_LD_W_ABS             0x20    /* BPF_LD | BPF_W | BPF_ABS */
#define BPF_JEQ_K                0x15    /* BPF_JMP | BPF_JEQ | BPF_K */
#define BPF_RET_K                0x06    /* BPF_RET | BPF_K */
#if defined(__x86_64__)
#define AUDIT_ARCH_THIS 0xc000003eu      /* AUDIT_ARCH_X86_64 */
#elif defined(__aarch64__)
#define AUDIT_ARCH_THIS 0xc00000b7u      /* AUDIT_ARCH_AARCH64 */
#endif

typedef struct {
    uint16_t code;
    uint8_t  jt;
    uint8_t  jf;
    uint32_t k;
} bpf_insn;

typedef struct {
    uint16_t        length;
    const bpf_insn *filter;
} bpf_program;

static bool enter_filter(const bpf_insn *filter, uint16_t length) {
    bpf_program program = { length, filter };
    if (lc_kernel_prctl(PR_SET_NO_NEW_PRIVS, 1, 0, 0, 0) != 0) return false;
    return lc_kernel_prctl(PR_SET_SECCOMP, SECCOMP_MODE_FILTER, (uint64_t)(uintptr_t)&program, 0, 0) == 0;
}

/* Does a seccomp filter work here? A child installs one that allows every
 * call of this arch and kills the process on any other: qemu-user, which
 * refuses it or hands it to its own process, makes the child exit 1 or
 * die. */
static bool seccomp_works(void) {
    static const bpf_insn allow_all[] = {
        { BPF_LD_W_ABS, 0, 0, 4 },                        /* arch */
        { BPF_JEQ_K, 1, 0, AUDIT_ARCH_THIS },
        { BPF_RET_K, 0, 0, SECCOMP_RET_KILL_PROCESS },
        { BPF_RET_K, 0, 0, SECCOMP_RET_ALLOW },
    };
    lc_sysret pid = lc_kernel_fork();
    if (pid == 0) lc_kernel_exit(enter_filter(allow_all, 4) ? 0 : 1);
    int32_t status = 1;
    if (pid > 0) (void)lc_kernel_wait_for_child((int32_t)pid, &status, 0);
    return status == 0;
}

/* Under a filter that answers getrandom with EPERM, as a sandbox may, a
 * map of ld_hashmap_create cannot take its key: its set fails with that
 * error and leaves it with no key and no table, as it was. A map of
 * ld_hashmap_create_keyed makes no call for its key, and works. Each test
 * runs in a process of its own, so the filter ends with this one. */
static void test_hashmap_set_without_getrandom(void) {
    if (!seccomp_works()) TEST_SKIP("seccomp filters do not work here, as under qemu-user");
    const bpf_insn refuse_getrandom[] = {
        { BPF_LD_W_ABS, 0, 0, 4 },                        /* arch */
        { BPF_JEQ_K, 0, 2, AUDIT_ARCH_THIS },
        { BPF_LD_W_ABS, 0, 0, 0 },                        /* nr */
        { BPF_JEQ_K, 1, 0, SYS_getrandom },
        { BPF_RET_K, 0, 0, SECCOMP_RET_ALLOW },
        { BPF_RET_K, 0, 0, SECCOMP_RET_ERRNO | LC_ERR_PERM },
    };
    TEST_REQUIRE(enter_filter(refuse_getrandom, 6));

    ld_hashmap map = ld_hashmap_create();
    lc_result r = ld_hashmap_set(&map, "a", (void *)1);
    TEST_ASSERT_EQ(r.error, (int32_t)LC_ERR_PERM);
    TEST_ASSERT(!map.keyed);
    TEST_ASSERT(all_zero(map.hash_key, sizeof map.hash_key));
    TEST_ASSERT_NULL(map.entries);
    TEST_ASSERT_EQ(ld_hashmap_count(&map), (size_t)0);
    ld_hashmap_destroy(&map);

    ld_hashmap keyed = ld_hashmap_create_keyed(reference_key());
    char buf[16];
    for (uintptr_t i = 0; i < 100; i++)
        TEST_REQUIRE_OK(ld_hashmap_set(&keyed, numbered_key(buf, sizeof buf, "k", i), (void *)(i + 1)));
    TEST_ASSERT_EQ(ld_hashmap_count(&keyed), (size_t)100);
    TEST_ASSERT(holds(&keyed, numbered_key(buf, sizeof buf, "k", 42), (void *)43));
    ld_hashmap_destroy(&keyed);
}

/* --- Checked arithmetic --- */

/* A table whose doubled size in slots, or in bytes, does not fit in a
 * size_t is not grown: ld_hashmap_grown_size, which sizes each table a
 * set allocates, says false and writes nothing, and a set fails with
 * LC_ERR_NOMEM. No table in memory has such a capacity, and a set reads
 * its map's table, for the key, before it would grow it, so the sizes are
 * checked here rather than through a map made by hand. An entry is 32
 * bytes, and the map 120, as <lightdata/hashmap.h> says. */
static void test_hashmap_growth_that_does_not_fit_fails(void) {
    TEST_ASSERT_EQ(sizeof(ld_hashmap_entry), (size_t)32);
    TEST_ASSERT_EQ(sizeof(ld_hashmap), (size_t)120);
    const size_t too_large[] = {
        ((size_t)1 << 59),          /* 2^60 slots fit, 2^60 * 32 bytes do not */
        ((size_t)1 << 63),          /* 2^64 slots do not */
        SIZE_MAX / 2 + 1,
    };
    for (size_t c = 0; c < sizeof too_large / sizeof too_large[0]; c++) {
        size_t slots = 7, bytes = 7;
        TEST_ASSERT(!ld_hashmap_grown_size(too_large[c], &slots, &bytes));
        TEST_ASSERT_EQ(slots, (size_t)7);
        TEST_ASSERT_EQ(bytes, (size_t)7);
    }
    const struct { size_t capacity, slots, bytes; } fits[] = {
        { 0, 16, 16 * 32 },                                   /* the first table */
        { 16, 32, 32 * 32 },
        { (size_t)1 << 20, (size_t)1 << 21, (size_t)1 << 26 },
        { (size_t)1 << 57, (size_t)1 << 58, (size_t)1 << 63 }, /* the largest that fits */
    };
    for (size_t c = 0; c < sizeof fits / sizeof fits[0]; c++) {
        size_t slots = 0, bytes = 0;
        TEST_ASSERT(ld_hashmap_grown_size(fits[c].capacity, &slots, &bytes));
        TEST_ASSERT_EQ(slots, fits[c].slots);
        TEST_ASSERT_EQ(bytes, fits[c].bytes);
    }
}

/* --- A key the map holds, and NULL values --- */

/* find and remove tell a key held with a NULL value from a key the map
 * does not hold, by what they return, as contains does; each writes NULL
 * to its value for a key the map does not hold, in a map with a table or
 * none. */
static void test_hashmap_find_and_remove_tell_a_null_value_from_a_missing_key(void) {
    ld_hashmap map = ld_hashmap_create_keyed(reference_key());
    void *value = (void *)1;
    TEST_ASSERT(!ld_hashmap_find(&map, "null", &value));      /* no table yet */
    TEST_ASSERT_NULL(value);
    TEST_REQUIRE_OK(ld_hashmap_set(&map, "null", NULL));
    TEST_REQUIRE_OK(ld_hashmap_set(&map, "one", (void *)1));

    value = (void *)7;
    TEST_ASSERT(ld_hashmap_find(&map, "null", &value));
    TEST_ASSERT_NULL(value);
    TEST_ASSERT(ld_hashmap_find(&map, "one", &value));
    TEST_ASSERT_EQ((uintptr_t)value, (uintptr_t)1);
    value = (void *)7;
    TEST_ASSERT(!ld_hashmap_find(&map, "missing", &value));
    TEST_ASSERT_NULL(value);
    TEST_ASSERT(ld_hashmap_contains(&map, "null"));
    TEST_ASSERT(!ld_hashmap_contains(&map, "missing"));

    value = (void *)7;
    TEST_ASSERT(ld_hashmap_remove(&map, "null", &value));
    TEST_ASSERT_NULL(value);
    TEST_ASSERT_EQ(ld_hashmap_count(&map), (size_t)1);
    value = (void *)7;
    TEST_ASSERT(!ld_hashmap_remove(&map, "null", &value));
    TEST_ASSERT_NULL(value);
    TEST_ASSERT(!ld_hashmap_remove(&map, "missing", NULL));
    TEST_ASSERT(ld_hashmap_remove(&map, "one", NULL));       /* a value not wanted */
    TEST_ASSERT_EQ(ld_hashmap_count(&map), (size_t)0);
    TEST_ASSERT(!ld_hashmap_find(&map, "one", &value));
    ld_hashmap_destroy(&map);
}

/* A set of a key the map holds replaces the value in the key's slot, and
 * nothing else: the same table, every entry in its slot with the same copy
 * of its key, the same count and the same generation, at a load where a
 * set of a new key grows the table, which the next new key does. */
#define OVERWRITE_KEYS 96      /* 3/4 of a table of 128 slots */

static size_t entries_out_of_order(const ld_hashmap *map);

static void test_hashmap_set_of_a_key_held_replaces_only_its_value(void) {
    static char *copies[128];
    ld_hashmap map = ld_hashmap_create_keyed(reference_key());
    char buf[16];
    for (uintptr_t n = 0; n < OVERWRITE_KEYS; n++)
        TEST_REQUIRE_OK(ld_hashmap_set(&map, numbered_key(buf, sizeof buf, "o", n), (void *)(n + 1)));
    TEST_REQUIRE_EQ(map.capacity, (size_t)128);
    ld_hashmap_entry *entries = map.entries;
    uint64_t generation = map.generation;
    for (size_t i = 0; i < 128; i++) copies[i] = map.entries[i].key;

    for (uintptr_t round = 1; round <= 2; round++) {
        for (uintptr_t n = 0; n < OVERWRITE_KEYS; n++) {
            void *value = round == 1 ? NULL : (void *)(n + 1000);
            TEST_ASSERT_OK(ld_hashmap_set(&map, numbered_key(buf, sizeof buf, "o", n), value));
        }
        TEST_ASSERT(map.entries == entries);
        TEST_ASSERT_EQ(map.capacity, (size_t)128);
        TEST_ASSERT_EQ(ld_hashmap_count(&map), (size_t)OVERWRITE_KEYS);
        TEST_ASSERT_EQ(map.generation, generation);
        size_t moved = 0;
        for (size_t i = 0; i < 128; i++) moved += map.entries[i].key != copies[i];
        TEST_ASSERT_EQ(moved, (size_t)0);
        size_t right = 0;
        for (uintptr_t n = 0; n < OVERWRITE_KEYS; n++) {
            void *value = (void *)7;
            bool found = ld_hashmap_find(&map, numbered_key(buf, sizeof buf, "o", n), &value);
            right += found && value == (round == 1 ? NULL : (void *)(n + 1000));
        }
        TEST_ASSERT_EQ(right, (size_t)OVERWRITE_KEYS);
    }
    TEST_ASSERT_OK(ld_hashmap_set(&map, "a new key", NULL));
    TEST_ASSERT_EQ(map.capacity, (size_t)256);
    TEST_ASSERT(map.generation != generation);
    TEST_ASSERT_EQ(entries_out_of_order(&map), (size_t)0);
    ld_hashmap_destroy(&map);
}

/* Keys that are prefixes of one another, the empty one among them, are
 * different keys, each with its length in its entry. And a probe takes an
 * entry's length from the entry, not from its key's bytes: with the
 * entry's copy of "abc" swapped for bytes that begin "abc" and run on
 * past it, "abc" is found still, by its hash, its length and its first 3
 * bytes. */
static void test_hashmap_a_probe_compares_the_entry_length(void) {
    static const char *const keys[] = { "", "a", "ab", "abc", "abcd", "abcde" };
    ld_hashmap map = ld_hashmap_create_keyed(reference_key());
    for (uintptr_t k = 0; k < 6; k++) TEST_REQUIRE_OK(ld_hashmap_set(&map, keys[k], (void *)(k + 1)));
    TEST_ASSERT_EQ(ld_hashmap_count(&map), (size_t)6);
    TEST_ASSERT_EQ(entries_not_placed_by_their_hash(&map), (size_t)0);
    for (uintptr_t k = 0; k < 6; k++) TEST_ASSERT(holds(&map, keys[k], (void *)(k + 1)));

    size_t slot = SIZE_MAX;
    for (size_t i = 0; i < map.capacity; i++) {
        const char *key = map.entries[i].key;
        if (key != NULL && lc_string_equal(key, lc_string_length(key), "abc", 3)) slot = i;
    }
    TEST_REQUIRE(slot != SIZE_MAX);
    TEST_REQUIRE_EQ(map.entries[slot].length, (size_t)3);
    static char longer[] = "abcXYZ";
    char *copy = map.entries[slot].key;
    map.entries[slot].key = longer;
    TEST_ASSERT(holds(&map, "abc", (void *)4));
    TEST_ASSERT(!ld_hashmap_contains(&map, "abcXYZ"));
    map.entries[slot].key = copy;
    ld_hashmap_destroy(&map);
}

/* --- What a key per map buys, in probes --- */

/* A build with LD_PARANOID checks a map as each set returns, in time in
 * proportion to its table, so that 2^16 keys would take minutes there:
 * it sets 2^11 keys, which end in a table of 4,096 slots, where 2^16 end
 * in one of 131,072.
 *
 * The probes of two maps of random keys differ by chance, and with fewer
 * keys by more: the ratio of the colliding keys' probes to the random
 * keys', under the kernel's key, had a mean of 1.00 and a standard
 * deviation of 0.093 in 300 runs with 2^11 keys (2026-12-16), so that a
 * margin of a quarter failed one run in a hundred. With 2^11 keys the
 * margin is a half: 5.4 deviations.
 * Keys that all fell in one slot would take some 2 million probes, where
 * these take about 7,000. */
#ifdef LD_PARANOID
#define FNV_KEYS     2048
#define FNV_SLOTS    4096
#define FNV_MARGIN   2         /* within a half */
#else
#define FNV_KEYS     65536
#define FNV_SLOTS    131072
#define FNV_MARGIN   4         /* within a quarter */
#endif
#define FNV_LOW_BITS 12        /* the home slot is the same in tables of up to 4,096 slots */
#define FNV_DIGITS   6         /* a key found: "u" and 6 digits */
#define RANDOM_HEX   14        /* a random key: "r" and 14 hex digits */
#define FNV_KEY_SIZE 16        /* the longer, with its NUL */

static char fnv_keys[FNV_KEYS][FNV_KEY_SIZE];
static char random_keys[FNV_KEYS][FNV_KEY_SIZE];

/* FNV-1a, 32 bits, as src/containers.c hashed keys before each map had a
 * key of its own. */
#define FNV1A_BASIS 2166136261u
static uint32_t fnv1a_byte(uint32_t hash, char byte) {
    return (hash ^ (uint8_t)byte) * 16777619u;
}

static const char digit_chars[64] = "0123456789ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz-_";

/* Fill fnv_keys with keys "u" and 6 digits whose FNV-1a hashes have their
 * low FNV_LOW_BITS bits 0: every key in turn, counting in base 64, with
 * the hash of each prefix kept, so a key costs one step of the hash. Some
 * 2^12 keys are tried for each one found. False when they ran out. */
static bool find_fnv_keys(void) {
    const uint32_t mask = ((uint32_t)1 << FNV_LOW_BITS) - 1;
    uint8_t digit[FNV_DIGITS] = {0};
    uint32_t prefix[FNV_DIGITS];   /* prefix[i]: the hash of "u" and the digits before i */
    prefix[0] = fnv1a_byte(FNV1A_BASIS, 'u');
    for (int i = 1; i < FNV_DIGITS; i++) prefix[i] = fnv1a_byte(prefix[i - 1], digit_chars[0]);

    size_t count = 0;
    while (count < FNV_KEYS) {
        for (int last = 0; last < 64 && count < FNV_KEYS; last++) {
            if ((fnv1a_byte(prefix[FNV_DIGITS - 1], digit_chars[last]) & mask) != 0) continue;
            char *key = fnv_keys[count++];
            key[0] = 'u';
            for (int i = 0; i < FNV_DIGITS - 1; i++) key[1 + i] = digit_chars[digit[i]];
            key[FNV_DIGITS] = digit_chars[last];
            key[FNV_DIGITS + 1] = '\0';
        }
        int i = FNV_DIGITS - 2;
        while (i >= 0 && ++digit[i] == 64) digit[i--] = 0;
        if (i < 0) return false;
        for (int j = i; j < FNV_DIGITS - 1; j++) prefix[j + 1] = fnv1a_byte(prefix[j], digit_chars[digit[j]]);
    }
    return true;
}

/* Fill random_keys with "r" and 14 random hex digits each: 56 bits, so two
 * of the 65,536 are the same once in some 10^7 runs, which then fails the
 * count of insert_probes. */
static bool make_random_keys(void) {
    for (size_t n = 0; n < FNV_KEYS; n++) {
        char *key = random_keys[n];
        key[0] = 'r';
        if (lc_is_err(lc_random_hex(key + 1, RANDOM_HEX))) return false;
        key[1 + RANDOM_HEX] = '\0';
    }
    return true;
}

/* The probes of setting keys[0..FNV_KEYS) in map, in order, or 0 when a
 * set failed, or the map does not hold them all after. */
static size_t insert_probes(ld_hashmap *map, char (*keys)[FNV_KEY_SIZE]) {
    probe_meter m = {0, 0};
    for (size_t i = 0; i < FNV_KEYS; i++)
        if (!metered_set(map, &m, keys[i], NULL)) return 0;
    return ld_hashmap_count(map) == FNV_KEYS ? meter_total(map, &m) : 0;
}

/* 2^16 keys chosen to share their home slots under FNV-1a insert as fast
 * as 2^16 random keys, within a quarter, in a map of either kind: about
 * 3.3 probes each. Under FNV-1a they would share their home slot in every
 * table up to 4,096 slots, and fall in 32 slots of the 131,072 the map
 * ends with. With LD_PARANOID, 2^11 keys of each, which would all fall in
 * one slot of the 4,096 the map ends with, within a half (FNV_MARGIN).
 * Neither comes near the probe bound: no rekey, and none skipped. */
static void test_hashmap_keys_colliding_under_fnv1a_insert_as_fast_as_random_keys(void) {
    TEST_REQUIRE(find_fnv_keys());
    TEST_REQUIRE(make_random_keys());
    for (int kind = 0; kind < 2; kind++) {
        ld_hashmap colliding_map = kind == 0 ? ld_hashmap_create() : ld_hashmap_create_keyed(reference_key());
        ld_hashmap random_map = ld_hashmap_create();
        size_t colliding = insert_probes(&colliding_map, fnv_keys);
        size_t random = insert_probes(&random_map, random_keys);
        TEST_REQUIRE(colliding != 0 && random != 0);
        TEST_ASSERT_EQ(colliding_map.capacity, (size_t)FNV_SLOTS);
        if (FNV_MARGIN * colliding > (FNV_MARGIN + 1) * random) {
            print_probes(kind == 0 ? "keys of FNV-1a's home slots, kernel's key" : "keys of FNV-1a's home slots, caller's key",
                         colliding, FNV_KEYS);
            print_probes("random keys", random, FNV_KEYS);
        }
        TEST_ASSERT(FNV_MARGIN * colliding <= (FNV_MARGIN + 1) * random);
        TEST_ASSERT_EQ(rekeys_and_skips(&colliding_map) + rekeys_and_skips(&random_map), (size_t)0);
        ld_hashmap_destroy(&random_map);
        ld_hashmap_destroy(&colliding_map);
    }
}

/* --- Copying a map by iterating it --- */

/* 0.61 of the slots they end in. With LD_PARANOID, which checks a map as
 * each set returns, in time in proportion to its table, fewer keys, at
 * the same load, as 80,000 would take minutes there; and fewer for the
 * copy between two maps of one key, which piles up all the same. */
#ifdef LD_PARANOID
#define COPY_KEYS       5000
#define COPY_SLOTS      8192
#define PILE_KEYS       5000
#define PILE_SLOTS      8192
#else
#define COPY_KEYS       80000
#define COPY_SLOTS      131072
#define PILE_KEYS       20000
#define PILE_SLOTS      32768
#endif

typedef struct {
    ld_hashmap *map;
    probe_meter meter;
    bool        failed;
} map_copy;

static bool copy_one(const char *key, void *value, void *user_data) {
    map_copy *c = user_data;
    if (!metered_set(c->map, &c->meter, key, value)) {
        c->failed = true;
        return false;
    }
    return true;
}

/* Set keys "c000000" up to n in first, in that order, which its key makes
 * a random order of its slots, then copy first into second by iterating
 * it; give the probes of each, or false when a set failed. */
static bool copy_probes(ld_hashmap *first, ld_hashmap *second, uintptr_t n,
                        size_t *random_order, size_t *copied) {
    probe_meter m = {0, 0};
    char buf[16];
    for (uintptr_t i = 0; i < n; i++)
        if (!metered_set(first, &m, numbered_key(buf, sizeof buf, "c", i), (void *)(i + 1))) return false;
    *random_order = meter_total(first, &m);
    map_copy c = { second, {0, 0}, false };
    ld_hashmap_iterate(first, copy_one, &c);
    *copied = meter_total(second, &c.meter);
    return !c.failed && ld_hashmap_count(first) == n && ld_hashmap_count(second) == n;
}

/* Copying a map of 80,000 keys into another by iterating it takes no more
 * than twice the probes of inserting them in random order: about 3.3 an
 * insert, each way; and neither map comes near the probe bound. */
static void test_hashmap_copy_by_iterating_costs_what_random_order_does(void) {
    ld_hashmap first = ld_hashmap_create(), second = ld_hashmap_create();
    size_t random_order = 0, copied = 0;
    TEST_REQUIRE(copy_probes(&first, &second, COPY_KEYS, &random_order, &copied));
    TEST_ASSERT_EQ(first.capacity, (size_t)COPY_SLOTS);
    if (copied > 2 * random_order) {
        print_probes("the first map, in random order", random_order, COPY_KEYS);
        print_probes("its copy, by iterating it", copied, COPY_KEYS);
    }
    TEST_ASSERT(copied <= 2 * random_order);
    TEST_ASSERT_EQ(rekeys_and_skips(&first) + rekeys_and_skips(&second), (size_t)0);
    char buf[16];
    size_t right = 0;
    for (uintptr_t i = 0; i < COPY_KEYS; i++)
        right += holds(&second, numbered_key(buf, sizeof buf, "c", i), (void *)(i + 1));
    TEST_ASSERT_EQ(right, (size_t)COPY_KEYS);
    ld_hashmap_destroy(&second);
    ld_hashmap_destroy(&first);
}

/* Why ld_hashmap_create_keyed asks for a key per map, and a check that the
 * meter above sees what it measures: two maps given the same key place
 * keys alike, and a copy from one to the other piles up, here at 20,000
 * keys, or 5,000 with LD_PARANOID, at a load of 0.61, far past twice the
 * probes of random order. The pile passes the probe bound, in one table
 * or more as the copy fills them, which a map of the caller's key only
 * counts, as a rekey skipped: it never replaces the caller's key. */
static void test_hashmap_copy_between_maps_of_one_key_piles_up(void) {
    ld_hashmap first = ld_hashmap_create_keyed(reference_key());
    ld_hashmap second = ld_hashmap_create_keyed(reference_key());
    size_t random_order = 0, copied = 0;
    TEST_REQUIRE(copy_probes(&first, &second, PILE_KEYS, &random_order, &copied));
    TEST_ASSERT_EQ(first.capacity, (size_t)PILE_SLOTS);
    if (copied <= 10 * random_order) {
        print_probes("the first map, in random order", random_order, PILE_KEYS);
        print_probes("its copy into a map of the same key", copied, PILE_KEYS);
    }
    TEST_ASSERT(copied > 10 * random_order);
    size_t skipped;
    TEST_ASSERT_EQ(ld_hashmap_rekeys(&first, &skipped) + skipped, (size_t)0);
    TEST_ASSERT_EQ(ld_hashmap_rekeys(&second, &skipped), (size_t)0);
    TEST_ASSERT(skipped >= 1);
    ld_hashmap_destroy(&second);
    ld_hashmap_destroy(&first);
}

/* ===== Passes =====
 *
 * ld_hashmap_iterate, ld_hashmap_remove_if and ld_hashmap_clear are
 * passes over the map, as <lightdata/hashmap.h> says: inside one, the
 * caller's function may read the map, and it may make two changes: give
 * a key the map holds a new value, in any pass but ld_hashmap_clear's,
 * and, in ld_hashmap_iterate's function, remove the key it was given. These
 * check what each pass gives and leaves, that the map keeps its order
 * through the removals and the new values, and that each other change
 * stops the program, by an lc_panic that names the call.
 * tests/regress/DS-hashmap-iter-remove.c and DS-hashmap-iter-mutate.c
 * check the rest.
 */

#define PASS_KEYS 1000

/* Entries further from their home slot than one past the entry before
 * them, which Robin Hood's order and a probe's early stop forbid,
 * and entries not placed by their hash. */
static size_t entries_out_of_order(const ld_hashmap *map) {
    size_t wrong = entries_not_placed_by_their_hash(map), mask = map->capacity - 1;
    for (size_t i = 0; i < map->capacity; i++) {
        size_t b = (i - 1) & mask;
        if (map->entries[i].key == NULL) continue;
        size_t distance = entry_distance(map, i);
        if (distance > 0 && (map->entries[b].key == NULL || entry_distance(map, b) + 1 < distance))
            wrong++;
    }
    return wrong;
}

/* A map of ld_hashmap_create_keyed of the keys "p000000" up to count,
 * "p<n>" with the value n + 1. */
static bool make_pass_map(ld_hashmap *map, uintptr_t count) {
    *map = ld_hashmap_create_keyed(reference_key());
    char buf[16];
    for (uintptr_t n = 0; n < count; n++)
        if (lc_is_err(ld_hashmap_set(map, numbered_key(buf, sizeof buf, "p", n), (void *)(n + 1)))) return false;
    return ld_hashmap_count(map) == count;
}

/* The number of the key "p<n>", n, or PASS_KEYS for any other key. */
static size_t pass_key_number(const char *key) {
    if (key[0] != 'p' || lc_string_length(key) != 7) return PASS_KEYS;
    size_t n = 0;
    for (size_t i = 1; i < 7; i++) {
        if (key[i] < '0' || key[i] > '9') return PASS_KEYS;
        n = n * 10 + (size_t)(key[i] - '0');
    }
    return n < PASS_KEYS ? n : PASS_KEYS;
}

/* What a pass gave: the times it gave each key, and anything wrong. */
typedef struct {
    ld_hashmap *map;
    uint32_t    given[PASS_KEYS + 1];  /* the last: keys of no number */
    size_t      calls;
    size_t      wrong;                 /* a value not its key's, or a wrong read */
    size_t      remove_every;          /* remove key n when n % remove_every == 0; 0: none */
    size_t      stop_after;            /* stop after this many calls; 0: never */
} pass_record;

static void pass_record_start(pass_record *r, ld_hashmap *map, size_t remove_every) {
    r->map = map;
    for (size_t n = 0; n <= PASS_KEYS; n++) r->given[n] = 0;
    r->calls = r->wrong = r->stop_after = 0;
    r->remove_every = remove_every;
}

/* The keys given once, of those numbered below count. */
static size_t given_once(const pass_record *r, size_t count) {
    size_t once = 0;
    for (size_t n = 0; n < count; n++) once += r->given[n] == 1;
    return once;
}

/* ld_hashmap_iterate's function: record the key, read the map, and remove
 * the key when the record says so, by the map's own copy, then again,
 * which finds nothing. */
static bool record_and_remove(const char *key, void *value, void *user_data) {
    pass_record *r = user_data;
    size_t n = pass_key_number(key);
    r->given[n]++;
    r->calls++;
    if (value != (void *)(uintptr_t)(n + 1)) r->wrong++;
    if (!holds(r->map, key, value) || !ld_hashmap_contains(r->map, key)) r->wrong++;
    if (r->remove_every != 0 && n % r->remove_every == 0) {
        char copy[16];
        lc_bytes_copy(copy, key, lc_string_length(key) + 1);
        size_t before = ld_hashmap_count(r->map);
        void *removed = NULL;
        if (!ld_hashmap_remove(r->map, key, &removed) || removed != value) r->wrong++;
        if (ld_hashmap_remove(r->map, copy, &removed) || removed != NULL) r->wrong++;   /* gone: no change */
        if (ld_hashmap_count(r->map) != before - 1) r->wrong++;
    }
    return r->stop_after == 0 || r->calls < r->stop_after;
}

/* A pass over a map with no table, and over one whose table is empty,
 * calls nothing, and leaves no pass going on. */
static void test_hashmap_iterate_over_an_empty_map_calls_nothing(void) {
    static pass_record r;
    ld_hashmap map = ld_hashmap_create();
    pass_record_start(&r, &map, 0);
    ld_hashmap_iterate(&map, record_and_remove, &r);
    TEST_ASSERT_EQ(r.calls, (size_t)0);
    TEST_REQUIRE(make_pass_map(&map, 10));
    pass_record_start(&r, &map, 1);
    ld_hashmap_iterate(&map, record_and_remove, &r);
    TEST_ASSERT_EQ(r.calls, (size_t)10);
    TEST_ASSERT_EQ(ld_hashmap_count(&map), (size_t)0);
    pass_record_start(&r, &map, 0);
    ld_hashmap_iterate(&map, record_and_remove, &r);
    TEST_ASSERT_EQ(r.calls, (size_t)0);
    TEST_ASSERT_EQ(map.passes, (size_t)0);
    TEST_ASSERT_EQ(map.pass_slot, SIZE_MAX);
    ld_hashmap_destroy(&map);
}

/* A pass whose function removes every key, every other one, every third
 * or none gives each of 1,000 keys once, and leaves the others, in their
 * order, with no pass going on: the next set may grow the table. */
static void test_hashmap_iterate_removing_the_key_given_gives_every_key_once(void) {
    static pass_record r;
    for (size_t every = 0; every <= 3; every++) {
        ld_hashmap map;
        TEST_REQUIRE(make_pass_map(&map, PASS_KEYS));
        size_t capacity = map.capacity, removed = 0;
        if (every != 0)
            for (size_t n = 0; n < PASS_KEYS; n++) removed += n % every == 0;
        pass_record_start(&r, &map, every);
        ld_hashmap_iterate(&map, record_and_remove, &r);
        TEST_ASSERT_EQ(given_once(&r, PASS_KEYS), (size_t)PASS_KEYS);
        TEST_ASSERT_EQ(r.given[PASS_KEYS], (uint32_t)0);
        TEST_ASSERT_EQ(r.wrong, (size_t)0);
        TEST_ASSERT_EQ(ld_hashmap_count(&map), (size_t)(PASS_KEYS - removed));
        TEST_ASSERT_EQ(map.capacity, capacity);
        TEST_ASSERT_EQ(entries_out_of_order(&map), (size_t)0);
        TEST_ASSERT_EQ(map.passes, (size_t)0);
        char buf[16];
        size_t right = 0;
        for (uintptr_t n = 0; n < PASS_KEYS; n++) {
            const char *key = numbered_key(buf, sizeof buf, "p", n);
            bool kept = every == 0 || n % every != 0;
            right += kept ? holds(&map, key, (void *)(n + 1)) : lacks(&map, key);
        }
        TEST_ASSERT_EQ(right, (size_t)PASS_KEYS);
        for (uintptr_t n = PASS_KEYS; n < 4 * PASS_KEYS; n++)
            TEST_REQUIRE_OK(ld_hashmap_set(&map, numbered_key(buf, sizeof buf, "p", n), (void *)(n + 1)));
        TEST_ASSERT(map.capacity > capacity);
        ld_hashmap_destroy(&map);
    }
}

/* A function that removes the key it was given and stops the pass leaves
 * no pass going on, and the next pass gives the others once. */
static void test_hashmap_iterate_stopped_after_a_removal_ends_its_pass(void) {
    static pass_record r;
    ld_hashmap map;
    TEST_REQUIRE(make_pass_map(&map, 100));
    pass_record_start(&r, &map, 1);
    r.stop_after = 10;
    ld_hashmap_iterate(&map, record_and_remove, &r);
    TEST_ASSERT_EQ(r.calls, (size_t)10);
    TEST_ASSERT_EQ(ld_hashmap_count(&map), (size_t)90);
    TEST_ASSERT_EQ(map.passes, (size_t)0);
    TEST_ASSERT_EQ(map.pass_slot, SIZE_MAX);
    TEST_ASSERT_OK(ld_hashmap_set(&map, "after", NULL));
    void *removed = (void *)1;
    TEST_ASSERT(ld_hashmap_remove(&map, "after", &removed));
    TEST_ASSERT_NULL(removed);
    pass_record_start(&r, &map, 0);
    ld_hashmap_iterate(&map, record_and_remove, &r);
    TEST_ASSERT_EQ(r.calls, (size_t)90);
    TEST_ASSERT_EQ(given_once(&r, 100), (size_t)90);
    ld_hashmap_destroy(&map);
}

/* A pass inside another, over the same map, gives every entry, and the
 * outer one goes on as before. */
typedef struct {
    ld_hashmap *map;
    size_t outer, inner, wrong;
} nested_passes;

static bool count_inner(const char *key, void *value, void *user_data) {
    nested_passes *n = user_data;
    if (!holds(n->map, key, value)) n->wrong++;
    n->inner++;
    return true;
}

static bool count_outer_and_pass_again(const char *key, void *value, void *user_data) {
    nested_passes *n = user_data;
    (void)key, (void)value;
    n->outer++;
    size_t before = n->inner;
    ld_hashmap_iterate(n->map, count_inner, n);
    if (n->inner - before != ld_hashmap_count(n->map)) n->wrong++;
    return true;
}

static void test_hashmap_iterate_inside_a_pass_gives_every_entry(void) {
    ld_hashmap map;
    TEST_REQUIRE(make_pass_map(&map, 50));
    nested_passes n = { &map, 0, 0, 0 };
    ld_hashmap_iterate(&map, count_outer_and_pass_again, &n);
    TEST_ASSERT_EQ(n.outer, (size_t)50);
    TEST_ASSERT_EQ(n.inner, (size_t)(50 * 50));
    TEST_ASSERT_EQ(n.wrong, (size_t)0);
    TEST_ASSERT_EQ(map.passes, (size_t)0);
    TEST_ASSERT_EQ(map.pass_slot, SIZE_MAX);
    ld_hashmap_destroy(&map);
}

/* --- New values inside a pass --- */

/* What a pass whose function sets new values must give: each key once,
 * with the value it holds when the pass reaches it, which value[n] keeps
 * for the key "p<n>". */
#define NEW_VALUE_KEYS 200

typedef struct {
    ld_hashmap *map;
    void       *value[NEW_VALUE_KEYS];
    bool        held[NEW_VALUE_KEYS];
    uint32_t    given[2][NEW_VALUE_KEYS + 1];   /* by the depth of the pass; the last: keys of no number */
    size_t      calls, wrong, depth;
    uintptr_t   next;                           /* the next new value */
} new_values;

static void new_values_start(new_values *v, ld_hashmap *map) {
    v->map = map;
    for (size_t n = 0; n < NEW_VALUE_KEYS; n++) {
        v->value[n] = (void *)(n + 1);
        v->held[n] = true;
    }
    v->next = 100000;
    v->wrong = 0;
}

static void new_values_pass(new_values *v) {
    for (size_t d = 0; d < 2; d++)
        for (size_t n = 0; n <= NEW_VALUE_KEYS; n++) v->given[d][n] = 0;
    v->calls = v->depth = 0;
}

/* The keys given once by the pass of depth d. */
static size_t new_values_once(const new_values *v, size_t d) {
    size_t once = 0;
    for (size_t n = 0; n < NEW_VALUE_KEYS; n++) once += v->given[d][n] == 1;
    return once + (v->given[d][NEW_VALUE_KEYS] != 0 ? NEW_VALUE_KEYS : 0);
}

/* Set the key "p<n>", which the map holds, to a new value, every fifth one
 * NULL, as the record says, and check that the map holds it. */
static void set_new_value(new_values *v, size_t n) {
    if (!v->held[n]) return;
    char buf[16];
    void *value = v->next % 5 == 0 ? NULL : (void *)v->next;
    v->next++;
    if (lc_is_err(ld_hashmap_set(v->map, numbered_key(buf, sizeof buf, "p", n), value))) v->wrong++;
    v->value[n] = value;
    void *found = (void *)7;
    if (!ld_hashmap_find(v->map, buf, &found) || found != value) v->wrong++;
}

/* Check a key a pass gave against the record, and count it. The key's
 * number, or NEW_VALUE_KEYS for a key of no number. */
static size_t new_values_given(new_values *v, const char *key, void *value) {
    size_t n = pass_key_number(key);
    if (n >= NEW_VALUE_KEYS) n = NEW_VALUE_KEYS;
    v->given[v->depth][n]++;
    v->calls++;
    if (n == NEW_VALUE_KEYS || !v->held[n] || value != v->value[n]) v->wrong++;
    return n;
}

/* ld_hashmap_iterate's function: set new values for the key given and for
 * another, which the pass has given or has still to give. At its first
 * call it makes a pass inside its own, with itself, which sets new values
 * too and must give every key once. */
static bool set_values_in_iterate(const char *key, void *value, void *user_data) {
    new_values *v = user_data;
    size_t n = new_values_given(v, key, value);
    if (n == NEW_VALUE_KEYS) return true;
    set_new_value(v, n);
    set_new_value(v, (n * 7 + 3) % NEW_VALUE_KEYS);
    if (v->depth == 0 && v->calls == 1) {
        v->depth = 1;
        ld_hashmap_iterate(v->map, set_values_in_iterate, v);
        if (new_values_once(v, 1) != NEW_VALUE_KEYS) v->wrong++;
        v->depth = 0;
    }
    return true;
}

/* remove_if's predicate: set new values for the key given and for another
 * the map holds, and say to remove the keys of even number, the new value
 * with them. */
static bool set_values_in_remove_if(const char *key, void *value, void *context) {
    new_values *v = context;
    size_t n = new_values_given(v, key, value);
    if (n == NEW_VALUE_KEYS) return false;
    set_new_value(v, n);
    set_new_value(v, (n * 7 + 3) % NEW_VALUE_KEYS);
    if (n % 2 != 0) return false;
    v->held[n] = false;
    return true;
}

/* A new value for a key the map holds is no change the passes of
 * ld_hashmap_iterate, of a pass inside it, and of ld_hashmap_remove_if
 * forbid: each pass gives each key once, with the value it holds when the
 * pass reaches it, and the table, its order and the generation are as
 * they were. ld_hashmap_clear's pass forbids it:
 * tests/regress/DS-hashmap-iter-mutate.c checks that it stops the
 * program. */
static void test_hashmap_a_new_value_inside_a_pass_goes_ahead(void) {
    static new_values v;
    ld_hashmap map;
    TEST_REQUIRE(make_pass_map(&map, NEW_VALUE_KEYS));
    ld_hashmap_entry *entries = map.entries;
    uint64_t generation = map.generation;
    char buf[16];

    new_values_start(&v, &map);
    new_values_pass(&v);
    ld_hashmap_iterate(&map, set_values_in_iterate, &v);
    TEST_ASSERT_EQ(new_values_once(&v, 0), (size_t)NEW_VALUE_KEYS);
    TEST_ASSERT_EQ(v.wrong, (size_t)0);
    TEST_ASSERT(map.entries == entries);
    TEST_ASSERT_EQ(map.generation, generation);
    TEST_ASSERT_EQ(ld_hashmap_count(&map), (size_t)NEW_VALUE_KEYS);
    TEST_ASSERT_EQ(entries_out_of_order(&map), (size_t)0);
    TEST_ASSERT_EQ(map.passes, (size_t)0);
    TEST_ASSERT_EQ(map.pass_slot, SIZE_MAX);
    size_t right = 0;
    for (size_t n = 0; n < NEW_VALUE_KEYS; n++)
        right += holds(&map, numbered_key(buf, sizeof buf, "p", n), v.value[n]);
    TEST_ASSERT_EQ(right, (size_t)NEW_VALUE_KEYS);

    new_values_pass(&v);
    TEST_ASSERT_EQ(ld_hashmap_remove_if(&map, set_values_in_remove_if, &v), (size_t)(NEW_VALUE_KEYS / 2));
    TEST_ASSERT_EQ(new_values_once(&v, 0), (size_t)NEW_VALUE_KEYS);
    TEST_ASSERT_EQ(v.wrong, (size_t)0);
    TEST_ASSERT(map.entries == entries);
    TEST_ASSERT_EQ(ld_hashmap_count(&map), (size_t)(NEW_VALUE_KEYS / 2));
    TEST_ASSERT_EQ(entries_out_of_order(&map), (size_t)0);
    right = 0;
    for (size_t n = 0; n < NEW_VALUE_KEYS; n++) {
        void *value = (void *)7;
        bool found = ld_hashmap_find(&map, numbered_key(buf, sizeof buf, "p", n), &value);
        right += v.held[n] ? found && value == v.value[n] : !found && value == NULL;
    }
    TEST_ASSERT_EQ(right, (size_t)NEW_VALUE_KEYS);
    TEST_ASSERT_EQ(map.passes, (size_t)0);
    TEST_ASSERT(!map.clearing);
    ld_hashmap_destroy(&map);
}

/* --- ld_hashmap_remove_if --- */

/* ld_hashmap_remove_if's predicate: record the key, read the map, and
 * say to remove it when the record says so. */
static bool record_and_choose(const char *key, void *value, void *context) {
    pass_record *r = context;
    size_t n = pass_key_number(key);
    r->given[n]++;
    r->calls++;
    if (value != (void *)(uintptr_t)(n + 1)) r->wrong++;
    if (!holds(r->map, key, value) || ld_hashmap_count(r->map) == 0) r->wrong++;
    if (ld_hashmap_remove(r->map, "not there", NULL)) r->wrong++;   /* no change */
    return r->remove_every != 0 && n % r->remove_every == 0;
}

/* remove_if gives its predicate each of 1,000 keys once, removes those it
 * says, returns their count, and keeps the others in their order, the
 * table and the key. */
static void test_hashmap_remove_if_removes_what_its_predicate_says(void) {
    static pass_record r;
    for (size_t every = 0; every <= 3; every++) {
        ld_hashmap map;
        TEST_REQUIRE(make_pass_map(&map, PASS_KEYS));
        size_t capacity = map.capacity, removed = 0;
        if (every != 0)
            for (size_t n = 0; n < PASS_KEYS; n++) removed += n % every == 0;
        pass_record_start(&r, &map, every);
        TEST_ASSERT_EQ(ld_hashmap_remove_if(&map, record_and_choose, &r), removed);
        TEST_ASSERT_EQ(given_once(&r, PASS_KEYS), (size_t)PASS_KEYS);
        TEST_ASSERT_EQ(r.wrong, (size_t)0);
        TEST_ASSERT_EQ(ld_hashmap_count(&map), (size_t)(PASS_KEYS - removed));
        TEST_ASSERT_EQ(map.capacity, capacity);
        TEST_ASSERT(same_bytes(map.hash_key, reference_key(), 16));
        TEST_ASSERT_EQ(entries_out_of_order(&map), (size_t)0);
        TEST_ASSERT_EQ(map.passes, (size_t)0);
        char buf[16];
        size_t right = 0;
        for (uintptr_t n = 0; n < PASS_KEYS; n++) {
            const char *key = numbered_key(buf, sizeof buf, "p", n);
            bool kept = every == 0 || n % every != 0;
            right += kept ? holds(&map, key, (void *)(n + 1)) : lacks(&map, key);
        }
        TEST_ASSERT_EQ(right, (size_t)PASS_KEYS);
        ld_hashmap_destroy(&map);
    }
    /* A map with no table: no call, nothing removed. */
    ld_hashmap empty = ld_hashmap_create();
    pass_record_start(&r, &empty, 1);
    TEST_ASSERT_EQ(ld_hashmap_remove_if(&empty, record_and_choose, &r), (size_t)0);
    TEST_ASSERT_EQ(r.calls, (size_t)0);
    ld_hashmap_destroy(&empty);
}

/* --- ld_hashmap_clear --- */

/* The values a value_free was given, in a record of its own, as it takes
 * no context, and the count the map must hold while it is called. */
static pass_record *freed;
static size_t freed_null, freed_count_before;

static void record_value(void *value) {
    pass_record *r = freed;
    if (value == NULL) {
        freed_null++;
    } else {
        size_t n = (uintptr_t)value - 1;
        r->given[n < PASS_KEYS ? n : PASS_KEYS]++;
    }
    r->calls++;
    /* The map holds every entry still. */
    if (ld_hashmap_count(r->map) != freed_count_before) r->wrong++;
    if (!ld_hashmap_contains(r->map, "p000000")) r->wrong++;
}

/* clear gives value_free each value once, NULL among them, before it
 * removes any entry; then the map is empty, and keeps its table and its
 * key, so sets fill the same table, placed by the same key. */
static void test_hashmap_clear_frees_each_value_and_keeps_the_table_and_the_key(void) {
    static pass_record r;
    ld_hashmap map;
    TEST_REQUIRE(make_pass_map(&map, PASS_KEYS));
    TEST_REQUIRE_OK(ld_hashmap_set(&map, "a NULL", NULL));
    size_t capacity = map.capacity;
    ld_hashmap_entry *entries = map.entries;
    pass_record_start(&r, &map, 0);
    freed = &r;
    freed_null = 0;
    freed_count_before = PASS_KEYS + 1;
    ld_hashmap_clear(&map, record_value);
    TEST_ASSERT_EQ(r.calls, (size_t)(PASS_KEYS + 1));
    TEST_ASSERT_EQ(given_once(&r, PASS_KEYS), (size_t)PASS_KEYS);
    TEST_ASSERT_EQ(freed_null, (size_t)1);
    TEST_ASSERT_EQ(r.wrong, (size_t)0);

    TEST_ASSERT_EQ(ld_hashmap_count(&map), (size_t)0);
    TEST_ASSERT(map.entries == entries);
    TEST_ASSERT_EQ(map.capacity, capacity);
    TEST_ASSERT(map.keyed);
    TEST_ASSERT(same_bytes(map.hash_key, reference_key(), 16));
    TEST_ASSERT_EQ(map.passes, (size_t)0);
    size_t occupied = 0;
    for (size_t i = 0; i < map.capacity; i++) occupied += map.entries[i].key != NULL;
    TEST_ASSERT_EQ(occupied, (size_t)0);
    TEST_ASSERT(lacks(&map, "p000000"));

    char buf[16];
    for (uintptr_t n = 0; n < PASS_KEYS; n++)
        TEST_REQUIRE_OK(ld_hashmap_set(&map, numbered_key(buf, sizeof buf, "q", n), (void *)(n + 1)));
    TEST_ASSERT(map.entries == entries);
    TEST_ASSERT_EQ(entries_out_of_order(&map), (size_t)0);

    /* With no value_free, and again on the empty map it leaves. */
    ld_hashmap_clear(&map, NULL);
    TEST_ASSERT_EQ(ld_hashmap_count(&map), (size_t)0);
    ld_hashmap_clear(&map, NULL);
    TEST_ASSERT_EQ(map.capacity, capacity);
    ld_hashmap_destroy(&map);

    /* Values of the heap, freed by lc_heap_free; and a map with no table. */
    ld_hashmap heap_values = ld_hashmap_create();
    for (uintptr_t n = 0; n < 20; n++) {
        lc_result_ptr block = lc_heap_allocate(32);
        TEST_REQUIRE_PTR_OK(block);
        TEST_REQUIRE_OK(ld_hashmap_set(&heap_values, numbered_key(buf, sizeof buf, "h", n), block.value));
    }
    ld_hashmap_clear(&heap_values, lc_heap_free);
    TEST_ASSERT_EQ(ld_hashmap_count(&heap_values), (size_t)0);
    ld_hashmap_destroy(&heap_values);
    ld_hashmap_clear(&heap_values, lc_heap_free);
    TEST_ASSERT_NULL(heap_values.entries);
}

/* --- Changes a pass forbids --- */

static ld_hashmap misuse_map;

static int32_t misuse_setup(void) {
    return make_pass_map(&misuse_map, 20) ? 0 : MISUSE_STEP_SETUP;
}

static bool remove_if_in_the_pass(const char *key, void *value, void *user_data) {
    (void)key, (void)value, (void)user_data;
    return true;
}

static bool call_remove_if(const char *key, void *value, void *user_data) {
    (void)key, (void)value, (void)user_data;
    (void)ld_hashmap_remove_if(&misuse_map, remove_if_in_the_pass, NULL);
    return true;
}

static int32_t remove_if_inside_iterate(void) {
    int32_t step = misuse_setup();
    if (step != 0) return step;
    ld_hashmap_iterate(&misuse_map, call_remove_if, NULL);
    return MISUSE_WENT_ON;
}

static void test_hashmap_remove_if_inside_a_pass_stops_the_program(void) {
    misuse_expect_panic(remove_if_inside_iterate, "ld_hashmap_remove_if");
}

static bool call_clear(const char *key, void *value, void *user_data) {
    (void)key, (void)value, (void)user_data;
    ld_hashmap_clear(&misuse_map, NULL);
    return true;
}

static int32_t clear_inside_iterate(void) {
    int32_t step = misuse_setup();
    if (step != 0) return step;
    ld_hashmap_iterate(&misuse_map, call_clear, NULL);
    return MISUSE_WENT_ON;
}

static void test_hashmap_clear_inside_a_pass_stops_the_program(void) {
    misuse_expect_panic(clear_inside_iterate, "ld_hashmap_clear");
}

/* remove_if's predicate may change no more than the values of keys the
 * map holds: not set a key the map does not hold, nor remove the key it
 * was given, nor destroy the map. */
static bool predicate_sets(const char *key, void *value, void *context) {
    (void)key, (void)value, (void)context;
    (void)ld_hashmap_set(&misuse_map, "new", NULL);
    return false;
}

/* Once, the first key it is given, so that a removal let through shows
 * as a pass that goes on. */
static bool predicate_removes_its_key(const char *key, void *value, void *context) {
    (void)value, (void)context;
    static bool removed;
    if (!removed) {
        removed = true;
        (void)ld_hashmap_remove(&misuse_map, key, NULL);
    }
    return false;
}

static bool predicate_destroys(const char *key, void *value, void *context) {
    (void)key, (void)value, (void)context;
    ld_hashmap_destroy(&misuse_map);
    return false;
}

static bool (*misuse_predicate)(const char *, void *, void *);

/* The slot of the entry a pass gives first: the first one after the
 * table's first empty slot. */
static size_t first_given_slot(const ld_hashmap *map) {
    size_t mask = map->capacity - 1, i = 0;
    while (map->entries[i].key != NULL) i++;
    do i = (i + 1) & mask; while (map->entries[i].key == NULL);
    return i;
}

/* pass_slot is the map's to set, as each pass does before it calls the
 * caller's function. Here it starts at the slot of the entry the function
 * is given first, as a map not made by ld_hashmap_create may hold it, so
 * that a pass that relied on it removes that entry. */
static int32_t change_inside_remove_if(void) {
    int32_t step = misuse_setup();
    if (step != 0) return step;
    misuse_map.pass_slot = first_given_slot(&misuse_map);
    (void)ld_hashmap_remove_if(&misuse_map, misuse_predicate, NULL);
    return MISUSE_WENT_ON;
}

static void test_hashmap_a_change_inside_remove_if_stops_the_program(void) {
    misuse_predicate = predicate_sets;
    misuse_expect_panic(change_inside_remove_if, "ld_hashmap_set");
    misuse_predicate = predicate_removes_its_key;
    misuse_expect_panic(change_inside_remove_if, "ld_hashmap_remove");
    misuse_predicate = predicate_destroys;
    misuse_expect_panic(change_inside_remove_if, "ld_hashmap_destroy");
}

/* Nor may clear's value_free, which may change nothing at all: not even
 * give a key the map holds a new value, which DS-hashmap-iter-mutate
 * checks. */
static void value_free_sets(void *value) {
    (void)value;
    (void)ld_hashmap_set(&misuse_map, "new", NULL);
}

static void value_free_removes(void *value) {
    (void)value;
    (void)ld_hashmap_remove(&misuse_map, "p000000", NULL);
}

static void value_free_clears(void *value) {
    (void)value;
    ld_hashmap_clear(&misuse_map, NULL);
}

static void (*misuse_value_free)(void *);

/* As for remove_if, pass_slot starts at the slot of the key value_free
 * removes. */
static int32_t change_inside_clear(void) {
    int32_t step = misuse_setup();
    if (step != 0) return step;
    for (size_t i = 0; i < misuse_map.capacity; i++) {
        const char *key = misuse_map.entries[i].key;
        if (key != NULL && lc_string_equal(key, lc_string_length(key), "p000000", 7)) misuse_map.pass_slot = i;
    }
    ld_hashmap_clear(&misuse_map, misuse_value_free);
    return MISUSE_WENT_ON;
}

static void test_hashmap_a_change_inside_clear_stops_the_program(void) {
    misuse_value_free = value_free_sets;
    misuse_expect_panic(change_inside_clear, "ld_hashmap_set");
    misuse_value_free = value_free_removes;
    misuse_expect_panic(change_inside_clear, "ld_hashmap_remove");
    misuse_value_free = value_free_clears;
    misuse_expect_panic(change_inside_clear, "ld_hashmap_clear");
}

/* A generation that moved inside a pass, by a path that does not check for
 * a pass, as a stray write into the map would: each pass stops the program
 * after the function that moved it returns, naming itself. The functions
 * move it by hand, as no call of the map's does inside a pass. */
static bool move_the_generation(const char *key, void *value, void *user_data) {
    (void)key, (void)value, (void)user_data;
    misuse_map.generation++;
    return false;
}

static void move_the_generation_of_clear(void *value) {
    (void)value;
    misuse_map.generation++;
}

static int32_t generation_moved_inside_iterate(void) {
    int32_t step = misuse_setup();
    if (step != 0) return step;
    ld_hashmap_iterate(&misuse_map, move_the_generation, NULL);
    return MISUSE_WENT_ON;
}

static int32_t generation_moved_inside_remove_if(void) {
    int32_t step = misuse_setup();
    if (step != 0) return step;
    (void)ld_hashmap_remove_if(&misuse_map, move_the_generation, NULL);
    return MISUSE_WENT_ON;
}

static int32_t generation_moved_inside_clear(void) {
    int32_t step = misuse_setup();
    if (step != 0) return step;
    ld_hashmap_clear(&misuse_map, move_the_generation_of_clear);
    return MISUSE_WENT_ON;
}

static void test_hashmap_a_generation_moved_inside_a_pass_stops_the_program(void) {
    misuse_expect_panic(generation_moved_inside_iterate, "ld_hashmap_iterate");
    misuse_expect_panic(generation_moved_inside_remove_if, "ld_hashmap_remove_if");
    misuse_expect_panic(generation_moved_inside_clear, "ld_hashmap_clear");
}

/* ========================================================================
 * ld_ringbuf tests
 * ======================================================================== */

/* --- Making a ring: ld_ringbuf_init --- */

/* Fill a ring's bytes with b, so that what init leaves in each field is
 * its own doing. */
static void ring_scribble(ld_ringbuf *ring, uint8_t b) {
    lc_bytes_fill(ring, b, sizeof *ring);
}

/* A ring with no buffer has every field 0, and answers as one of
 * capacity 0: pop says false and leaves out as it was, peek NULL, count
 * 0, is_empty and is_full true; clear and destroy do nothing, and destroy
 * may come again. */
static void ring_check_none(ld_ringbuf *ring) {
    TEST_ASSERT_NULL(ring->data);
    TEST_ASSERT_EQ(ring->element_size, (size_t)0);
    TEST_ASSERT_EQ(ring->capacity, (size_t)0);
    TEST_ASSERT_EQ(ring->mask, (size_t)0);
    TEST_ASSERT_EQ(atomic_load(&ring->head), (size_t)0);
    TEST_ASSERT_EQ(atomic_load(&ring->tail), (size_t)0);
    int64_t out = 9;
    TEST_ASSERT(!ld_ringbuf_pop(ring, &out));
    TEST_ASSERT_EQ(out, (int64_t)9);
    TEST_ASSERT_NULL(ld_ringbuf_peek(ring));
    TEST_ASSERT_EQ(ld_ringbuf_count(ring), (size_t)0);
    TEST_ASSERT(ld_ringbuf_is_empty(ring));
    TEST_ASSERT(ld_ringbuf_is_full(ring));
    ld_ringbuf_clear(ring);
    ld_ringbuf_destroy(ring);
    ld_ringbuf_destroy(ring);
    TEST_ASSERT_NULL(ring->data);
    TEST_ASSERT_EQ(ring->capacity, (size_t)0);
}

static void test_ringbuf_init(void) {
    ld_ringbuf ring;
    ring_scribble(&ring, 0xa5);
    TEST_REQUIRE_OK(ld_ringbuf_init(&ring, sizeof(int32_t), 8));
    TEST_ASSERT_NOT_NULL(ring.data);
    TEST_ASSERT_EQ(ring.element_size, sizeof(int32_t));
    TEST_ASSERT_EQ(ring.capacity, (size_t)8);
    TEST_ASSERT_EQ(ring.mask, (size_t)7);
    TEST_ASSERT(ld_ringbuf_is_empty(&ring));
    TEST_ASSERT(!ld_ringbuf_is_full(&ring));
    TEST_ASSERT_EQ(ld_ringbuf_count(&ring), 0);
    TEST_ASSERT_NULL(ld_ringbuf_peek(&ring));
    ld_ringbuf_destroy(&ring);
}

/* The capacity is the smallest power of 2 no less than min_capacity, 1
 * for 0, and every slot of it takes an element. */
static void test_ringbuf_init_rounds_up_to_a_power_of_2(void) {
    static const struct { size_t min, capacity; } cases[] = {
        { 0, 1 }, { 1, 1 }, { 2, 2 }, { 3, 4 }, { 5, 8 }, { 8, 8 },
        { 9, 16 }, { 100, 128 }, { 1000, 1024 }, { 1024, 1024 }, { 1025, 2048 },
    };
    for (size_t i = 0; i < sizeof cases / sizeof cases[0]; i++) {
        ld_ringbuf ring;
        TEST_REQUIRE_OK(ld_ringbuf_init(&ring, sizeof(uint32_t), cases[i].min));
        TEST_ASSERT_EQ(ring.capacity, cases[i].capacity);
        TEST_ASSERT_EQ(ring.mask, cases[i].capacity - 1);
        for (uint32_t v = 0; v < cases[i].capacity; v++)
            TEST_REQUIRE_OK(ld_ringbuf_push(&ring, &v));
        TEST_ASSERT(ld_ringbuf_is_full(&ring));
        uint32_t extra = 0;
        TEST_ASSERT_EQ(ld_ringbuf_push(&ring, &extra).error, (int32_t)LC_ERR_FULL);
        for (uint32_t v = 0; v < cases[i].capacity; v++) {
            uint32_t out = UINT32_MAX;
            TEST_REQUIRE(ld_ringbuf_pop(&ring, &out));
            TEST_ASSERT_EQ(out, v);
        }
        TEST_ASSERT(ld_ringbuf_is_empty(&ring));
        ld_ringbuf_destroy(&ring);
    }
}

/* An element size of 0 is refused, whatever the capacity, and leaves a
 * ring with no buffer. */
static void test_ringbuf_init_refuses_an_element_size_of_0(void) {
    static const size_t mins[] = { 0, 1, 8, SIZE_MAX / 2 + 1, SIZE_MAX };
    for (size_t i = 0; i < sizeof mins / sizeof mins[0]; i++) {
        ld_ringbuf ring;
        ring_scribble(&ring, 0xa5);
        TEST_ASSERT_EQ(ld_ringbuf_init(&ring, 0, mins[i]).error, (int32_t)LC_ERR_INVAL);
        ring_check_none(&ring);
    }
}

/* A capacity that cannot be sized is no memory, LC_ERR_NOMEM, as a
 * buffer the heap cannot give is: above SIZE_MAX / 2 + 1, with no power
 * of 2 in a size_t to round up to, or rounded up to one whose product with
 * the element size does not fit in a size_t. Each leaves a ring with no
 * buffer. */
static void test_ringbuf_init_says_no_memory_for_a_capacity_that_cannot_be_sized(void) {
    static const struct { size_t element_size, min; } cases[] = {
        { 1, SIZE_MAX / 2 + 2 },            /* the round-up would wrap to 0 */
        { 1, SIZE_MAX },
        { 4, SIZE_MAX },
        { 2, SIZE_MAX / 2 + 1 },            /* 2^63 * 2 wraps to 0 */
        { 16, (size_t)1 << 60 },            /* 2^60 * 16 wraps to 0 */
        { SIZE_MAX / 4, 8 },                /* 8 * (2^62 - 1) wraps */
        { SIZE_MAX, 2 },
        { 5, (size_t)1 << 62 },             /* 2^62 * 5 wraps */
        { 24, ((size_t)1 << 59) + 1 },      /* rounded up to 2^60, then wraps */
    };
    for (size_t i = 0; i < sizeof cases / sizeof cases[0]; i++) {
        ld_ringbuf ring;
        ring_scribble(&ring, 0x5a);
        TEST_ASSERT_EQ(ld_ringbuf_init(&ring, cases[i].element_size, cases[i].min).error,
                       (int32_t)LC_ERR_NOMEM);
        ring_check_none(&ring);
    }
}

/* A buffer too large to have gets one answer, LC_ERR_NOMEM, from the ring
 * and the array alike, whether its size in bytes fits in a size_t, and
 * the heap refuses it, or does not: on both sides of SIZE_MAX, the same
 * sizes asked of both. An element size of 0, which no memory would make
 * right, stays LC_ERR_INVAL in both. */
static void test_ringbuf_and_array_say_no_memory_alike(void) {
    static const struct { size_t element_size, count; } cases[] = {
        { 1, SIZE_MAX / 2 + 1 },            /* 2^63 bytes: fits, the heap refuses */
        { 1, SIZE_MAX / 2 + 2 },            /* the ring's round-up would wrap */
        { 1, SIZE_MAX },
        { 2, SIZE_MAX / 2 + 1 },            /* 2^64 bytes: does not fit */
        { 3, (size_t)1 << 62 },             /* 3 * 2^62 bytes: fits */
        { 5, (size_t)1 << 62 },             /* 5 * 2^62 bytes: does not fit */
        { 16, ((size_t)1 << 60) - 1 },      /* 2^64 - 16 bytes, rounded up: does not fit */
        { (size_t)1 << 20, (size_t)1 << 40 },   /* 2^60 bytes: fits */
        { (size_t)1 << 20, (size_t)1 << 44 },   /* 2^64 bytes: does not fit */
    };
    for (size_t i = 0; i < sizeof cases / sizeof cases[0]; i++) {
        ld_ringbuf ring;
        ring_scribble(&ring, 0xa5);
        TEST_ASSERT_EQ(ld_ringbuf_init(&ring, cases[i].element_size, cases[i].count).error,
                       (int32_t)LC_ERR_NOMEM);
        ring_check_none(&ring);

        ld_array arr = ld_array_create(cases[i].element_size);
        TEST_ASSERT_EQ(ld_array_reserve(&arr, cases[i].count).error, (int32_t)LC_ERR_NOMEM);
        TEST_ASSERT_NULL(ld_array_data(&arr));
        TEST_ASSERT_EQ(ld_array_count(&arr), (size_t)0);
        ld_array_destroy(&arr);
    }

    ld_ringbuf ring;
    TEST_ASSERT_EQ(ld_ringbuf_init(&ring, 0, SIZE_MAX).error, (int32_t)LC_ERR_INVAL);
    ld_array arr = ld_array_create(0);
    TEST_ASSERT_EQ(ld_array_reserve(&arr, SIZE_MAX).error, (int32_t)LC_ERR_INVAL);
    ld_array_destroy(&arr);
}

/* A buffer whose size fits in a size_t, but that no address space of
 * x86_64 or aarch64 can hold, is no memory, and leaves a ring with no
 * buffer. Some are at the edges of the checks above: the largest
 * min_capacity that can be sized, and products just below 2^64. */
static void test_ringbuf_init_says_no_memory(void) {
    static const struct { size_t element_size, min; } cases[] = {
        { (size_t)1 << 20, (size_t)1 << 40 },   /* 2^60 bytes */
        { 1, SIZE_MAX / 2 + 1 },                /* 2^63 bytes */
        { 1, SIZE_MAX / 4 + 2 },                /* rounded up to 2^63 */
        { 3, (size_t)1 << 62 },                 /* 3 * 2^62 bytes, where 5 * 2^62 wraps */
        { 3, ((size_t)1 << 61) + 1 },           /* rounded up to 2^62, the same */
        { SIZE_MAX / 8, 8 },                    /* 2^64 - 8 bytes */
    };
    for (size_t i = 0; i < sizeof cases / sizeof cases[0]; i++) {
        ld_ringbuf ring;
        ring_scribble(&ring, 0xa5);
        TEST_ASSERT_EQ(ld_ringbuf_init(&ring, cases[i].element_size, cases[i].min).error,
                       (int32_t)LC_ERR_NOMEM);
        ring_check_none(&ring);
    }
}

/* A ring that failed to be made, or was destroyed, is made again by init,
 * and works as a new one. */
static void test_ringbuf_init_again(void) {
    ld_ringbuf ring;
    TEST_ASSERT_EQ(ld_ringbuf_init(&ring, (size_t)1 << 20, (size_t)1 << 40).error, (int32_t)LC_ERR_NOMEM);
    ld_ringbuf_destroy(&ring);
    TEST_REQUIRE_OK(ld_ringbuf_init(&ring, sizeof(int64_t), 4));
    int64_t v = 7, out = 0;
    TEST_ASSERT_OK(ld_ringbuf_push(&ring, &v));
    TEST_ASSERT_OK(ld_ringbuf_push(&ring, &v));
    ld_ringbuf_destroy(&ring);
    TEST_ASSERT_NULL(ring.data);

    TEST_REQUIRE_OK(ld_ringbuf_init(&ring, sizeof(int64_t), 2));
    TEST_ASSERT_EQ(ring.capacity, (size_t)2);
    TEST_ASSERT(ld_ringbuf_is_empty(&ring));
    v = 11;
    TEST_ASSERT_OK(ld_ringbuf_push(&ring, &v));
    TEST_ASSERT(ld_ringbuf_pop(&ring, &out));
    TEST_ASSERT_EQ(out, (int64_t)11);
    ld_ringbuf_destroy(&ring);
}

/* --- Using a ring once made --- */

static void test_ringbuf_push_pop(void) {
    ld_ringbuf ring;
    TEST_REQUIRE_OK(ld_ringbuf_init(&ring, sizeof(int32_t), 8));
    int32_t val = 42;
    TEST_ASSERT_OK(ld_ringbuf_push(&ring, &val));
    TEST_ASSERT_EQ(ld_ringbuf_count(&ring), 1);

    int32_t out = 0;
    bool ok = ld_ringbuf_pop(&ring, &out);
    TEST_ASSERT(ok);
    TEST_ASSERT_EQ(out, 42);
    TEST_ASSERT_EQ(ld_ringbuf_count(&ring), 0);
    ld_ringbuf_destroy(&ring);
}

static void test_ringbuf_peek(void) {
    ld_ringbuf ring;
    TEST_REQUIRE_OK(ld_ringbuf_init(&ring, sizeof(int32_t), 8));
    int32_t val = 77;
    TEST_REQUIRE_OK(ld_ringbuf_push(&ring, &val));

    int32_t *peeked = ld_ringbuf_peek(&ring);
    TEST_ASSERT_NOT_NULL(peeked);
    TEST_ASSERT_EQ(*peeked, 77);
    /* Count should not change */
    TEST_ASSERT_EQ(ld_ringbuf_count(&ring), 1);
    ld_ringbuf_destroy(&ring);
}

static void test_ringbuf_peek_empty(void) {
    ld_ringbuf ring;
    TEST_REQUIRE_OK(ld_ringbuf_init(&ring, sizeof(int32_t), 8));
    TEST_ASSERT_NULL(ld_ringbuf_peek(&ring));
    ld_ringbuf_destroy(&ring);
}

static void test_ringbuf_pop_empty(void) {
    ld_ringbuf ring;
    TEST_REQUIRE_OK(ld_ringbuf_init(&ring, sizeof(int32_t), 8));
    int32_t out = 0;
    bool ok = ld_ringbuf_pop(&ring, &out);
    TEST_ASSERT(!ok);
    ld_ringbuf_destroy(&ring);
}

static void test_ringbuf_full(void) {
    ld_ringbuf ring;
    TEST_REQUIRE_OK(ld_ringbuf_init(&ring, sizeof(int32_t), 4));
    /* Capacity is next power of 2, so 4 */
    for (int32_t i = 0; i < 4; i++) {
        TEST_ASSERT_OK(ld_ringbuf_push(&ring, &i));
    }
    TEST_ASSERT(ld_ringbuf_is_full(&ring));

    /* Push should fail when full, and leave the ring as it was */
    int32_t extra = 99;
    TEST_ASSERT_EQ(ld_ringbuf_push(&ring, &extra).error, (int32_t)LC_ERR_FULL);
    TEST_ASSERT_EQ(ld_ringbuf_count(&ring), 4);
    for (int32_t i = 0; i < 4; i++) {
        int32_t out = -1;
        TEST_ASSERT(ld_ringbuf_pop(&ring, &out));
        TEST_ASSERT_EQ(out, i);
    }
    ld_ringbuf_destroy(&ring);
}

static void test_ringbuf_wraparound(void) {
    /*
     * Fill, drain half, fill again to exercise wrap-around.
     * Capacity = 4 (power of 2).
     */
    ld_ringbuf ring;
    TEST_REQUIRE_OK(ld_ringbuf_init(&ring, sizeof(int32_t), 4));

    /* Push 4 elements: 0, 1, 2, 3 */
    for (int32_t i = 0; i < 4; i++) {
        TEST_REQUIRE_OK(ld_ringbuf_push(&ring, &i));
    }

    /* Pop 2 elements: should get 0, 1 */
    int32_t out;
    ld_ringbuf_pop(&ring, &out);
    TEST_ASSERT_EQ(out, 0);
    ld_ringbuf_pop(&ring, &out);
    TEST_ASSERT_EQ(out, 1);

    /* Now count=2, push 2 more: 10, 11 (these wrap around) */
    int32_t v10 = 10, v11 = 11;
    TEST_ASSERT_OK(ld_ringbuf_push(&ring, &v10));
    TEST_ASSERT_OK(ld_ringbuf_push(&ring, &v11));
    TEST_ASSERT_EQ(ld_ringbuf_count(&ring), 4);

    /* Pop all: should get 2, 3, 10, 11 */
    ld_ringbuf_pop(&ring, &out);
    TEST_ASSERT_EQ(out, 2);
    ld_ringbuf_pop(&ring, &out);
    TEST_ASSERT_EQ(out, 3);
    ld_ringbuf_pop(&ring, &out);
    TEST_ASSERT_EQ(out, 10);
    ld_ringbuf_pop(&ring, &out);
    TEST_ASSERT_EQ(out, 11);

    TEST_ASSERT(ld_ringbuf_is_empty(&ring));
    ld_ringbuf_destroy(&ring);
}

static void test_ringbuf_clear(void) {
    ld_ringbuf ring;
    TEST_REQUIRE_OK(ld_ringbuf_init(&ring, sizeof(int32_t), 8));
    int32_t val = 1;
    TEST_REQUIRE_OK(ld_ringbuf_push(&ring, &val));
    TEST_REQUIRE_OK(ld_ringbuf_push(&ring, &val));
    ld_ringbuf_clear(&ring);
    TEST_ASSERT(ld_ringbuf_is_empty(&ring));
    TEST_ASSERT_EQ(ld_ringbuf_count(&ring), 0);
    ld_ringbuf_destroy(&ring);
}

/* destroy leaves a ring with no buffer, which may be destroyed again. */
static void test_ringbuf_destroy(void) {
    ld_ringbuf ring;
    TEST_REQUIRE_OK(ld_ringbuf_init(&ring, sizeof(int32_t), 8));
    int32_t val = 5;
    TEST_REQUIRE_OK(ld_ringbuf_push(&ring, &val));
    ld_ringbuf_destroy(&ring);
    ring_check_none(&ring);
}

/* A ring that is all zero, as in static storage, is one with no buffer. */
static void test_ringbuf_zeroed_has_no_buffer(void) {
    static ld_ringbuf in_static_storage;
    ring_check_none(&in_static_storage);
    ld_ringbuf zeroed;
    ring_scribble(&zeroed, 0);
    ring_check_none(&zeroed);
}

/* A push on a ring with no buffer stops the program with
 * __builtin_trap(), as only a mistake of the program makes one: on a
 * ring destroyed, on one whose init failed and the program went on, and on
 * one that is all zero. Each scenario runs in a child of its own. */
static int32_t push_after_destroy(void) {
    ld_ringbuf ring;
    if (lc_is_err(ld_ringbuf_init(&ring, sizeof(int64_t), 8))) return MISUSE_STEP_SETUP;
    int64_t v = 1;
    if (lc_is_err(ld_ringbuf_push(&ring, &v))) return MISUSE_STEP_SETUP;
    ld_ringbuf_destroy(&ring);
    (void)ld_ringbuf_push(&ring, &v);
    return MISUSE_WENT_ON;
}

static int32_t push_after_init_failed_for_memory(void) {
    ld_ringbuf ring;
    if (ld_ringbuf_init(&ring, (size_t)1 << 20, (size_t)1 << 40).error != LC_ERR_NOMEM) return MISUSE_STEP_SETUP;
    uint8_t element[64] = { 0 };
    (void)ld_ringbuf_push(&ring, element);
    return MISUSE_WENT_ON;
}

static int32_t push_after_init_failed_for_size(void) {
    ld_ringbuf ring;
    if (ld_ringbuf_init(&ring, 16, (size_t)1 << 60).error != LC_ERR_NOMEM) return MISUSE_STEP_SETUP;
    uint8_t element[16] = { 0 };
    (void)ld_ringbuf_push(&ring, element);
    return MISUSE_WENT_ON;
}

static int32_t push_after_init_refused_size_0(void) {
    ld_ringbuf ring;
    if (ld_ringbuf_init(&ring, 0, 8).error != LC_ERR_INVAL) return MISUSE_STEP_SETUP;
    uint8_t element = 0;
    (void)ld_ringbuf_push(&ring, &element);
    return MISUSE_WENT_ON;
}

static int32_t push_on_a_zeroed_ring(void) {
    static ld_ringbuf ring;
    int64_t v = 1;
    (void)ld_ringbuf_push(&ring, &v);
    return MISUSE_WENT_ON;
}

static void test_ringbuf_a_push_without_a_buffer_traps(void) {
    misuse_expect_trap(push_after_destroy, "ld_ringbuf_push");
    misuse_expect_trap(push_after_init_failed_for_memory, "ld_ringbuf_push");
    misuse_expect_trap(push_after_init_failed_for_size, "ld_ringbuf_push");
    misuse_expect_trap(push_after_init_refused_size_0, "ld_ringbuf_push");
    misuse_expect_trap(push_on_a_zeroed_ring, "ld_ringbuf_push");
}

/* ===== M5: single-producer / single-consumer across threads =====
 *
 * A producer thread pushes 0..N-1 through a small ring while the consumer (this
 * thread) pops them. A missing release on `tail` (or acquire on the reader)
 * would let the consumer observe a bumped index before the slot write, reading
 * torn/garbage data; a lost or duplicated slot would break the strict 0,1,2,...
 * sequence. The small ring forces thousands of wrap-arounds so the SPSC
 * hand-off is exercised heavily. (On strongly-ordered x86 a missing barrier may
 * not surface at runtime, but the fix is required by the C memory model — a
 * data race on plain size_t indices is UB the compiler may reorder at -O2.)
 */
#define SPSC_N 100000
static ld_ringbuf spsc_ring;

static int32_t spsc_producer(void *arg) {
    (void)arg;
    for (int32_t i = 0; i < SPSC_N; i++) {
        while (lc_is_err(ld_ringbuf_push(&spsc_ring, &i))) {
            /* ring full — spin until the consumer frees a slot */
        }
    }
    return 0;
}

static void test_ringbuf_spsc_concurrent(void) {
    TEST_REQUIRE_OK(ld_ringbuf_init(&spsc_ring, sizeof(int32_t), 64));  /* small => many wraps */

    lc_thread prod;
    TEST_ASSERT_OK(lc_thread_create(&prod, spsc_producer, NULL));

    int32_t expected = 0;
    while (expected < SPSC_N) {
        int32_t v;
        if (ld_ringbuf_pop(&spsc_ring, &v)) {
            TEST_ASSERT_EQ(v, expected);  /* in order, no gaps, no garbage */
            expected++;
        }
    }

    lc_thread_join(&prod);
    TEST_ASSERT_EQ(expected, SPSC_N);
    TEST_ASSERT(ld_ringbuf_is_empty(&spsc_ring));
    ld_ringbuf_destroy(&spsc_ring);
}

static void test_ringbuf_fifo_order(void) {
    ld_ringbuf ring;
    TEST_REQUIRE_OK(ld_ringbuf_init(&ring, sizeof(int32_t), 16));
    for (int32_t i = 0; i < 10; i++) {
        TEST_REQUIRE_OK(ld_ringbuf_push(&ring, &i));
    }
    for (int32_t i = 0; i < 10; i++) {
        int32_t out;
        ld_ringbuf_pop(&ring, &out);
        TEST_ASSERT_EQ(out, i);
    }
    ld_ringbuf_destroy(&ring);
}

/* ===== Observers: a third thread reads the ring while both sides run =====
 *
 * A producer thread and a consumer thread keep at least `floor` elements in
 * a ring of capacity 8, the consumer popping only what its count says lies
 * above the floor, while the test's own thread, a third one, calls count
 * and is_empty in a loop. ringbuf.h promises that thread a count no greater
 * than the capacity and no less than a floor the two sides keep, and so,
 * with a floor of 1 or more, never empty. That is all it checks there: a
 * third thread's is_full may be true of a ring that was never full, and its
 * count may be one the ring never held, as when pushes and pops both land
 * between its two reads.
 *
 * With a floor of 1 the ring passes close to empty, where reading tail
 * before head can say empty of a ring that never was; with a floor of
 * capacity - 1 it stays close to full, where a head read long before tail
 * puts the difference above the capacity, and any reordering of the two
 * reads gives a count off the two values the ring can hold. On aarch64 a
 * missing acquire lets the machine make that reordering; on x86_64 only
 * the compiler can. There each run makes millions of observations, and
 * when tried, the run by empty failed every time with is_empty reading
 * tail first, and both runs did with count reading tail first or with no
 * clamp.
 *
 * The two sides check what the header promises them: the producer's count
 * says how many of its pushes succeed, and its false is_full that the next
 * one does; the consumer's count says how many of its pops succeed, and its
 * is_empty is never true, as the floor is at least 1. Each run ends after
 * RB_OBS_PUSHES pushes or RB_OBS_MS milliseconds, whichever comes first.
 * The checks run in the test's thread, after the joins, from counts the
 * three threads keep.
 */
#define RB_OBS_CAPACITY 8
#define RB_OBS_PUSHES   2000000
#define RB_OBS_MS       3000

typedef struct {
    ld_ringbuf       ring;
    size_t           floor;
    _Atomic(bool)    stop;           /* the observer's deadline passed */
    _Atomic(bool)    producer_done;
    _Atomic(bool)    consumer_done;
    _Atomic(size_t)  push_broken;    /* pushes the producer was promised that failed */
    _Atomic(size_t)  pop_broken;     /* pops the consumer was promised that failed or came out of order */
    _Atomic(size_t)  empty_to_consumer;
    uint64_t         pushed;         /* each written by its thread before it ends */
    uint64_t         popped;
} rb_obs;

static int32_t rb_obs_producer(void *arg) {
    rb_obs *o = arg;
    uint64_t next = o->floor;   /* 0 .. floor - 1 went in before the threads started */
    for (uint64_t round = 0;
         next < RB_OBS_PUSHES && !atomic_load_explicit(&o->stop, memory_order_relaxed); round++) {
        size_t room;
        if (round & 1) {
            room = ld_ringbuf_is_full(&o->ring) ? 0 : 1;               /* false: the next push succeeds */
        } else {
            room = o->ring.capacity - ld_ringbuf_count(&o->ring);       /* that many pushes succeed */
        }
        for (; room > 0 && next < RB_OBS_PUSHES; room--) {
            if (lc_is_err(ld_ringbuf_push(&o->ring, &next))) {
                atomic_fetch_add(&o->push_broken, 1);
                break;
            }
            next++;
        }
    }
    o->pushed = next;
    atomic_store_explicit(&o->producer_done, true, memory_order_release);
    return 0;
}

static int32_t rb_obs_consumer(void *arg) {
    rb_obs *o = arg;
    uint64_t expected = 0;
    for (;;) {
        /* Done first: once it is seen, no push is still to come, and the
         * count read after it is the last. */
        bool done = atomic_load_explicit(&o->producer_done, memory_order_acquire);
        size_t n = ld_ringbuf_count(&o->ring);                          /* that many pops succeed */
        if (ld_ringbuf_is_empty(&o->ring)) atomic_fetch_add(&o->empty_to_consumer, 1);
        if (n <= o->floor) {
            if (done) break;
            continue;
        }
        for (size_t k = o->floor; k < n; k++) {
            uint64_t v;
            if (!ld_ringbuf_pop(&o->ring, &v)) {
                atomic_fetch_add(&o->pop_broken, 1);
                break;
            }
            if (v != expected) atomic_fetch_add(&o->pop_broken, 1);
            expected = v + 1;
        }
    }
    o->popped = expected;
    atomic_store_explicit(&o->consumer_done, true, memory_order_release);
    return 0;
}

static void rb_obs_run(size_t floor) {
    TEST_REQUIRE(floor >= 1 && floor < RB_OBS_CAPACITY);
    /* Static, so that a TEST_REQUIRE that returns while a thread runs
     * leaves that thread with memory that is still there. */
    static rb_obs o;
    o = (rb_obs){ .floor = floor };
    TEST_REQUIRE_OK(ld_ringbuf_init(&o.ring, sizeof(uint64_t), RB_OBS_CAPACITY));
    TEST_REQUIRE_EQ(o.ring.capacity, (size_t)RB_OBS_CAPACITY);
    for (uint64_t v = 0; v < floor; v++) TEST_REQUIRE_OK(ld_ringbuf_push(&o.ring, &v));

    lc_thread producer, consumer;
    TEST_REQUIRE_OK(lc_thread_create(&producer, rb_obs_producer, &o));
    TEST_REQUIRE_OK(lc_thread_create(&consumer, rb_obs_consumer, &o));

    int64_t deadline = lc_time_monotonic_ms() + RB_OBS_MS;
    uint64_t looks = 0, below_floor = 0, above_capacity = 0, empty = 0;
    do {
        for (int i = 0; i < 256; i++, looks++) {
            size_t n = ld_ringbuf_count(&o.ring);
            if (n < floor) below_floor++;
            if (n > RB_OBS_CAPACITY) above_capacity++;
            if (ld_ringbuf_is_empty(&o.ring)) empty++;
        }
        if (lc_time_monotonic_ms() >= deadline) atomic_store_explicit(&o.stop, true, memory_order_relaxed);
    } while (!atomic_load_explicit(&o.consumer_done, memory_order_acquire));

    lc_thread_join(&producer);
    lc_thread_join(&consumer);

    TEST_ASSERT_EQ(above_capacity, (uint64_t)0);
    TEST_ASSERT_EQ(below_floor, (uint64_t)0);
    TEST_ASSERT_EQ(empty, (uint64_t)0);
    TEST_ASSERT_EQ(atomic_load(&o.push_broken), (size_t)0);
    TEST_ASSERT_EQ(atomic_load(&o.pop_broken), (size_t)0);
    TEST_ASSERT_EQ(atomic_load(&o.empty_to_consumer), (size_t)0);
    TEST_ASSERT(o.pushed > floor);
    TEST_ASSERT_EQ(o.popped, o.pushed - floor);
    TEST_ASSERT_EQ(ld_ringbuf_count(&o.ring), floor);
    TEST_ASSERT(looks >= 256);
    ld_ringbuf_destroy(&o.ring);
}

static void test_ringbuf_observer_by_empty(void) {
    rb_obs_run(1);
}

static void test_ringbuf_observer_by_full(void) {
    rb_obs_run(RB_OBS_CAPACITY - 1);
}

/* ========================================================================
 * ld_list tests
 * ======================================================================== */

typedef struct {
    int value;
    ld_list_node node;
} test_item;

static void test_list_init(void) {
    ld_list list;
    ld_list_init(&list);
    TEST_ASSERT(ld_list_is_empty(&list));
    TEST_ASSERT_EQ(ld_list_count(&list), 0);
    TEST_ASSERT_NULL(ld_list_front(&list));
    TEST_ASSERT_NULL(ld_list_back(&list));
}

static void test_list_push_front(void) {
    ld_list list;
    ld_list_init(&list);

    test_item a = { .value = 10 };
    test_item b = { .value = 20 };

    ld_list_push_front(&list, &a.node);
    ld_list_push_front(&list, &b.node);

    TEST_ASSERT_EQ(ld_list_count(&list), 2);
    TEST_ASSERT(!ld_list_is_empty(&list));

    /* Front should be b (pushed last to front) */
    ld_list_node *front = ld_list_front(&list);
    test_item *front_item = ld_list_entry(front, test_item, node);
    TEST_ASSERT_EQ(front_item->value, 20);

    /* Back should be a */
    ld_list_node *back = ld_list_back(&list);
    test_item *back_item = ld_list_entry(back, test_item, node);
    TEST_ASSERT_EQ(back_item->value, 10);
}

static void test_list_push_back(void) {
    ld_list list;
    ld_list_init(&list);

    test_item a = { .value = 10 };
    test_item b = { .value = 20 };

    ld_list_push_back(&list, &a.node);
    ld_list_push_back(&list, &b.node);

    TEST_ASSERT_EQ(ld_list_count(&list), 2);

    /* Front should be a (pushed first) */
    ld_list_node *front = ld_list_front(&list);
    test_item *front_item = ld_list_entry(front, test_item, node);
    TEST_ASSERT_EQ(front_item->value, 10);

    /* Back should be b */
    ld_list_node *back = ld_list_back(&list);
    test_item *back_item = ld_list_entry(back, test_item, node);
    TEST_ASSERT_EQ(back_item->value, 20);
}

static void test_list_pop_front(void) {
    ld_list list;
    ld_list_init(&list);

    test_item a = { .value = 10 };
    test_item b = { .value = 20 };

    ld_list_push_back(&list, &a.node);
    ld_list_push_back(&list, &b.node);

    ld_list_node *popped = ld_list_pop_front(&list);
    test_item *item = ld_list_entry(popped, test_item, node);
    TEST_ASSERT_EQ(item->value, 10);
    TEST_ASSERT_EQ(ld_list_count(&list), 1);
}

static void test_list_pop_back(void) {
    ld_list list;
    ld_list_init(&list);

    test_item a = { .value = 10 };
    test_item b = { .value = 20 };

    ld_list_push_back(&list, &a.node);
    ld_list_push_back(&list, &b.node);

    ld_list_node *popped = ld_list_pop_back(&list);
    test_item *item = ld_list_entry(popped, test_item, node);
    TEST_ASSERT_EQ(item->value, 20);
    TEST_ASSERT_EQ(ld_list_count(&list), 1);
}

static void test_list_pop_empty(void) {
    ld_list list;
    ld_list_init(&list);
    TEST_ASSERT_NULL(ld_list_pop_front(&list));
    TEST_ASSERT_NULL(ld_list_pop_back(&list));
}

static void test_list_remove(void) {
    ld_list list;
    ld_list_init(&list);

    test_item a = { .value = 10 };
    test_item b = { .value = 20 };
    test_item c = { .value = 30 };

    ld_list_push_back(&list, &a.node);
    ld_list_push_back(&list, &b.node);
    ld_list_push_back(&list, &c.node);

    /* Remove middle element */
    ld_list_remove(&list, &b.node);
    TEST_ASSERT_EQ(ld_list_count(&list), 2);

    ld_list_node *front = ld_list_front(&list);
    test_item *front_item = ld_list_entry(front, test_item, node);
    TEST_ASSERT_EQ(front_item->value, 10);

    ld_list_node *back = ld_list_back(&list);
    test_item *back_item = ld_list_entry(back, test_item, node);
    TEST_ASSERT_EQ(back_item->value, 30);
}

static void test_list_for_each(void) {
    ld_list list;
    ld_list_init(&list);

    test_item items[5] = {};   /* nodes zeroed: not linked */
    for (int i = 0; i < 5; i++) {
        items[i].value = (i + 1) * 10;
        ld_list_push_back(&list, &items[i].node);
    }

    /* Sum values by iterating */
    int sum = 0;
    ld_list_node *n;
    ld_list_for_each(n, &list) {
        test_item *it = ld_list_entry(n, test_item, node);
        sum += it->value;
    }
    /* 10 + 20 + 30 + 40 + 50 = 150 */
    TEST_ASSERT_EQ(sum, 150);
}

static void test_list_is_empty(void) {
    ld_list list;
    ld_list_init(&list);
    TEST_ASSERT(ld_list_is_empty(&list));

    test_item a = { .value = 1 };
    ld_list_push_back(&list, &a.node);
    TEST_ASSERT(!ld_list_is_empty(&list));

    ld_list_pop_front(&list);
    TEST_ASSERT(ld_list_is_empty(&list));
}

static void test_list_count(void) {
    ld_list list;
    ld_list_init(&list);
    TEST_ASSERT_EQ(ld_list_count(&list), 0);

    test_item a = { .value = 1 };
    test_item b = { .value = 2 };
    test_item c = { .value = 3 };

    ld_list_push_back(&list, &a.node);
    TEST_ASSERT_EQ(ld_list_count(&list), 1);
    ld_list_push_back(&list, &b.node);
    TEST_ASSERT_EQ(ld_list_count(&list), 2);
    ld_list_push_back(&list, &c.node);
    TEST_ASSERT_EQ(ld_list_count(&list), 3);

    ld_list_pop_front(&list);
    TEST_ASSERT_EQ(ld_list_count(&list), 2);
}

static void test_list_front_back(void) {
    ld_list list;
    ld_list_init(&list);

    test_item a = { .value = 100 };
    ld_list_push_back(&list, &a.node);

    /* Single element: front and back should be the same */
    ld_list_node *f = ld_list_front(&list);
    ld_list_node *b = ld_list_back(&list);
    TEST_ASSERT_EQ(f, b);

    test_item *fi = ld_list_entry(f, test_item, node);
    TEST_ASSERT_EQ(fi->value, 100);
}

/* ld_list_remove must be a no-op on a node that is not linked (already removed,
 * or never pushed) — otherwise a double remove corrupts the count and pointers. */
static void test_list_remove_idempotent(void) {
    ld_list list;
    ld_list_init(&list);
    ld_list_node a = {0}, b = {0}, unlinked = {0};

    ld_list_push_back(&list, &a);
    ld_list_push_back(&list, &b);
    TEST_ASSERT_EQ(ld_list_count(&list), (size_t)2);

    ld_list_remove(&list, &a);
    TEST_ASSERT_EQ(ld_list_count(&list), (size_t)1);
    ld_list_remove(&list, &a);                         /* double remove: no-op */
    TEST_ASSERT_EQ(ld_list_count(&list), (size_t)1);
    ld_list_remove(&list, &unlinked);                  /* never pushed: no-op */
    TEST_ASSERT_EQ(ld_list_count(&list), (size_t)1);

    ld_list_remove(&list, &b);
    TEST_ASSERT_EQ(ld_list_count(&list), (size_t)0);
}

/* Whether list holds, from front to back, the items whose values are
 * values[0] up to count, and links each of their nodes back as well as
 * forward. */
static bool list_holds(const ld_list *list, const int *values, size_t count) {
    if (ld_list_count(list) != count) return false;
    const ld_list_node *prev = &list->head;
    const ld_list_node *n = list->head.next;
    for (size_t i = 0; i < count; i++) {
        if (n == &list->head || n->prev != prev) return false;
        if (ld_list_entry(n, test_item, node)->value != values[i]) return false;
        prev = n;
        n = n->next;
    }
    return n == &list->head && list->head.prev == prev;
}

static bool node_not_linked(const ld_list_node *node) {
    return node->prev == NULL && node->next == NULL;
}

/* ld_list_node_init makes a node not linked, whatever its links held, and
 * such a node is pushed, and is left as it is by a remove before its
 * push. */
static void test_list_node_init(void) {
    ld_list list;
    ld_list_init(&list);

    test_item item = { .value = 7 };
    item.node.prev = &list.head;     /* what stale memory may hold */
    item.node.next = &item.node;
    ld_list_node_init(&item.node);
    TEST_ASSERT(node_not_linked(&item.node));

    ld_list_remove(&list, &item.node);   /* not linked: nothing happens */
    TEST_ASSERT_EQ(ld_list_count(&list), (size_t)0);
    TEST_ASSERT(node_not_linked(&item.node));

    ld_list_push_back(&list, &item.node);
    const int seven[] = { 7 };
    TEST_ASSERT(list_holds(&list, seven, 1));

    /* A node of a list made again is set up again before its next push. */
    ld_list_init(&list);
    ld_list_node_init(&item.node);
    ld_list_push_front(&list, &item.node);
    TEST_ASSERT(list_holds(&list, seven, 1));
}

/* A remove and a pop leave their node not linked, so it may be pushed
 * again, into the same list or another. */
static void test_list_node_pushed_again_after_it_is_taken_out(void) {
    ld_list one, two;
    ld_list_init(&one);
    ld_list_init(&two);
    test_item a = { .value = 1 }, b = { .value = 2 }, c = { .value = 3 };

    ld_list_push_back(&one, &a.node);
    ld_list_push_back(&one, &b.node);
    ld_list_push_back(&one, &c.node);

    ld_list_remove(&one, &b.node);
    TEST_ASSERT(node_not_linked(&b.node));
    ld_list_push_front(&one, &b.node);
    const int bac[] = { 2, 1, 3 };
    TEST_ASSERT(list_holds(&one, bac, 3));

    TEST_ASSERT_EQ(ld_list_pop_front(&one), &b.node);
    TEST_ASSERT(node_not_linked(&b.node));
    TEST_ASSERT_EQ(ld_list_pop_back(&one), &c.node);
    TEST_ASSERT(node_not_linked(&c.node));
    ld_list_push_back(&two, &c.node);
    ld_list_push_back(&two, &b.node);
    const int a_only[] = { 1 }, cb[] = { 3, 2 };
    TEST_ASSERT(list_holds(&one, a_only, 1));
    TEST_ASSERT(list_holds(&two, cb, 2));

    ld_list_remove(&one, &a.node);
    ld_list_remove(&one, &a.node);       /* already out: nothing happens */
    TEST_ASSERT(list_holds(&one, NULL, 0));
    TEST_ASSERT(list_holds(&two, cb, 2));
}

/* With two lists of 1 to 5 nodes each, each node of the first is removed
 * from it, at each position: the remove takes none for a node of another
 * list, and leaves the rest of the first, and all of the second, in
 * order. */
static void test_list_remove_at_each_position_beside_another_list(void) {
    enum { MOST = 5 };
    bool all_held = true;
    for (size_t length = 1; length <= MOST; length++) {
        for (size_t other_length = 1; other_length <= MOST; other_length++) {
            for (size_t gone = 0; gone < length; gone++) {
                ld_list list, other;
                ld_list_init(&list);
                ld_list_init(&other);
                test_item items[MOST] = {}, others[MOST] = {};
                int left[MOST], other_values[MOST];
                size_t kept = 0;
                for (size_t i = 0; i < length; i++) {
                    items[i].value = (int)i;
                    ld_list_push_back(&list, &items[i].node);
                    if (i != gone) left[kept++] = (int)i;
                }
                for (size_t i = 0; i < other_length; i++) {
                    others[i].value = 100 + (int)i;
                    other_values[i] = 100 + (int)i;
                    ld_list_push_back(&other, &others[i].node);
                }
                ld_list_remove(&list, &items[gone].node);
                if (!node_not_linked(&items[gone].node)
                    || !list_holds(&list, left, kept)
                    || !list_holds(&other, other_values, other_length)) all_held = false;
            }
        }
    }
    TEST_ASSERT(all_held);
}

/* ld_list_for_each_safe may remove the node it is at. */
static void test_list_for_each_safe_removes_the_node_it_is_at(void) {
    ld_list list;
    ld_list_init(&list);
    test_item items[6] = {};
    for (int i = 0; i < 6; i++) {
        items[i].value = i;
        ld_list_push_back(&list, &items[i].node);
    }
    ld_list_node *pos, *tmp;
    ld_list_for_each_safe(pos, tmp, &list) {
        if (ld_list_entry(pos, test_item, node)->value % 2 == 0) ld_list_remove(&list, pos);
    }
    const int odd[] = { 1, 3, 5 };
    TEST_ASSERT(list_holds(&list, odd, 3));
    for (int i = 0; i < 6; i += 2) TEST_ASSERT(node_not_linked(&items[i].node));
}

/* A list is moved as list.h says: each node popped from the old list and
 * pushed onto one made at the new place. */
static void test_list_moved_by_popping_and_pushing(void) {
    ld_list old_place, new_place;
    ld_list_init(&old_place);
    test_item items[4] = {};
    for (int i = 0; i < 4; i++) {
        items[i].value = i;
        ld_list_push_back(&old_place, &items[i].node);
    }
    ld_list_init(&new_place);
    for (ld_list_node *n; (n = ld_list_pop_front(&old_place)) != NULL;) ld_list_push_back(&new_place, n);
    const int in_order[] = { 0, 1, 2, 3 };
    TEST_ASSERT(list_holds(&new_place, in_order, 4));
    TEST_ASSERT(list_holds(&old_place, NULL, 0));
}

/* ========================================================================
 * The operations the five lacked: the array's ranges and shrink, the
 * map's cursor and shrink, the list's inserts and splice, and the ring's
 * spans and n elements at once
 * ======================================================================== */

/* ===== The array's ranges ===== */

/* Whether arr holds the n uint32_t of want, in order. */
static bool u32_array_is(const ld_array *arr, const uint32_t *want, size_t n) {
    if (ld_array_count(arr) != n) return false;
    for (size_t i = 0; i < n; i++)
        if (*(const uint32_t *)ld_array_get(arr, i) != want[i]) return false;
    return true;
}

/* append adds n elements with one growth at most, doubling from 8 as
 * pushes would, and adds nothing for n of 0. */
static void test_array_append_adds_n_at_once(void) {
    ld_array arr = ld_array_create(sizeof(uint32_t));
    uint32_t src[100];
    for (uint32_t i = 0; i < 100; i++) src[i] = i * 3;
    TEST_ASSERT_OK(ld_array_append(&arr, src, 0));
    TEST_ASSERT_NULL(arr.data);
    TEST_ASSERT_OK(ld_array_append(&arr, src, 5));
    TEST_ASSERT_EQ(arr.capacity, (size_t)8);
    TEST_ASSERT_OK(ld_array_append(&arr, src + 5, 95));
    TEST_ASSERT_EQ(arr.capacity, (size_t)128);
    TEST_ASSERT(u32_array_is(&arr, src, 100));
    ld_array_check(&arr);
    ld_array_destroy(&arr);
}

/* An array of `size`-byte elements, capacity elements filled with
 * distinct bytes, then popped down to count: the bytes past the count are
 * still those it held. */
static bool make_spare_array(ld_array *arr, size_t size, size_t capacity, size_t count) {
    *arr = ld_array_create(size);
    uint8_t element[128];
    for (size_t i = 0; i < capacity; i++) {
        for (size_t b = 0; b < size; b++) element[b] = (uint8_t)(i * 31 + b * 7 + 1);
        if (lc_ptr_is_err(ld_array_push(arr, element))) return false;
    }
    while (ld_array_count(arr) > count)
        if (!ld_array_pop(arr, element)) return false;
    return arr->capacity == capacity;
}

/* Every range of the array's own buffer, its spare capacity included,
 * appended, and inserted at every index, into an array of every count up
 * to its capacity, full or not, so that some grow and move the buffer:
 * each call adds the bytes the range held when it began, where a copy of
 * them would put them. Elements of 4 bytes, and of 67, more than the 64
 * bytes an insert's rotation swaps at a time, in a buffer of 8, the first
 * a growth gives. */
static void ranges_of_its_own_buffer(size_t size, size_t capacity) {
    uint8_t before[128 * 8], want[128 * 16];
    for (size_t count = 0; count <= capacity; count++)
    for (size_t index = 0; index <= count; index++)
    for (size_t off = 0; off < capacity; off++)
    for (size_t n = 1; off + n <= capacity; n++)
    for (int insert = 0; insert < 2; insert++) {
        if (!insert && index != count) continue;   /* append adds at the count */
        ld_array arr;
        TEST_REQUIRE(make_spare_array(&arr, size, capacity, count));
        lc_bytes_copy(before, arr.data, capacity * size);
        size_t w = 0;
        lc_bytes_copy(want, before, index * size);
        w += index * size;
        lc_bytes_copy(want + w, before + off * size, n * size);
        w += n * size;
        lc_bytes_copy(want + w, before + index * size, (count - index) * size);
        w += (count - index) * size;
        const void *range = (const uint8_t *)ld_array_data(&arr) + off * size;
        lc_result r = insert ? ld_array_insert_range(&arr, index, range, n) : ld_array_append(&arr, range, n);
        TEST_ASSERT_OK(r);
        TEST_ASSERT_EQ(ld_array_count(&arr), count + n);
        TEST_ASSERT(lc_bytes_compare(arr.data, want, w) == 0);
        ld_array_check(&arr);
        ld_array_destroy(&arr);
    }
}

static void test_array_ranges_of_its_own_buffer(void) {
    ranges_of_its_own_buffer(sizeof(uint32_t), 8);
    ranges_of_its_own_buffer(67, 8);
}

/* Appending the whole array to itself doubles it, full or not. */
static void test_array_append_of_itself_doubles_it(void) {
    for (uint32_t count = 1; count <= 20; count++) {
        ld_array arr = ld_array_create(sizeof(uint32_t));
        uint32_t want[40];
        for (uint32_t i = 0; i < count; i++) {
            TEST_REQUIRE_PTR_OK(ld_array_push(&arr, &i));
            want[i] = want[count + i] = i;
        }
        TEST_ASSERT_OK(ld_array_append(&arr, ld_array_data(&arr), ld_array_count(&arr)));
        TEST_ASSERT(u32_array_is(&arr, want, 2 * count));
        ld_array_destroy(&arr);
    }
}

/* An insert of a range from outside at the front, in the middle and at
 * the end; a remove of ranges, and of 0 elements at the count. */
static void test_array_insert_and_remove_ranges(void) {
    ld_array arr = ld_array_create(sizeof(uint32_t));
    uint32_t base[6] = { 0, 1, 2, 3, 4, 5 }, add[3] = { 70, 71, 72 };
    TEST_REQUIRE_OK(ld_array_append(&arr, base, 6));
    TEST_ASSERT_OK(ld_array_insert_range(&arr, 0, add, 2));
    TEST_ASSERT_OK(ld_array_insert_range(&arr, 5, add, 3));
    TEST_ASSERT_OK(ld_array_insert_range(&arr, ld_array_count(&arr), add + 2, 1));
    TEST_ASSERT_OK(ld_array_insert_range(&arr, 3, add, 0));
    const uint32_t inserted[12] = { 70, 71, 0, 1, 2, 70, 71, 72, 3, 4, 5, 72 };
    TEST_ASSERT(u32_array_is(&arr, inserted, 12));

    TEST_ASSERT_OK(ld_array_remove_range(&arr, 5, 3));
    TEST_ASSERT_OK(ld_array_remove_range(&arr, 0, 2));
    TEST_ASSERT_OK(ld_array_remove_range(&arr, 6, 1));
    TEST_ASSERT_OK(ld_array_remove_range(&arr, 6, 0));
    TEST_ASSERT(u32_array_is(&arr, base, 6));
    size_t capacity = arr.capacity;
    TEST_ASSERT_OK(ld_array_remove_range(&arr, 0, 6));
    TEST_ASSERT_EQ(ld_array_count(&arr), (size_t)0);
    TEST_ASSERT_EQ(arr.capacity, capacity);   /* the buffer stays */
    ld_array_check(&arr);
    ld_array_destroy(&arr);
}

/* swap_remove moves the last element into the gap, at every index. */
static void test_array_swap_remove_moves_the_last_into_the_gap(void) {
    for (uint32_t index = 0; index < 5; index++) {
        ld_array arr = ld_array_create(sizeof(uint32_t));
        uint32_t base[5] = { 10, 11, 12, 13, 14 }, want[4];
        TEST_REQUIRE_OK(ld_array_append(&arr, base, 5));
        for (uint32_t i = 0; i < 4; i++) want[i] = base[i];
        if (index != 4) want[index] = 14;
        TEST_ASSERT_OK(ld_array_swap_remove(&arr, index));
        TEST_ASSERT(u32_array_is(&arr, want, 4));
        ld_array_destroy(&arr);
    }
}

/* Each refusal leaves the array as it was, and reads nothing of a range
 * that does not fit. */
static bool array_as_it_was(const ld_array *arr, const void *data, size_t count, size_t capacity) {
    return arr->data == data && arr->count == count && arr->capacity == capacity &&
           u32_array_is(arr, (const uint32_t[]){ 0, 1, 2 }, 3);
}

static void test_array_ranges_out_of_range_or_wrapping_are_refused(void) {
    ld_array arr = ld_array_create(sizeof(uint32_t));
    uint32_t three[3] = { 0, 1, 2 };
    TEST_REQUIRE_OK(ld_array_append(&arr, three, 3));
    const void *data = arr.data;
    size_t capacity = arr.capacity;
    uintptr_t base = (uintptr_t)arr.data;

    /* An index past the count, a range past it, and n that wraps index + n. */
    TEST_ASSERT_EQ(ld_array_insert_range(&arr, 4, three, 1).error, (int32_t)LC_ERR_INVAL);
    TEST_ASSERT_EQ(ld_array_insert_range(&arr, 4, three, 0).error, (int32_t)LC_ERR_INVAL);
    TEST_ASSERT_EQ(ld_array_remove_range(&arr, 4, 0).error, (int32_t)LC_ERR_INVAL);
    TEST_ASSERT_EQ(ld_array_remove_range(&arr, 1, 3).error, (int32_t)LC_ERR_INVAL);
    TEST_ASSERT_EQ(ld_array_remove_range(&arr, 1, SIZE_MAX).error, (int32_t)LC_ERR_INVAL);
    TEST_ASSERT_EQ(ld_array_remove_range(&arr, SIZE_MAX, 2).error, (int32_t)LC_ERR_INVAL);
    TEST_ASSERT_EQ(ld_array_swap_remove(&arr, 3).error, (int32_t)LC_ERR_INVAL);
    TEST_ASSERT(array_as_it_was(&arr, data, 3, capacity));

    /* A size that wraps: n * 4 past SIZE_MAX, and bytes past the end of
     * the address space. Neither pointer is read. */
    TEST_ASSERT_EQ(ld_array_append(&arr, three, SIZE_MAX / 4 + 1).error, (int32_t)LC_ERR_INVAL);
    TEST_ASSERT_EQ(ld_array_append(&arr, three, SIZE_MAX).error, (int32_t)LC_ERR_INVAL);
    TEST_ASSERT_EQ(ld_array_insert_range(&arr, 1, three, SIZE_MAX / 2).error, (int32_t)LC_ERR_INVAL);
    const void *top = (const void *)(UINTPTR_MAX - 7);
    TEST_ASSERT_EQ(ld_array_append(&arr, top, 4).error, (int32_t)LC_ERR_INVAL);
    TEST_ASSERT_EQ(ld_array_insert_range(&arr, 0, top, 4).error, (int32_t)LC_ERR_INVAL);
    TEST_ASSERT(array_as_it_was(&arr, data, 3, capacity));

    /* A range across the buffer's start, and across its end. */
    const void *across_start = (const void *)(base - 4);
    const void *across_end = (const void *)(base + (capacity - 1) * 4);
    TEST_ASSERT_EQ(ld_array_append(&arr, across_start, 2).error, (int32_t)LC_ERR_INVAL);
    TEST_ASSERT_EQ(ld_array_insert_range(&arr, 1, across_start, 2).error, (int32_t)LC_ERR_INVAL);
    TEST_ASSERT_EQ(ld_array_append(&arr, across_end, 2).error, (int32_t)LC_ERR_INVAL);
    TEST_ASSERT_EQ(ld_array_insert_range(&arr, 3, across_end, 2).error, (int32_t)LC_ERR_INVAL);
    TEST_ASSERT(array_as_it_was(&arr, data, 3, capacity));

    /* The last element of the buffer alone is the array's own: no refusal. */
    TEST_ASSERT_OK(ld_array_append(&arr, across_end, 1));
    TEST_ASSERT_EQ(ld_array_count(&arr), (size_t)4);
    ld_array_destroy(&arr);

    /* An element size of 0. */
    ld_array zero = ld_array_create(0);
    TEST_ASSERT_EQ(ld_array_append(&zero, three, 1).error, (int32_t)LC_ERR_INVAL);
    TEST_ASSERT_EQ(ld_array_insert_range(&zero, 0, three, 1).error, (int32_t)LC_ERR_INVAL);
    TEST_ASSERT_OK(ld_array_remove_range(&zero, 0, 0));
    TEST_ASSERT_OK(ld_array_shrink(&zero));
    TEST_ASSERT_NULL(zero.data);
    ld_array_check(&zero);
}

/* shrink gives the buffer back down to the count: none for none, the
 * count's size below the capacity, and nothing when they are equal. */
static void test_array_shrink_gives_the_buffer_back(void) {
    ld_array arr = ld_array_create(sizeof(uint32_t));
    TEST_ASSERT_OK(ld_array_shrink(&arr));   /* no buffer */
    TEST_ASSERT_NULL(arr.data);
    uint32_t src[100];
    for (uint32_t i = 0; i < 100; i++) src[i] = i;
    TEST_REQUIRE_OK(ld_array_append(&arr, src, 100));
    TEST_ASSERT_EQ(arr.capacity, (size_t)128);
    TEST_ASSERT_OK(ld_array_remove_range(&arr, 10, 90));
    TEST_ASSERT_OK(ld_array_shrink(&arr));
    TEST_ASSERT_EQ(arr.capacity, (size_t)10);
    TEST_ASSERT(u32_array_is(&arr, src, 10));
    ld_array_check(&arr);

    const void *data = arr.data;   /* full: nothing to give back */
    TEST_ASSERT_OK(ld_array_shrink(&arr));
    TEST_ASSERT(arr.data == data);
    TEST_ASSERT_EQ(arr.capacity, (size_t)10);

    TEST_REQUIRE_PTR_OK(ld_array_push(&arr, &src[10]));   /* grows again, doubling */
    TEST_ASSERT_EQ(arr.capacity, (size_t)20);
    TEST_ASSERT(u32_array_is(&arr, src, 11));

    ld_array_clear(&arr);
    TEST_ASSERT_OK(ld_array_shrink(&arr));   /* empty: no buffer */
    TEST_ASSERT_NULL(arr.data);
    TEST_ASSERT_EQ(arr.capacity, (size_t)0);
    ld_array_check(&arr);
    TEST_REQUIRE_PTR_OK(ld_array_push(&arr, &src[3]));
    TEST_ASSERT_EQ(arr.capacity, (size_t)8);
    ld_array_destroy(&arr);
}

/* ===== The map's cursor ===== */

#define CURSOR_KEYS 300

static const char *cursor_order[CURSOR_KEYS];
static size_t cursor_seen;

static bool collect_key(const char *key, void *value, void *user_data) {
    (void)value, (void)user_data;
    if (cursor_seen < CURSOR_KEYS) cursor_order[cursor_seen] = key;
    cursor_seen++;
    return true;
}

/* The number n of the key "p<n>", in 6 digits, whatever its size. */
static uintptr_t p_key_number(const char *key) {
    uintptr_t n = 0;
    for (size_t i = 1; i < 7; i++) n = n * 10 + (uintptr_t)(key[i] - '0');
    return n;
}

/* A loop of next gives the entries iterate gives, in its order, each with
 * its value; its pass goes on from its first entry to the false that ends
 * it, and next says false again after. */
static void test_hashmap_next_gives_what_iterate_gives(void) {
    ld_hashmap map;
    TEST_REQUIRE(make_pass_map(&map, CURSOR_KEYS));
    cursor_seen = 0;
    ld_hashmap_iterate(&map, collect_key, NULL);
    TEST_REQUIRE_EQ(cursor_seen, (size_t)CURSOR_KEYS);

    ld_hashmap_cursor cursor = {};
    const char *key;
    void *value;
    size_t n = 0;
    while (ld_hashmap_next(&map, &cursor, &key, &value)) {
        TEST_ASSERT_EQ(map.passes, (size_t)1);
        if (n < CURSOR_KEYS) TEST_ASSERT(key == cursor_order[n]);
        TEST_ASSERT(value == (void *)(p_key_number(key) + 1));
        ld_hashmap_check(&map);
        n++;
    }
    TEST_ASSERT_EQ(n, (size_t)CURSOR_KEYS);
    TEST_ASSERT_NULL(key);
    TEST_ASSERT_NULL(value);
    TEST_ASSERT_EQ(map.passes, (size_t)0);
    TEST_ASSERT_EQ(map.pass_slot, SIZE_MAX);
    TEST_ASSERT(!ld_hashmap_next(&map, &cursor, &key, NULL));
    TEST_ASSERT_NULL(key);
    TEST_REQUIRE_OK(ld_hashmap_set(&map, "after", NULL));   /* no pass left going on */
    ld_hashmap_destroy(&map);
}

/* Over an empty map, and one with no table, the first next says false
 * and begins no pass. */
static void test_hashmap_next_over_an_empty_map_begins_no_pass(void) {
    ld_hashmap map = ld_hashmap_create_keyed(reference_key());
    ld_hashmap_cursor cursor = {};
    const char *key = "x";
    TEST_ASSERT(!ld_hashmap_next(&map, &cursor, &key, NULL));
    TEST_ASSERT_NULL(key);
    TEST_ASSERT_EQ(map.passes, (size_t)0);
    TEST_REQUIRE_OK(ld_hashmap_set(&map, "a", NULL));
    TEST_ASSERT(ld_hashmap_remove(&map, "a", NULL));
    ld_hashmap_cursor second = {};
    TEST_ASSERT(!ld_hashmap_next(&map, &second, &key, NULL));
    TEST_ASSERT_EQ(map.passes, (size_t)0);
    ld_hashmap_stop(&map, &second);   /* over: nothing to do */
    ld_hashmap_destroy(&map);
}

/* The loop may remove the key next gave last: the pass still gives every
 * other key once, and none twice, removing every key, or every third. */
static void test_hashmap_next_removing_the_key_given_gives_every_key_once(void) {
    for (uintptr_t every = 1; every <= 3; every += 2) {
        ld_hashmap map;
        TEST_REQUIRE(make_pass_map(&map, CURSOR_KEYS));
        uint8_t seen[CURSOR_KEYS] = {0};
        ld_hashmap_cursor cursor = {};
        const char *key;
        void *value;
        size_t removed = 0;
        while (ld_hashmap_next(&map, &cursor, &key, &value)) {
            uintptr_t n = p_key_number(key);
            TEST_REQUIRE(n < CURSOR_KEYS);
            seen[n]++;
            if (n % every == 0) {
                void *had = NULL;
                TEST_ASSERT(ld_hashmap_remove(&map, key, &had));
                TEST_ASSERT(had == value);
                removed++;
            }
        }
        for (uintptr_t n = 0; n < CURSOR_KEYS; n++) TEST_ASSERT_EQ(seen[n], 1);
        TEST_ASSERT_EQ(ld_hashmap_count(&map), CURSOR_KEYS - removed);
        TEST_ASSERT_EQ(map.passes, (size_t)0);
        ld_hashmap_check(&map);
        ld_hashmap_destroy(&map);
    }
}

/* A new value set for a key the pass has not reached is given with it. */
static void test_hashmap_next_gives_a_new_value_set_ahead(void) {
    ld_hashmap map;
    TEST_REQUIRE(make_pass_map(&map, 50));
    ld_hashmap_cursor cursor = {};
    const char *key;
    void *value;
    char buf[16];
    size_t given = 0, renewed = 0;
    TEST_REQUIRE(ld_hashmap_next(&map, &cursor, &key, &value));
    uintptr_t first = p_key_number(key);
    for (uintptr_t n = 0; n < 50; n++)
        if (n != first) TEST_REQUIRE_OK(ld_hashmap_set(&map, numbered_key(buf, sizeof buf, "p", n), (void *)(1000 + n)));
    do {
        given++;
        if (value == (void *)(1000 + p_key_number(key))) renewed++;
    } while (ld_hashmap_next(&map, &cursor, &key, &value));
    TEST_ASSERT_EQ(given, (size_t)50);
    TEST_ASSERT_EQ(renewed, (size_t)49);
    ld_hashmap_destroy(&map);
}

/* stop ends a pass left early, so the map allows every change again; on
 * a cursor never begun or over it does nothing. */
static void test_hashmap_stop_ends_a_pass_left_early(void) {
    ld_hashmap map;
    TEST_REQUIRE(make_pass_map(&map, 40));
    ld_hashmap_cursor cursor = {};
    const char *key;
    for (int i = 0; i < 10; i++) TEST_REQUIRE(ld_hashmap_next(&map, &cursor, &key, NULL));
    TEST_ASSERT_EQ(map.passes, (size_t)1);
    TEST_ASSERT(map.pass_slot != SIZE_MAX);
    ld_hashmap_stop(&map, &cursor);
    TEST_ASSERT_EQ(map.passes, (size_t)0);
    TEST_ASSERT_EQ(map.pass_slot, SIZE_MAX);
    ld_hashmap_stop(&map, &cursor);
    TEST_ASSERT(!ld_hashmap_next(&map, &cursor, &key, NULL));
    TEST_REQUIRE_OK(ld_hashmap_set(&map, "new", NULL));
    TEST_ASSERT_OK(ld_hashmap_shrink(&map));
    ld_hashmap_cursor never = {};
    ld_hashmap_stop(&map, &never);
    TEST_ASSERT_EQ(map.passes, (size_t)0);
    ld_hashmap_check(&map);
    ld_hashmap_destroy(&map);
}

/* Cursors inside one another each give every entry, and may end in any
 * order; one inside iterate's function that ends before it returns is
 * allowed. */
static size_t inner_given;

static bool loop_a_cursor(const char *key, void *value, void *user_data) {
    (void)key, (void)value;
    ld_hashmap *map = user_data;
    ld_hashmap_cursor cursor = {};
    const char *k;
    while (ld_hashmap_next(map, &cursor, &k, NULL)) inner_given++;
    return false;
}

static void test_hashmap_cursors_inside_one_another(void) {
    ld_hashmap map;
    TEST_REQUIRE(make_pass_map(&map, 30));
    ld_hashmap_cursor outer = {}, inner = {};
    const char *key;
    TEST_REQUIRE(ld_hashmap_next(&map, &outer, &key, NULL));
    size_t given = 0;
    while (ld_hashmap_next(&map, &inner, &key, NULL)) given++;
    TEST_ASSERT_EQ(given, (size_t)30);
    TEST_ASSERT_EQ(map.passes, (size_t)1);

    /* The outer one ends first: the inner one goes on to its end. */
    ld_hashmap_cursor second = {};
    TEST_REQUIRE(ld_hashmap_next(&map, &second, &key, NULL));
    TEST_ASSERT_EQ(map.passes, (size_t)2);
    ld_hashmap_stop(&map, &outer);
    TEST_ASSERT_EQ(map.passes, (size_t)1);
    TEST_ASSERT_EQ(map.pass_slot, SIZE_MAX);
    given = 1;
    while (ld_hashmap_next(&map, &second, &key, NULL)) given++;
    TEST_ASSERT_EQ(given, (size_t)30);
    TEST_ASSERT_EQ(map.passes, (size_t)0);

    inner_given = 0;
    ld_hashmap_iterate(&map, loop_a_cursor, &map);
    TEST_ASSERT_EQ(inner_given, (size_t)30);
    TEST_ASSERT_EQ(map.passes, (size_t)0);
    ld_hashmap_check(&map);
    ld_hashmap_destroy(&map);
}

/* --- What the cursor refuses --- */

static ld_hashmap cursor_map, other_map;
static ld_hashmap_cursor misuse_cursor;

/* cursor_map of 20 keys, and misuse_cursor's pass begun over it. */
static int32_t cursor_setup(void) {
    if (!make_pass_map(&cursor_map, 20)) return MISUSE_STEP_SETUP;
    misuse_cursor = (ld_hashmap_cursor){};
    const char *key;
    return ld_hashmap_next(&cursor_map, &misuse_cursor, &key, NULL) ? 0 : MISUSE_STEP_SETUP;
}

static int32_t set_inside_a_cursor(void) {
    if (cursor_setup() != 0) return MISUSE_STEP_SETUP;
    (void)ld_hashmap_set(&cursor_map, "new", NULL);
    return MISUSE_WENT_ON;
}

static int32_t remove_another_inside_a_cursor(void) {
    if (cursor_setup() != 0) return MISUSE_STEP_SETUP;
    char buf[16];
    uintptr_t given = p_key_number(cursor_map.entries[misuse_cursor.slot].key);
    (void)ld_hashmap_remove(&cursor_map, numbered_key(buf, sizeof buf, "p", (given + 1) % 20), NULL);
    return MISUSE_WENT_ON;
}

static int32_t remove_given_inside_two_cursors(void) {
    if (cursor_setup() != 0) return MISUSE_STEP_SETUP;
    const char *given = cursor_map.entries[misuse_cursor.slot].key, *key;
    ld_hashmap_cursor inner = {};
    if (!ld_hashmap_next(&cursor_map, &inner, &key, NULL)) return MISUSE_STEP_SETUP;
    (void)ld_hashmap_remove(&cursor_map, given, NULL);   /* two passes: none allowed */
    return MISUSE_WENT_ON;
}

static int32_t shrink_inside_a_cursor(void) {
    if (cursor_setup() != 0) return MISUSE_STEP_SETUP;
    (void)ld_hashmap_shrink(&cursor_map);
    return MISUSE_WENT_ON;
}

static bool shrink_in_iterate(const char *key, void *value, void *user_data) {
    (void)key, (void)value, (void)user_data;
    (void)ld_hashmap_shrink(&cursor_map);
    return false;
}

static int32_t shrink_inside_iterate(void) {
    if (!make_pass_map(&cursor_map, 20)) return MISUSE_STEP_SETUP;
    ld_hashmap_iterate(&cursor_map, shrink_in_iterate, NULL);
    return MISUSE_WENT_ON;
}

static int32_t destroy_inside_a_cursor(void) {
    if (cursor_setup() != 0) return MISUSE_STEP_SETUP;
    ld_hashmap_destroy(&cursor_map);
    return MISUSE_WENT_ON;
}

static bool remove_none(const char *key, void *value, void *context) {
    (void)key, (void)value, (void)context;
    return false;
}

static int32_t remove_if_inside_a_cursor(void) {
    if (cursor_setup() != 0) return MISUSE_STEP_SETUP;
    (void)ld_hashmap_remove_if(&cursor_map, remove_none, NULL);
    return MISUSE_WENT_ON;
}

static void test_hashmap_a_change_inside_a_cursor_stops_the_program(void) {
    misuse_expect_panic(set_inside_a_cursor, "ld_hashmap_set");
    misuse_expect_panic(remove_another_inside_a_cursor, "ld_hashmap_remove");
    misuse_expect_panic(remove_given_inside_two_cursors, "ld_hashmap_remove");
    misuse_expect_panic(shrink_inside_a_cursor, "ld_hashmap_shrink");
    misuse_expect_panic(shrink_inside_iterate, "ld_hashmap_shrink");
    misuse_expect_panic(destroy_inside_a_cursor, "ld_hashmap_destroy");
    misuse_expect_panic(remove_if_inside_a_cursor, "ld_hashmap_remove_if");
}

static int32_t next_of_another_map(void) {
    if (cursor_setup() != 0 || !make_pass_map(&other_map, 20)) return MISUSE_STEP_SETUP;
    const char *key;
    (void)ld_hashmap_next(&other_map, &misuse_cursor, &key, NULL);
    return MISUSE_WENT_ON;
}

static int32_t stop_of_another_map(void) {
    if (cursor_setup() != 0 || !make_pass_map(&other_map, 20)) return MISUSE_STEP_SETUP;
    ld_hashmap_stop(&other_map, &misuse_cursor);
    return MISUSE_WENT_ON;
}

static int32_t next_of_a_cursor_never_zeroed(void) {
    if (!make_pass_map(&cursor_map, 20)) return MISUSE_STEP_SETUP;
    ld_hashmap_cursor cursor;
    lc_bytes_fill(&cursor, 0x5a, sizeof cursor);
    const char *key;
    (void)ld_hashmap_next(&cursor_map, &cursor, &key, NULL);
    return MISUSE_WENT_ON;
}

static int32_t next_after_the_map_made_again(void) {
    if (cursor_setup() != 0) return MISUSE_STEP_SETUP;
    cursor_map = ld_hashmap_create_keyed(reference_key());   /* the table leaks: a mistake */
    const char *key;
    (void)ld_hashmap_next(&cursor_map, &misuse_cursor, &key, NULL);
    return MISUSE_WENT_ON;
}

static int32_t next_after_the_generation_moved(void) {
    if (cursor_setup() != 0) return MISUSE_STEP_SETUP;
    cursor_map.generation++;   /* as a path that does not check the passes would */
    const char *key;
    (void)ld_hashmap_next(&cursor_map, &misuse_cursor, &key, NULL);
    return MISUSE_WENT_ON;
}

static void test_hashmap_a_cursor_misused_stops_the_program(void) {
    misuse_expect_panic(next_of_another_map, "ld_hashmap_next");
    misuse_expect_panic(stop_of_another_map, "ld_hashmap_stop");
    misuse_expect_panic(next_of_a_cursor_never_zeroed, "ld_hashmap_next");
    misuse_expect_panic(next_after_the_map_made_again, "ld_hashmap_next");
    misuse_expect_panic(next_after_the_generation_moved, "ld_hashmap_next");
}

/* A cursor begun inside a pass's function and left going on, or one
 * begun outside ended inside it. */
static bool begin_a_cursor(const char *key, void *value, void *user_data) {
    (void)key, (void)value, (void)user_data;
    const char *k;
    (void)ld_hashmap_next(&cursor_map, &misuse_cursor, &k, NULL);
    return false;
}

static void begin_a_cursor_in_clear(void *value) {
    (void)value;
    const char *k;
    (void)ld_hashmap_next(&cursor_map, &misuse_cursor, &k, NULL);
}

static bool stop_the_cursor(const char *key, void *value, void *user_data) {
    (void)key, (void)value, (void)user_data;
    ld_hashmap_stop(&cursor_map, &misuse_cursor);
    return true;
}

static int32_t cursor_left_in_iterate(void) {
    if (!make_pass_map(&cursor_map, 20)) return MISUSE_STEP_SETUP;
    misuse_cursor = (ld_hashmap_cursor){};
    ld_hashmap_iterate(&cursor_map, begin_a_cursor, NULL);
    return MISUSE_WENT_ON;
}

static int32_t cursor_left_in_remove_if(void) {
    if (!make_pass_map(&cursor_map, 20)) return MISUSE_STEP_SETUP;
    misuse_cursor = (ld_hashmap_cursor){};
    (void)ld_hashmap_remove_if(&cursor_map, begin_a_cursor, NULL);
    return MISUSE_WENT_ON;
}

static int32_t cursor_left_in_clear(void) {
    if (!make_pass_map(&cursor_map, 20)) return MISUSE_STEP_SETUP;
    misuse_cursor = (ld_hashmap_cursor){};
    ld_hashmap_clear(&cursor_map, begin_a_cursor_in_clear);
    return MISUSE_WENT_ON;
}

static int32_t cursor_ended_in_iterate(void) {
    if (cursor_setup() != 0) return MISUSE_STEP_SETUP;
    ld_hashmap_iterate(&cursor_map, stop_the_cursor, NULL);
    return MISUSE_WENT_ON;
}

static void test_hashmap_a_pass_left_going_on_in_a_function_stops_the_program(void) {
    misuse_expect_panic(cursor_left_in_iterate, "ld_hashmap_iterate");
    misuse_expect_panic(cursor_left_in_remove_if, "ld_hashmap_remove_if");
    misuse_expect_panic(cursor_left_in_clear, "ld_hashmap_clear");
    misuse_expect_panic(cursor_ended_in_iterate, "ld_hashmap_iterate");
}

/* ===== The map's shrink ===== */

/* The keys "p<n>", n from first up to end, that map does not hold with
 * the value n + 1. */
static size_t pass_keys_missing(const ld_hashmap *map, uintptr_t first, uintptr_t end) {
    char buf[16];
    size_t missing = 0;
    for (uintptr_t n = first; n < end; n++) {
        void *value = NULL;
        missing += !ld_hashmap_find(map, numbered_key(buf, sizeof buf, "p", n), &value) || value != (void *)(n + 1);
    }
    return missing;
}

static bool count_an_entry(const char *key, void *value, void *user_data) {
    (void)key, (void)value;
    (*(size_t *)user_data)++;
    return true;
}

/* After most keys are removed, a shrink gives the table back down to the
 * smallest that holds the rest, which keep their values; the key, the
 * caller's here, stays; the generation moves on; and the map grows again
 * from there. */
static void test_hashmap_shrink_gives_the_table_back(void) {
    ld_hashmap map;
    TEST_REQUIRE(make_pass_map(&map, 1000));
    TEST_ASSERT_EQ(map.capacity, (size_t)2048);
    char buf[16];
    for (uintptr_t n = 10; n < 1000; n++) TEST_REQUIRE(ld_hashmap_remove(&map, numbered_key(buf, sizeof buf, "p", n), NULL));
    TEST_ASSERT_EQ(map.capacity, (size_t)2048);   /* removals keep it */
    uint8_t key[16];
    lc_bytes_copy(key, map.hash_key, 16);
    uint64_t generation = map.generation;
    TEST_ASSERT_OK(ld_hashmap_shrink(&map));
    TEST_ASSERT_EQ(map.capacity, (size_t)16);
    TEST_ASSERT_EQ(ld_hashmap_count(&map), (size_t)10);
    TEST_ASSERT_EQ(pass_keys_missing(&map, 0, 10), (size_t)0);
    TEST_ASSERT(lc_bytes_compare(map.hash_key, key, 16) == 0);
    TEST_ASSERT(map.generation != generation);
    size_t walked = 0;
    ld_hashmap_iterate(&map, count_an_entry, &walked);
    TEST_ASSERT_EQ(walked, (size_t)10);
    ld_hashmap_check(&map);

    for (uintptr_t n = 10; n < 100; n++)   /* and grows again from there */
        TEST_REQUIRE_OK(ld_hashmap_set(&map, numbered_key(buf, sizeof buf, "p", n), (void *)(n + 1)));
    TEST_ASSERT_EQ(map.capacity, (size_t)256);
    TEST_ASSERT_EQ(pass_keys_missing(&map, 0, 100), (size_t)0);
    ld_hashmap_check(&map);
    ld_hashmap_destroy(&map);
}

/* The table a shrink makes is the smallest that holds the entries no more
 * than 3/4 full: 12 in 16 slots, 13 in 32, 96 in 128 and 97 in 256; and a
 * table that is that already is kept as it is. */
static void test_hashmap_shrink_makes_the_smallest_table(void) {
    static const struct { uintptr_t count; size_t slots; } fits[] = {
        { 1, 16 }, { 12, 16 }, { 13, 32 }, { 24, 32 }, { 25, 64 }, { 96, 128 }, { 97, 256 },
    };
    char buf[16];
    for (size_t f = 0; f < sizeof fits / sizeof fits[0]; f++) {
        ld_hashmap map;
        TEST_REQUIRE(make_pass_map(&map, 800));
        for (uintptr_t n = fits[f].count; n < 800; n++)
            TEST_REQUIRE(ld_hashmap_remove(&map, numbered_key(buf, sizeof buf, "p", n), NULL));
        TEST_ASSERT_OK(ld_hashmap_shrink(&map));
        TEST_ASSERT_EQ(map.capacity, fits[f].slots);
        TEST_ASSERT_EQ(pass_keys_missing(&map, 0, fits[f].count), (size_t)0);
        ld_hashmap_check(&map);
        const ld_hashmap_entry *entries = map.entries;
        uint64_t generation = map.generation;
        TEST_ASSERT_OK(ld_hashmap_shrink(&map));   /* nothing smaller */
        TEST_ASSERT(map.entries == entries);
        TEST_ASSERT_EQ(map.generation, generation);
        ld_hashmap_destroy(&map);
    }
}

/* With no entries a shrink frees the table and keeps the key: the next
 * set allocates a table of 16 and places its key as the key says. A map
 * with no table has nothing to give back. */
static void test_hashmap_shrink_of_no_entries_frees_the_table(void) {
    ld_hashmap map = ld_hashmap_create();
    TEST_ASSERT_OK(ld_hashmap_shrink(&map));   /* no table */
    TEST_ASSERT_NULL(map.entries);
    TEST_REQUIRE_OK(ld_hashmap_set(&map, "a", (void *)1));
    TEST_REQUIRE_OK(ld_hashmap_set(&map, "b", (void *)2));
    uint8_t key[16];
    lc_bytes_copy(key, map.hash_key, 16);
    ld_hashmap_clear(&map, NULL);
    TEST_ASSERT_OK(ld_hashmap_shrink(&map));
    TEST_ASSERT_NULL(map.entries);
    TEST_ASSERT_EQ(map.capacity, (size_t)0);
    TEST_ASSERT(map.keyed);
    TEST_ASSERT(lc_bytes_compare(map.hash_key, key, 16) == 0);
    ld_hashmap_check(&map);
    TEST_REQUIRE_OK(ld_hashmap_set(&map, "a", (void *)3));
    TEST_ASSERT_EQ(map.capacity, (size_t)16);
    TEST_ASSERT(lc_bytes_compare(map.hash_key, key, 16) == 0);   /* no new key taken */
    void *value;
    TEST_ASSERT(ld_hashmap_find(&map, "a", &value) && value == (void *)3);
    ld_hashmap_destroy(&map);
}

/* ===== The list's inserts and splice ===== */

/* Whether list holds the items of the values want, in order, linked both
 * ways, with its count. */
static bool list_is(const ld_list *list, const int *want, size_t n) {
    if (ld_list_count(list) != n) return false;
    size_t i = 0;
    const ld_list_node *node;
    ld_list_for_each(node, list) {
        if (i >= n || ld_list_entry(node, test_item, node)->value != want[i]) return false;
        i++;
    }
    ld_list_check(list);
    return i == n;
}

static void test_list_insert_before_and_after_a_node(void) {
    ld_list list;
    ld_list_init(&list);
    test_item items[7];
    for (int i = 0; i < 7; i++) {
        items[i].value = i;
        ld_list_node_init(&items[i].node);
    }
    ld_list_push_back(&list, &items[0].node);
    ld_list_insert_after(&list, &items[0].node, &items[2].node);     /* 0 2 */
    ld_list_insert_before(&list, &items[2].node, &items[1].node);    /* 0 1 2 */
    ld_list_insert_before(&list, &items[0].node, &items[3].node);    /* 3 0 1 2 */
    ld_list_insert_after(&list, &items[2].node, &items[4].node);     /* 3 0 1 2 4 */
    ld_list_insert_after(&list, &items[0].node, &items[5].node);     /* 3 0 5 1 2 4 */
    TEST_ASSERT(list_is(&list, (const int[]){ 3, 0, 5, 1, 2, 4 }, 6));
    TEST_ASSERT(ld_list_front(&list) == &items[3].node);
    TEST_ASSERT(ld_list_back(&list) == &items[4].node);
    ld_list_remove(&list, &items[5].node);
    ld_list_insert_before(&list, &items[4].node, &items[5].node);    /* 3 0 1 2 5 4 */
    TEST_ASSERT(list_is(&list, (const int[]){ 3, 0, 1, 2, 5, 4 }, 6));
}

/* A splice moves every node of the other list, in order, to the back, to
 * the front, by ld_list_front, or before a node; the other list is left
 * empty and may be used again; an empty one moves nothing. */
static void test_list_splice_moves_a_whole_list(void) {
    ld_list list, other;
    test_item items[10];
    for (int i = 0; i < 10; i++) items[i].value = i;
    for (int round = 0; round < 4; round++) {
        ld_list_init(&list);
        ld_list_init(&other);
        for (int i = 0; i < 10; i++) ld_list_node_init(&items[i].node);
        for (int i = 0; i < 3; i++) ld_list_push_back(&list, &items[i].node);
        for (int i = 3; i < 5; i++) ld_list_push_back(&other, &items[i].node);
        switch (round) {
        case 0:
            ld_list_splice(&list, NULL, &other);
            TEST_ASSERT(list_is(&list, (const int[]){ 0, 1, 2, 3, 4 }, 5));
            break;
        case 1:
            ld_list_splice(&list, ld_list_front(&list), &other);
            TEST_ASSERT(list_is(&list, (const int[]){ 3, 4, 0, 1, 2 }, 5));
            break;
        case 2:
            ld_list_splice(&list, &items[2].node, &other);
            TEST_ASSERT(list_is(&list, (const int[]){ 0, 1, 3, 4, 2 }, 5));
            break;
        case 3:
            ld_list_splice(&other, ld_list_front(&other), &list);   /* into the other */
            TEST_ASSERT(list_is(&other, (const int[]){ 0, 1, 2, 3, 4 }, 5));
            TEST_ASSERT(list_is(&list, NULL, 0));
            ld_list_splice(&list, ld_list_front(&list), &other);   /* into an empty one */
            TEST_ASSERT(list_is(&list, (const int[]){ 0, 1, 2, 3, 4 }, 5));
            break;
        }
        TEST_ASSERT(list_is(&other, NULL, 0));
        ld_list_splice(&list, NULL, &other);   /* empty: nothing moves */
        TEST_ASSERT_EQ(ld_list_count(&list), (size_t)5);
        ld_list_push_back(&other, &items[9].node);   /* used again */
        TEST_ASSERT(list_is(&other, (const int[]){ 9 }, 1));
    }
}

/* --- What the inserts and the splice refuse --- */

static ld_list misuse_list, misuse_other;
static test_item misuse_items[8];

/* misuse_list of items 0 to 3, misuse_other of items 4 and 5, and items
 * 6 and 7 not linked. */
static void list_misuse_setup(void) {
    ld_list_init(&misuse_list);
    ld_list_init(&misuse_other);
    for (int i = 0; i < 8; i++) {
        misuse_items[i].value = i;
        ld_list_node_init(&misuse_items[i].node);
    }
    for (int i = 0; i < 4; i++) ld_list_push_back(&misuse_list, &misuse_items[i].node);
    for (int i = 4; i < 6; i++) ld_list_push_back(&misuse_other, &misuse_items[i].node);
}

static int32_t insert_before_a_linked_node(void) {
    list_misuse_setup();
    ld_list_insert_before(&misuse_list, &misuse_items[1].node, &misuse_items[4].node);
    return MISUSE_WENT_ON;
}

static int32_t insert_after_a_linked_node(void) {
    list_misuse_setup();
    ld_list_insert_after(&misuse_list, &misuse_items[1].node, &misuse_items[2].node);
    return MISUSE_WENT_ON;
}

static int32_t insert_before_a_node_not_linked(void) {
    list_misuse_setup();
    ld_list_insert_before(&misuse_list, &misuse_items[6].node, &misuse_items[7].node);
    return MISUSE_WENT_ON;
}

static int32_t insert_after_the_head(void) {
    list_misuse_setup();
    ld_list_insert_after(&misuse_list, &misuse_list.head, &misuse_items[7].node);
    return MISUSE_WENT_ON;
}

static int32_t insert_before_a_broken_link(void) {
    list_misuse_setup();
    misuse_items[0].node.next = &misuse_items[3].node;   /* 1 no longer follows 0 */
    ld_list_insert_before(&misuse_list, &misuse_items[1].node, &misuse_items[7].node);
    return MISUSE_WENT_ON;
}

static int32_t insert_after_a_node_of_another_list(void) {
    list_misuse_setup();
    misuse_items[6].node = (ld_list_node){};
    ld_list_push_back(&misuse_other, &misuse_items[6].node);   /* other: 4 5 6, 5 in its middle */
    ld_list_remove(&misuse_list, &misuse_items[3].node);       /* list: 0 1 2 */
    ld_list_remove(&misuse_list, &misuse_items[2].node);       /* list: 0 1, fewer than 3 */
    ld_list_insert_after(&misuse_list, &misuse_items[5].node, &misuse_items[7].node);
    return MISUSE_WENT_ON;
}

static void test_list_inserts_refuse_a_bad_node_or_position(void) {
    misuse_expect_panic(insert_before_a_linked_node, "ld_list_insert_before");
    misuse_expect_panic(insert_after_a_linked_node, "ld_list_insert_after");
    misuse_expect_panic(insert_before_a_node_not_linked, "ld_list_insert_before");
    misuse_expect_panic(insert_after_the_head, "ld_list_insert_after");
    misuse_expect_panic(insert_before_a_broken_link, "ld_list_insert_before");
    misuse_expect_panic(insert_after_a_node_of_another_list, "ld_list_insert_after");
}

static int32_t splice_into_itself(void) {
    list_misuse_setup();
    ld_list_splice(&misuse_list, NULL, &misuse_list);
    return MISUSE_WENT_ON;
}

static int32_t splice_before_a_node_of_the_other(void) {
    list_misuse_setup();
    for (int i = 0; i < 2; i++) ld_list_push_back(&misuse_other, &misuse_items[6 + i].node);   /* other: 4 5 6 7 */
    ld_list_splice(&misuse_list, &misuse_items[4].node, &misuse_other);   /* its first */
    return MISUSE_WENT_ON;
}

static int32_t splice_of_a_copy(void) {
    list_misuse_setup();
    ld_list copy = misuse_other;   /* its nodes link back to misuse_other */
    ld_list_splice(&misuse_list, NULL, &copy);
    return MISUSE_WENT_ON;
}

static int32_t splice_into_a_copy(void) {
    list_misuse_setup();
    ld_list copy = misuse_list;
    ld_list_splice(&copy, NULL, &misuse_other);
    return MISUSE_WENT_ON;
}

static int32_t splice_before_a_node_not_linked(void) {
    list_misuse_setup();
    ld_list_splice(&misuse_list, &misuse_items[7].node, &misuse_other);
    return MISUSE_WENT_ON;
}

static void test_list_splice_refuses_a_bad_list_or_position(void) {
    misuse_expect_panic(splice_into_itself, "ld_list_splice");
    misuse_expect_panic(splice_before_a_node_of_the_other, "ld_list_splice");
    misuse_expect_panic(splice_of_a_copy, "ld_list_splice");
    misuse_expect_panic(splice_into_a_copy, "ld_list_splice");
    misuse_expect_panic(splice_before_a_node_not_linked, "ld_list_splice");
}

/* ===== The ring's spans and n elements ===== */

/* push_n pushes what fits and says how many, pop_n pops what there is,
 * both in order and round the end of the buffer. */
static void test_ringbuf_push_n_and_pop_n(void) {
    ld_ringbuf ring;
    TEST_REQUIRE_OK(ld_ringbuf_init(&ring, sizeof(uint32_t), 8));
    uint32_t in[20], out[20] = {0};
    for (uint32_t i = 0; i < 20; i++) in[i] = 100 + i;
    lc_result r = ld_ringbuf_push_n(&ring, in, 5);   /* tail 5 */
    TEST_ASSERT_OK(r);
    TEST_ASSERT_EQ(r.value, 5);
    r = ld_ringbuf_pop_n(&ring, out, 3);   /* head 3 */
    TEST_ASSERT_EQ(r.value, 3);
    r = ld_ringbuf_push_n(&ring, in + 5, 9);   /* room for 6, round the end */
    TEST_ASSERT_OK(r);
    TEST_ASSERT_EQ(r.value, 6);
    r = ld_ringbuf_push_n(&ring, in + 11, 1);
    TEST_ASSERT_OK(r);
    TEST_ASSERT_EQ(r.value, 0);   /* full */
    r = ld_ringbuf_pop_n(&ring, out + 3, 20);   /* 8, round the end */
    TEST_ASSERT_EQ(r.value, 8);
    for (uint32_t i = 0; i < 11; i++) TEST_ASSERT_EQ(out[i], in[i]);
    r = ld_ringbuf_pop_n(&ring, out, 4);
    TEST_ASSERT_OK(r);
    TEST_ASSERT_EQ(r.value, 0);   /* empty */
    TEST_ASSERT_EQ(ld_ringbuf_push_n(&ring, in, 0).value, 0);
    ld_ringbuf_check(&ring);
    ld_ringbuf_destroy(&ring);

    ld_ringbuf none = {};
    r = ld_ringbuf_pop_n(&none, out, 4);   /* no buffer: none to pop */
    TEST_ASSERT_OK(r);
    TEST_ASSERT_EQ(r.value, 0);
}

/* A count whose size in bytes wraps is refused, and moves nothing. */
static void test_ringbuf_n_whose_size_wraps_is_refused(void) {
    ld_ringbuf ring;
    TEST_REQUIRE_OK(ld_ringbuf_init(&ring, sizeof(uint32_t), 8));
    uint32_t in[4] = { 1, 2, 3, 4 }, out[4] = {0};
    TEST_REQUIRE_EQ(ld_ringbuf_push_n(&ring, in, 2).value, 2);
    TEST_ASSERT_EQ(ld_ringbuf_push_n(&ring, in, SIZE_MAX / 4 + 1).error, (int32_t)LC_ERR_INVAL);
    TEST_ASSERT_EQ(ld_ringbuf_push_n(&ring, in, SIZE_MAX).error, (int32_t)LC_ERR_INVAL);
    TEST_ASSERT_EQ(ld_ringbuf_pop_n(&ring, out, SIZE_MAX / 2).error, (int32_t)LC_ERR_INVAL);
    TEST_ASSERT_EQ(ld_ringbuf_count(&ring), (size_t)2);
    TEST_ASSERT_EQ(out[0], 0u);
    ld_ringbuf_destroy(&ring);
}

/* reserve gives the free slots from the tail to the end of the buffer,
 * commit counts what was written there; peek_span gives the elements from
 * the head to the end, release frees what was read: each agrees with push
 * and pop, round the end of the buffer. */
static void test_ringbuf_spans_write_and_read_in_place(void) {
    ld_ringbuf ring;
    TEST_REQUIRE_OK(ld_ringbuf_init(&ring, sizeof(uint32_t), 8));
    size_t count = 99;
    uint32_t *span = ld_ringbuf_reserve(&ring, &count);
    TEST_ASSERT_EQ(count, (size_t)8);
    TEST_ASSERT(span == (uint32_t *)ring.data);
    for (uint32_t i = 0; i < 3; i++) span[i] = 10 + i;
    TEST_ASSERT(ld_ringbuf_peek_span(&ring, &count) == NULL);   /* not committed */
    TEST_ASSERT_EQ(count, (size_t)0);
    ld_ringbuf_commit(&ring, 3);
    TEST_ASSERT_EQ(ld_ringbuf_count(&ring), (size_t)3);
    span = ld_ringbuf_reserve(&ring, &count);
    TEST_ASSERT_EQ(count, (size_t)5);
    TEST_ASSERT(span == (uint32_t *)ring.data + 3);
    for (uint32_t i = 0; i < 5; i++) span[i] = 13 + i;
    ld_ringbuf_commit(&ring, 5);
    TEST_ASSERT(ld_ringbuf_reserve(&ring, &count) == NULL);   /* full */
    TEST_ASSERT_EQ(count, (size_t)0);
    ld_ringbuf_commit(&ring, 0);

    uint32_t v;
    for (uint32_t i = 0; i < 6; i++) {   /* head 6 */
        TEST_REQUIRE(ld_ringbuf_pop(&ring, &v));
        TEST_ASSERT_EQ(v, 10 + i);
    }
    span = ld_ringbuf_reserve(&ring, &count);   /* tail 8: slot 0, 6 free */
    TEST_ASSERT_EQ(count, (size_t)6);
    TEST_ASSERT(span == (uint32_t *)ring.data);
    for (uint32_t i = 0; i < 4; i++) span[i] = 18 + i;
    ld_ringbuf_commit(&ring, 4);   /* tail 12 */

    const uint32_t *read = ld_ringbuf_peek_span(&ring, &count);   /* head 6: to the end */
    TEST_ASSERT_EQ(count, (size_t)2);
    TEST_ASSERT_EQ(read[0], 16u);
    TEST_ASSERT_EQ(read[1], 17u);
    ld_ringbuf_release(&ring, 1);
    read = ld_ringbuf_peek_span(&ring, &count);
    TEST_ASSERT_EQ(count, (size_t)1);
    TEST_ASSERT_EQ(read[0], 17u);
    ld_ringbuf_release(&ring, 1);   /* head 8: round to slot 0 */
    read = ld_ringbuf_peek_span(&ring, &count);
    TEST_ASSERT_EQ(count, (size_t)4);
    for (uint32_t i = 0; i < 4; i++) TEST_ASSERT_EQ(read[i], 18 + i);
    ld_ringbuf_release(&ring, 0);
    TEST_ASSERT(ld_ringbuf_pop(&ring, &v));
    TEST_ASSERT_EQ(v, 18u);
    ld_ringbuf_release(&ring, 3);
    TEST_ASSERT(ld_ringbuf_is_empty(&ring));
    TEST_ASSERT(ld_ringbuf_peek_span(&ring, &count) == NULL);
    ld_ringbuf_check(&ring);
    ld_ringbuf_destroy(&ring);

    ld_ringbuf none = {};
    TEST_ASSERT(ld_ringbuf_peek_span(&none, &count) == NULL);
    TEST_ASSERT_EQ(count, (size_t)0);
    ld_ringbuf_release(&none, 0);
    ld_ringbuf_check(&none);
}

/* --- What the spans refuse: traps, with no system call --- */

static ld_ringbuf misuse_ring;

/* misuse_ring of 8 slots, with 6 elements from slot 4 on: the producer's
 * span is the 2 slots 2 and 3, the consumer's the 4 elements of slots 4
 * to 7. */
static int32_t ring_misuse_setup(void) {
    if (lc_is_err(ld_ringbuf_init(&misuse_ring, sizeof(uint32_t), 8))) return MISUSE_STEP_SETUP;
    uint32_t v[8] = {0};
    if (ld_ringbuf_push_n(&misuse_ring, v, 4).value != 4) return MISUSE_STEP_SETUP;
    if (ld_ringbuf_pop_n(&misuse_ring, v, 4).value != 4) return MISUSE_STEP_SETUP;
    if (ld_ringbuf_push_n(&misuse_ring, v, 6).value != 6) return MISUSE_STEP_SETUP;
    return 0;
}

static int32_t commit_past_the_span(void) {
    if (ring_misuse_setup() != 0) return MISUSE_STEP_SETUP;
    ld_ringbuf_commit(&misuse_ring, 3);
    return MISUSE_WENT_ON;
}

static int32_t commit_a_failed_read(void) {
    if (ring_misuse_setup() != 0) return MISUSE_STEP_SETUP;
    int64_t got = -1;   /* a read that failed */
    ld_ringbuf_commit(&misuse_ring, (size_t)got);
    return MISUSE_WENT_ON;
}

static int32_t release_past_the_span(void) {
    if (ring_misuse_setup() != 0) return MISUSE_STEP_SETUP;
    ld_ringbuf_release(&misuse_ring, 5);   /* 6 held, but 4 before the end */
    return MISUSE_WENT_ON;
}

static int32_t release_of_an_empty_ring(void) {
    if (lc_is_err(ld_ringbuf_init(&misuse_ring, sizeof(uint32_t), 8))) return MISUSE_STEP_SETUP;
    ld_ringbuf_release(&misuse_ring, 1);
    return MISUSE_WENT_ON;
}

static int32_t reserve_without_a_buffer(void) {
    misuse_ring = (ld_ringbuf){};
    size_t count;
    (void)ld_ringbuf_reserve(&misuse_ring, &count);
    return MISUSE_WENT_ON;
}

static int32_t commit_without_a_buffer(void) {
    misuse_ring = (ld_ringbuf){};
    ld_ringbuf_commit(&misuse_ring, 0);
    return MISUSE_WENT_ON;
}

static int32_t push_n_without_a_buffer(void) {
    misuse_ring = (ld_ringbuf){};
    uint32_t v = 1;
    (void)ld_ringbuf_push_n(&misuse_ring, &v, 1);
    return MISUSE_WENT_ON;
}

static void test_ringbuf_spans_past_their_end_trap(void) {
    misuse_expect_trap(commit_past_the_span, "ld_ringbuf_commit");
    misuse_expect_trap(commit_a_failed_read, "ld_ringbuf_commit");
    misuse_expect_trap(release_past_the_span, "ld_ringbuf_release");
    misuse_expect_trap(release_of_an_empty_ring, "ld_ringbuf_release");
    misuse_expect_trap(reserve_without_a_buffer, "ld_ringbuf_reserve");
    misuse_expect_trap(commit_without_a_buffer, "ld_ringbuf_commit");
    misuse_expect_trap(push_n_without_a_buffer, "ld_ringbuf_push_n");
}

/* ===== The spans and n elements across threads =====
 *
 * As test_ringbuf_spsc_concurrent, with the producer writing in place,
 * through reserve and commit, and pushing n at a time, by turns, and the
 * consumer reading in place, through peek_span and release, and popping n
 * at a time: every number arrives once, in order, with what was written
 * into its slot before the commit that counted it. Spans and counts of
 * every size from 1 to the capacity are taken, so commits and releases of
 * part of a span, and spans cut by the end of the buffer, come often.
 * Run again with a limit on the count below the capacity, the producer
 * never sees the ring hold more than the limit, nor a span longer than its
 * room under it.
 */
#define SPAN_N 200000
static ld_ringbuf span_ring;
static atomic_bool span_over_limit;

static int32_t span_producer(void *arg) {
    (void)arg;
    uint32_t next = 0, chunk[16];
    for (uint32_t turn = 0; next < SPAN_N; turn++) {
        size_t want = 1 + turn % 13;
        if (want > SPAN_N - next) want = SPAN_N - next;
        if (turn % 2 == 0) {
            size_t count;
            uint32_t *span = ld_ringbuf_reserve(&span_ring, &count);
            if (ld_ringbuf_count(&span_ring) + count > span_ring.max_count)
                atomic_store(&span_over_limit, true);
            if (count > want) count = want;
            for (size_t i = 0; i < count; i++) span[i] = next + (uint32_t)i;
            ld_ringbuf_commit(&span_ring, count);
            next += (uint32_t)count;
        } else {
            for (size_t i = 0; i < want; i++) chunk[i] = next + (uint32_t)i;
            lc_result r = ld_ringbuf_push_n(&span_ring, chunk, want);
            next += (uint32_t)r.value;
        }
        /* The producer's count is never below what the ring holds, as
         * the head it reads is never ahead of the consumer's. */
        if (ld_ringbuf_count(&span_ring) > span_ring.max_count) atomic_store(&span_over_limit, true);
    }
    return 0;
}

static void spans_across_threads(ld_limits limits) {
    TEST_REQUIRE_OK(ld_ringbuf_init_with(&span_ring, sizeof(uint32_t), 16, lc_allocator_heap(), limits));
    atomic_store(&span_over_limit, false);
    lc_thread prod;
    TEST_REQUIRE_OK(lc_thread_create(&prod, span_producer, NULL));
    uint32_t expected = 0, chunk[16];
    bool in_order = true;
    for (uint32_t turn = 0; expected < SPAN_N; turn++) {
        size_t want = 1 + turn % 11;
        if (turn % 2 == 0) {
            size_t count;
            const uint32_t *span = ld_ringbuf_peek_span(&span_ring, &count);
            if (count > want) count = want;
            for (size_t i = 0; i < count; i++) in_order &= span[i] == expected + (uint32_t)i;
            ld_ringbuf_release(&span_ring, count);
            expected += (uint32_t)count;
        } else {
            lc_result r = ld_ringbuf_pop_n(&span_ring, chunk, want);
            for (int64_t i = 0; i < r.value; i++) in_order &= chunk[i] == expected + (uint32_t)i;
            expected += (uint32_t)r.value;
        }
    }
    lc_thread_join(&prod);
    TEST_ASSERT(in_order);
    TEST_ASSERT(!atomic_load(&span_over_limit));
    TEST_ASSERT_EQ(expected, (uint32_t)SPAN_N);
    TEST_ASSERT(ld_ringbuf_is_empty(&span_ring));
    ld_ringbuf_destroy(&span_ring);
}

static void test_ringbuf_spans_across_threads(void) {
    spans_across_threads(LD_LIMITS_NONE);
}

static void test_ringbuf_spans_across_threads_under_a_limit(void) {
    spans_across_threads((ld_limits){ .max_count = 5, .max_bytes = LD_NO_LIMIT });
}


/* ========================================================================
 * The limits (<lightdata/limits.h>)
 * ======================================================================== */

static ld_limits limits_of(size_t max_count, size_t max_bytes) {
    return (ld_limits){ .max_count = max_count, .max_bytes = max_bytes };
}

static bool is_error(lc_result r, int32_t error) {
    return lc_is_err(r) && r.error == error;
}

static bool is_error_ptr(lc_result_ptr r, int32_t error) {
    return lc_ptr_is_err(r) && r.error == error;
}

/* Whether elements 0 to count - 1 of arr hold 0 to count - 1. */
static bool array_holds_0_to(const ld_array *arr, uint32_t count) {
    if (ld_array_count(arr) != count) return false;
    for (uint32_t i = 0; i < count; i++)
        if (*(const uint32_t *)ld_array_get(arr, i) != i) return false;
    return true;
}

/* --- The array --- */

/* LD_LIMITS_NONE is the array of ld_array_create: the same capacities,
 * doubling from 8, and the same calls succeed. */
static void test_array_with_no_limits_grows_as_before(void) {
    ld_array plain = ld_array_create(sizeof(uint32_t));
    ld_array limited = ld_array_create_with(sizeof(uint32_t), lc_allocator_heap(), LD_LIMITS_NONE);
    TEST_ASSERT_EQ(limited.max_count, LD_NO_LIMIT);
    TEST_ASSERT_EQ(limited.max_bytes, LD_NO_LIMIT);
    TEST_ASSERT_EQ(plain.max_count, LD_NO_LIMIT);
    TEST_ASSERT_EQ(plain.max_bytes, LD_NO_LIMIT);
    for (uint32_t i = 0; i < 1000; i++) {
        TEST_REQUIRE_PTR_OK(ld_array_push(&plain, &i));
        TEST_REQUIRE_PTR_OK(ld_array_push(&limited, &i));
        TEST_REQUIRE_EQ(plain.capacity, limited.capacity);
    }
    TEST_ASSERT_EQ(limited.capacity, (size_t)1024);
    TEST_ASSERT_OK(ld_array_reserve(&limited, 5000));
    TEST_ASSERT_EQ(limited.capacity, (size_t)8192);
    ld_array_check(&limited);
    ld_array_destroy(&plain);
    ld_array_destroy(&limited);
}

/* A limit of 10 elements: growth, which doubles, stops at 10, not 16; and
 * then each call that would hold an eleventh, push, insert, append,
 * insert_range and reserve, fails with LC_ERR_NOSPC and leaves the array
 * as it was, its buffer where it was. One removed, a push succeeds again. */
static void test_array_limit_on_the_count_refuses_each_growth_past_it(void) {
    ld_array arr = ld_array_create_with(sizeof(uint32_t), lc_allocator_heap(), limits_of(10, LD_NO_LIMIT));
    for (uint32_t i = 0; i < 10; i++) TEST_REQUIRE_PTR_OK(ld_array_push(&arr, &i));
    TEST_ASSERT_EQ(arr.capacity, (size_t)10);
    void *buffer = arr.data;
    uint32_t more[3] = { 10, 11, 12 };
    TEST_ASSERT(is_error_ptr(ld_array_push(&arr, &more[0]), LC_ERR_NOSPC));
    TEST_ASSERT(is_error_ptr(ld_array_insert(&arr, 0, &more[0]), LC_ERR_NOSPC));
    TEST_ASSERT(is_error(ld_array_append(&arr, more, 1), LC_ERR_NOSPC));
    TEST_ASSERT(is_error(ld_array_insert_range(&arr, 3, more, 3), LC_ERR_NOSPC));
    TEST_ASSERT(is_error(ld_array_reserve(&arr, 11), LC_ERR_NOSPC));
    TEST_ASSERT(array_holds_0_to(&arr, 10));
    TEST_ASSERT_EQ(arr.capacity, (size_t)10);
    TEST_ASSERT(arr.data == buffer);
    TEST_ASSERT_OK(ld_array_reserve(&arr, 10));
    TEST_ASSERT_OK(ld_array_append(&arr, more, 0));
    ld_array_check(&arr);

    uint32_t last;
    TEST_ASSERT(ld_array_pop(&arr, &last));
    TEST_ASSERT_PTR_OK(ld_array_push(&arr, &last));
    TEST_ASSERT(array_holds_0_to(&arr, 10));

    /* An append that would take it past the limit from below. */
    TEST_ASSERT_OK(ld_array_remove_range(&arr, 8, 2));
    TEST_ASSERT(is_error(ld_array_append(&arr, more, 3), LC_ERR_NOSPC));
    TEST_ASSERT(array_holds_0_to(&arr, 8));
    ld_array_destroy(&arr);
}

/* A limit of 50 bytes on elements of 4: the buffer grows to 12 elements,
 * 48 bytes, the most within it, and no more. A limit below one element
 * refuses the first push. */
static void test_array_limit_on_bytes_counts_the_buffer(void) {
    ld_array arr = ld_array_create_with(sizeof(uint32_t), lc_allocator_heap(), limits_of(LD_NO_LIMIT, 50));
    for (uint32_t i = 0; i < 12; i++) TEST_REQUIRE_PTR_OK(ld_array_push(&arr, &i));
    TEST_ASSERT_EQ(arr.capacity, (size_t)12);
    uint32_t more = 12;
    TEST_ASSERT(is_error_ptr(ld_array_push(&arr, &more), LC_ERR_NOSPC));
    TEST_ASSERT(array_holds_0_to(&arr, 12));
    ld_array_check(&arr);
    ld_array_destroy(&arr);

    ld_array small = ld_array_create_with(sizeof(uint32_t), lc_allocator_heap(), limits_of(LD_NO_LIMIT, 3));
    TEST_ASSERT(is_error_ptr(ld_array_push(&small, &more), LC_ERR_NOSPC));
    TEST_ASSERT(small.data == NULL);
    TEST_ASSERT_EQ(small.capacity, (size_t)0);
    ld_array_destroy(&small);

    /* Both: the lower of 100 elements and 64 bytes, 16 elements. */
    ld_array both = ld_array_create_with(sizeof(uint32_t), lc_allocator_heap(), limits_of(100, 64));
    TEST_ASSERT_OK(ld_array_reserve(&both, 9));
    TEST_ASSERT_EQ(both.capacity, (size_t)16);
    TEST_ASSERT(is_error(ld_array_reserve(&both, 17), LC_ERR_NOSPC));
    ld_array_destroy(&both);
}

/* A limit of 0 is not "no limit": ld_array_create_with keeps it, and each
 * call that would grow the array fails with LC_ERR_INVAL, as for elements
 * of size 0, until set_limits gives it limits; set_limits refuses one too,
 * and keeps the limits it had. What allocates nothing succeeds. */
static void test_array_limit_of_0_is_inval(void) {
    const ld_limits zeros[] = { limits_of(0, LD_NO_LIMIT), limits_of(LD_NO_LIMIT, 0), limits_of(0, 0) };
    for (size_t z = 0; z < sizeof zeros / sizeof zeros[0]; z++) {
        ld_array arr = ld_array_create_with(sizeof(uint32_t), lc_allocator_heap(), zeros[z]);
        uint32_t one = 1;
        TEST_ASSERT(is_error_ptr(ld_array_push(&arr, &one), LC_ERR_INVAL));
        TEST_ASSERT(is_error_ptr(ld_array_insert(&arr, 0, &one), LC_ERR_INVAL));
        TEST_ASSERT(is_error(ld_array_append(&arr, &one, 1), LC_ERR_INVAL));
        TEST_ASSERT(is_error(ld_array_insert_range(&arr, 0, &one, 1), LC_ERR_INVAL));
        TEST_ASSERT(is_error(ld_array_reserve(&arr, 1), LC_ERR_INVAL));
        TEST_ASSERT_OK(ld_array_reserve(&arr, 0));
        TEST_ASSERT_OK(ld_array_shrink(&arr));
        TEST_ASSERT(arr.data == NULL);
        ld_array_check(&arr);

        for (size_t y = 0; y < sizeof zeros / sizeof zeros[0]; y++)
            TEST_ASSERT(is_error(ld_array_set_limits(&arr, zeros[y]), LC_ERR_INVAL));
        TEST_ASSERT_EQ(arr.max_count, zeros[z].max_count);
        TEST_ASSERT_EQ(arr.max_bytes, zeros[z].max_bytes);
        TEST_ASSERT_OK(ld_array_set_limits(&arr, limits_of(4, LD_NO_LIMIT)));
        TEST_ASSERT_PTR_OK(ld_array_push(&arr, &one));
        TEST_ASSERT_EQ(arr.capacity, (size_t)4);
        ld_array_destroy(&arr);
    }
}

/* A size that does not fit in a size_t is LC_ERR_NOMEM, as without
 * limits, though it is past the limits too; one that fits but is past a
 * limit is LC_ERR_NOSPC. Neither wraps. */
static void test_array_size_that_does_not_fit_is_nomem_past_a_limit_too(void) {
    ld_array arr = ld_array_create_with(sizeof(uint64_t), lc_allocator_heap(), limits_of(100, 4096));
    TEST_ASSERT(is_error(ld_array_reserve(&arr, SIZE_MAX / 4), LC_ERR_NOMEM));
    TEST_ASSERT(is_error(ld_array_reserve(&arr, SIZE_MAX), LC_ERR_NOMEM));
    TEST_ASSERT(is_error(ld_array_reserve(&arr, 101), LC_ERR_NOSPC));
    TEST_ASSERT(is_error(ld_array_reserve(&arr, SIZE_MAX / 8), LC_ERR_NOSPC));
    TEST_ASSERT_EQ(arr.capacity, (size_t)0);
    uint64_t x = 7;
    TEST_ASSERT_PTR_OK(ld_array_push(&arr, &x));
    TEST_ASSERT(is_error(ld_array_reserve(&arr, SIZE_MAX / 4), LC_ERR_NOMEM));
    TEST_ASSERT_EQ(arr.capacity, (size_t)8);
    ld_array_destroy(&arr);

    /* A limit in bytes not a multiple of the element size, near SIZE_MAX. */
    ld_array big = ld_array_create_with(16, lc_allocator_heap(), limits_of(LD_NO_LIMIT, SIZE_MAX - 1));
    TEST_ASSERT_OK(ld_array_reserve(&big, 3));
    TEST_ASSERT_EQ(big.capacity, (size_t)8);
    TEST_ASSERT(is_error(ld_array_reserve(&big, SIZE_MAX / 16 + 1), LC_ERR_NOMEM));
    ld_array_destroy(&big);
}

/* set_limits: refused, with LC_ERR_NOSPC, while the buffer is past the new
 * limits, so the array keeps its limits; a shrink first brings the buffer
 * within them. Lowered to the buffer, the next growth is refused; raised,
 * it succeeds. */
static void test_array_set_limits_lowers_and_raises_them(void) {
    ld_array arr = ld_array_create(sizeof(uint64_t));
    for (uint32_t i = 0; i < 20; i++) {
        uint64_t v = i;
        TEST_REQUIRE_PTR_OK(ld_array_push(&arr, &v));
    }
    TEST_REQUIRE_EQ(arr.capacity, (size_t)32);
    TEST_ASSERT(is_error(ld_array_set_limits(&arr, limits_of(20, LD_NO_LIMIT)), LC_ERR_NOSPC));
    TEST_ASSERT(is_error(ld_array_set_limits(&arr, limits_of(LD_NO_LIMIT, 32 * 8 - 1)), LC_ERR_NOSPC));
    TEST_ASSERT_EQ(arr.max_count, LD_NO_LIMIT);
    TEST_ASSERT_EQ(arr.max_bytes, LD_NO_LIMIT);
    TEST_ASSERT_OK(ld_array_shrink(&arr));
    TEST_ASSERT_EQ(arr.capacity, (size_t)20);
    TEST_ASSERT_OK(ld_array_set_limits(&arr, limits_of(20, 20 * 8)));
    uint64_t v = 20;
    TEST_ASSERT(is_error_ptr(ld_array_push(&arr, &v), LC_ERR_NOSPC));
    TEST_ASSERT_EQ(ld_array_count(&arr), (size_t)20);
    ld_array_check(&arr);
    TEST_ASSERT_OK(ld_array_set_limits(&arr, limits_of(30, LD_NO_LIMIT)));
    TEST_ASSERT_PTR_OK(ld_array_push(&arr, &v));
    TEST_ASSERT_EQ(arr.capacity, (size_t)30);    /* 40, cut to 30 */
    ld_array_check(&arr);
    ld_array_destroy(&arr);
}

/* The limits stay through destroy, as the allocator does. */
static void test_array_limits_stay_through_destroy(void) {
    ld_array arr = ld_array_create_with(sizeof(uint32_t), lc_allocator_heap(), limits_of(3, 1000));
    uint32_t v = 1;
    for (int i = 0; i < 3; i++) TEST_REQUIRE_PTR_OK(ld_array_push(&arr, &v));
    ld_array_destroy(&arr);
    TEST_ASSERT_EQ(arr.max_count, (size_t)3);
    TEST_ASSERT_EQ(arr.max_bytes, (size_t)1000);
    for (int i = 0; i < 3; i++) TEST_REQUIRE_PTR_OK(ld_array_push(&arr, &v));
    TEST_ASSERT(is_error_ptr(ld_array_push(&arr, &v), LC_ERR_NOSPC));
    ld_array_destroy(&arr);
}

/* --- The hash map --- */

/* Every key "k<n>" here is 7 bytes, and its copy 8. */
#define KEY_COPY 8u
#define ENTRY_BYTES sizeof(ld_hashmap_entry)

static bool map_set_keys(ld_hashmap *map, uintptr_t first, uintptr_t end) {
    char buf[16];
    for (uintptr_t n = first; n < end; n++)
        if (lc_is_err(ld_hashmap_set(map, numbered_key(buf, sizeof buf, "k", n), (void *)(n + 1)))) return false;
    return true;
}

static bool map_holds_keys(const ld_hashmap *map, uintptr_t first, uintptr_t end) {
    char buf[16];
    for (uintptr_t n = first; n < end; n++)
        if (!holds(map, numbered_key(buf, sizeof buf, "k", n), (void *)(n + 1))) return false;
    return ld_hashmap_count(map) == end - first;
}

/* A limit of 5 entries: the sixth new key is refused with LC_ERR_NOSPC,
 * and the map is as it was, its generation too; a new value for a key it
 * holds is not refused, and once one is removed a new key is taken. */
static void test_hashmap_limit_on_the_count_refuses_a_new_key(void) {
    ld_hashmap map = ld_hashmap_create_keyed_with(reference_key(), lc_allocator_heap(), limits_of(5, LD_NO_LIMIT));
    TEST_REQUIRE(map_set_keys(&map, 0, 5));
    uint64_t generation = map.generation;
    const ld_hashmap_entry *table = map.entries;
    TEST_ASSERT(is_error(ld_hashmap_set(&map, "k000005", (void *)6), LC_ERR_NOSPC));
    TEST_ASSERT(lacks(&map, "k000005"));
    TEST_ASSERT(map_holds_keys(&map, 0, 5));
    TEST_ASSERT_EQ(map.generation, generation);
    TEST_ASSERT(map.entries == table);
    TEST_ASSERT_EQ(map.key_bytes, (size_t)5 * KEY_COPY);
    ld_hashmap_check(&map);

    TEST_ASSERT_OK(ld_hashmap_set(&map, "k000004", (void *)99));
    TEST_ASSERT(holds(&map, "k000004", (void *)99));
    TEST_ASSERT(ld_hashmap_remove(&map, "k000004", NULL));
    TEST_ASSERT_EQ(map.key_bytes, (size_t)4 * KEY_COPY);
    TEST_ASSERT_OK(ld_hashmap_set(&map, "k000005", (void *)6));
    TEST_ASSERT(holds(&map, "k000005", (void *)6));
    ld_hashmap_check(&map);
    ld_hashmap_destroy(&map);
}

/* max_bytes counts the table, 32 bytes a slot, and the keys' copies,
 * each its length and a NUL: in the first table, 16 slots, 512 bytes,
 * and three keys of 8, 536 bytes hold three entries, and not a fourth. */
static void test_hashmap_limit_on_bytes_counts_the_table_and_the_keys(void) {
    size_t bytes = 16 * ENTRY_BYTES + 3 * KEY_COPY;
    ld_hashmap map = ld_hashmap_create_keyed_with(reference_key(), lc_allocator_heap(), limits_of(LD_NO_LIMIT, bytes));
    TEST_REQUIRE(map_set_keys(&map, 0, 3));
    TEST_ASSERT(is_error(ld_hashmap_set(&map, "k000003", NULL), LC_ERR_NOSPC));
    TEST_ASSERT(is_error(ld_hashmap_set(&map, "", NULL), LC_ERR_NOSPC));   /* its copy is 1 byte */
    TEST_ASSERT(map_holds_keys(&map, 0, 3));
    TEST_ASSERT_EQ(map.key_bytes, (size_t)3 * KEY_COPY);
    ld_hashmap_check(&map);
    /* A shorter key fits where a longer did not. */
    TEST_ASSERT(ld_hashmap_remove(&map, "k000002", NULL));
    TEST_ASSERT_OK(ld_hashmap_set(&map, "short", NULL));
    TEST_ASSERT_OK(ld_hashmap_set(&map, "", NULL));
    TEST_ASSERT(is_error(ld_hashmap_set(&map, "x", NULL), LC_ERR_NOSPC));
    TEST_ASSERT_EQ(map.key_bytes, (size_t)2 * KEY_COPY + 6 + 1);
    ld_hashmap_check(&map);
    ld_hashmap_clear(&map, NULL);
    TEST_ASSERT_EQ(map.key_bytes, (size_t)0);
    TEST_ASSERT(map_set_keys(&map, 0, 3));
    ld_hashmap_destroy(&map);

    /* A limit below the first table: no set of a new key succeeds, and
     * none allocates. */
    ld_hashmap tiny = ld_hashmap_create_with(lc_allocator_heap(), limits_of(LD_NO_LIMIT, 16 * ENTRY_BYTES));
    TEST_ASSERT(is_error(ld_hashmap_set(&tiny, "", NULL), LC_ERR_NOSPC));
    TEST_ASSERT(tiny.entries == NULL);
    TEST_ASSERT(!tiny.keyed);
    ld_hashmap_destroy(&tiny);
}

/* The map is 3/4 full at 12 entries of 16 slots; a 13th takes a table of
 * 32, 1,024 bytes, past a limit of 608: refused before anything is
 * allocated, the table where it was. */
static void test_hashmap_growth_past_max_bytes_is_refused_before_it_allocates(void) {
    size_t bytes = 16 * ENTRY_BYTES + 12 * KEY_COPY;
    ld_hashmap map = ld_hashmap_create_keyed_with(reference_key(), lc_allocator_heap(), limits_of(LD_NO_LIMIT, bytes));
    TEST_REQUIRE(map_set_keys(&map, 0, 12));
    TEST_REQUIRE_EQ(map.capacity, (size_t)16);
    const ld_hashmap_entry *table = map.entries;
    TEST_ASSERT(is_error(ld_hashmap_set(&map, "k000012", NULL), LC_ERR_NOSPC));
    TEST_ASSERT(map.entries == table);
    TEST_ASSERT_EQ(map.capacity, (size_t)16);
    TEST_ASSERT(map_holds_keys(&map, 0, 12));
    ld_hashmap_check(&map);
    /* Room for the larger table, and the key: it grows. */
    TEST_ASSERT_OK(ld_hashmap_set_limits(&map, limits_of(LD_NO_LIMIT, 32 * ENTRY_BYTES + 13 * KEY_COPY)));
    TEST_ASSERT_OK(ld_hashmap_set(&map, "k000012", (void *)13));
    TEST_ASSERT_EQ(map.capacity, (size_t)32);
    TEST_ASSERT(map_holds_keys(&map, 0, 13));
    TEST_ASSERT(is_error(ld_hashmap_set(&map, "k000013", NULL), LC_ERR_NOSPC));
    ld_hashmap_check(&map);
    ld_hashmap_destroy(&map);
}

/* A limit of 0 is not "no limit": each set of a new key fails with
 * LC_ERR_INVAL, allocating nothing, until set_limits gives the map limits;
 * set_limits refuses one too. */
static void test_hashmap_limit_of_0_is_inval(void) {
    const ld_limits zeros[] = { limits_of(0, LD_NO_LIMIT), limits_of(LD_NO_LIMIT, 0), limits_of(0, 0) };
    for (size_t z = 0; z < sizeof zeros / sizeof zeros[0]; z++) {
        ld_hashmap map = ld_hashmap_create_with(lc_allocator_heap(), zeros[z]);
        ld_hashmap keyed = ld_hashmap_create_keyed_with(reference_key(), lc_allocator_heap(), zeros[z]);
        TEST_ASSERT(is_error(ld_hashmap_set(&map, "a", NULL), LC_ERR_INVAL));
        TEST_ASSERT(is_error(ld_hashmap_set(&keyed, "a", NULL), LC_ERR_INVAL));
        TEST_ASSERT(map.entries == NULL && keyed.entries == NULL);
        TEST_ASSERT(!map.keyed);
        TEST_ASSERT_OK(ld_hashmap_shrink(&map));
        ld_hashmap_check(&map);
        ld_hashmap_check(&keyed);
        for (size_t y = 0; y < sizeof zeros / sizeof zeros[0]; y++)
            TEST_ASSERT(is_error(ld_hashmap_set_limits(&map, zeros[y]), LC_ERR_INVAL));
        TEST_ASSERT_EQ(map.max_count, zeros[z].max_count);
        TEST_ASSERT_EQ(map.max_bytes, zeros[z].max_bytes);
        TEST_ASSERT_OK(ld_hashmap_set_limits(&map, LD_LIMITS_NONE));
        TEST_ASSERT_OK(ld_hashmap_set(&map, "a", NULL));
        ld_hashmap_destroy(&map);
        ld_hashmap_destroy(&keyed);
    }
}

/* set_limits refuses limits below what the map holds, entries or bytes,
 * and keeps its own; at what it holds, it takes them, and the next new
 * key is refused; raised, it is taken. */
static void test_hashmap_set_limits_lowers_and_raises_them(void) {
    ld_hashmap map = ld_hashmap_create_keyed(reference_key());
    TEST_ASSERT_EQ(map.max_count, LD_NO_LIMIT);
    TEST_ASSERT_EQ(map.max_bytes, LD_NO_LIMIT);
    TEST_REQUIRE(map_set_keys(&map, 0, 10));
    size_t held = 16 * ENTRY_BYTES + 10 * KEY_COPY;
    TEST_ASSERT(is_error(ld_hashmap_set_limits(&map, limits_of(9, LD_NO_LIMIT)), LC_ERR_NOSPC));
    TEST_ASSERT(is_error(ld_hashmap_set_limits(&map, limits_of(LD_NO_LIMIT, held - 1)), LC_ERR_NOSPC));
    TEST_ASSERT_EQ(map.max_count, LD_NO_LIMIT);
    TEST_ASSERT_EQ(map.max_bytes, LD_NO_LIMIT);
    TEST_ASSERT_OK(ld_hashmap_set_limits(&map, limits_of(10, held)));
    TEST_ASSERT(is_error(ld_hashmap_set(&map, "k000010", NULL), LC_ERR_NOSPC));
    TEST_ASSERT_OK(ld_hashmap_set_limits(&map, limits_of(11, held)));
    TEST_ASSERT(is_error(ld_hashmap_set(&map, "k000010", NULL), LC_ERR_NOSPC));
    TEST_ASSERT_OK(ld_hashmap_set_limits(&map, limits_of(11, held + KEY_COPY)));
    TEST_ASSERT_OK(ld_hashmap_set(&map, "k000010", (void *)11));
    TEST_ASSERT(map_holds_keys(&map, 0, 11));
    ld_hashmap_check(&map);
    ld_hashmap_destroy(&map);
}

/* set_limits moves no entry, so a pass allows it, and its generation
 * stays: the pass goes on to its end. */
static bool lower_limits_in_a_pass(const char *key, void *value, void *user_data) {
    (void)key, (void)value;
    ld_hashmap *map = user_data;
    uint64_t generation = map->generation;
    if (lc_is_err(ld_hashmap_set_limits(map, limits_of(ld_hashmap_count(map), LD_NO_LIMIT)))) return false;
    return map->generation == generation;
}

static void test_hashmap_set_limits_inside_a_pass(void) {
    ld_hashmap map = ld_hashmap_create_keyed(reference_key());
    TEST_REQUIRE(map_set_keys(&map, 0, 10));
    ld_hashmap_iterate(&map, lower_limits_in_a_pass, &map);
    TEST_ASSERT_EQ(map.max_count, (size_t)10);
    TEST_ASSERT(is_error(ld_hashmap_set(&map, "k000010", NULL), LC_ERR_NOSPC));
    ld_hashmap_check(&map);
    ld_hashmap_destroy(&map);
}

/* Removals, remove_if, clear and shrink are never refused by a limit, not
 * even one the map holds just at: a shrink holds its old table and its new
 * one for a moment, past max_bytes, which counts only what the map holds
 * between calls. */
static bool key_is_odd(const char *key, void *value, void *user_data) {
    (void)key, (void)user_data;
    return ((uintptr_t)value & 1) == 0;   /* value n + 1: even for odd n */
}

static void test_hashmap_removals_and_shrink_under_a_tight_limit(void) {
    ld_hashmap map = ld_hashmap_create_keyed(reference_key());
    TEST_REQUIRE(map_set_keys(&map, 0, 40));
    TEST_REQUIRE_EQ(map.capacity, (size_t)64);
    size_t held = 64 * ENTRY_BYTES + 40 * KEY_COPY;
    TEST_ASSERT_OK(ld_hashmap_set_limits(&map, limits_of(40, held)));
    TEST_ASSERT_EQ(ld_hashmap_remove_if(&map, key_is_odd, NULL), (size_t)20);
    TEST_ASSERT_EQ(ld_hashmap_count(&map), (size_t)20);
    TEST_ASSERT_EQ(map.key_bytes, (size_t)20 * KEY_COPY);
    char buf[16];
    for (uintptr_t n = 0; n < 40; n += 2)
        if (n >= 10) TEST_REQUIRE(ld_hashmap_remove(&map, numbered_key(buf, sizeof buf, "k", n), NULL));
    TEST_ASSERT_EQ(ld_hashmap_count(&map), (size_t)5);
    TEST_ASSERT_OK(ld_hashmap_shrink(&map));
    TEST_ASSERT_EQ(map.capacity, (size_t)16);
    ld_hashmap_check(&map);
    /* What the shrink gave back is room for keys again. */
    TEST_ASSERT(map_set_keys(&map, 100, 112));
    TEST_ASSERT_EQ(ld_hashmap_count(&map), (size_t)17);
    TEST_ASSERT_EQ(map.capacity, (size_t)32);
    ld_hashmap_clear(&map, NULL);
    TEST_ASSERT_EQ(map.key_bytes, (size_t)0);
    ld_hashmap_check(&map);
    ld_hashmap_destroy(&map);
}

/* The limits stay through destroy, as the allocator does; the count of the
 * keys' bytes goes with the keys. */
static void test_hashmap_limits_stay_through_destroy(void) {
    ld_hashmap map = ld_hashmap_create_with(lc_allocator_heap(), limits_of(2, 4096));
    TEST_REQUIRE(map_set_keys(&map, 0, 2));
    ld_hashmap_destroy(&map);
    TEST_ASSERT_EQ(map.max_count, (size_t)2);
    TEST_ASSERT_EQ(map.max_bytes, (size_t)4096);
    TEST_ASSERT_EQ(map.key_bytes, (size_t)0);
    TEST_ASSERT(map_set_keys(&map, 0, 2));
    TEST_ASSERT(is_error(ld_hashmap_set(&map, "k000002", NULL), LC_ERR_NOSPC));
    ld_hashmap_destroy(&map);
}

/* The sum of the bytes saturates rather than wraps: a count of the keys'
 * bytes made, by hand, to stand 3 below SIZE_MAX, plus a key's copy of 4,
 * would wrap to 0 and pass a limit of SIZE_MAX - 1; it is refused. The
 * map is broken, so not under LD_PARANOID, whose set checks it first. */
#ifndef LD_PARANOID
static void test_hashmap_bytes_past_size_max_saturate(void) {
    ld_hashmap map = ld_hashmap_create_keyed_with(reference_key(), lc_allocator_heap(), limits_of(LD_NO_LIMIT, SIZE_MAX - 1));
    TEST_REQUIRE_OK(ld_hashmap_set(&map, "a", NULL));
    size_t real = map.key_bytes;
    map.key_bytes = SIZE_MAX - 3;
    TEST_ASSERT(is_error(ld_hashmap_set(&map, "abc", NULL), LC_ERR_NOSPC));
    map.key_bytes = SIZE_MAX - 16 * ENTRY_BYTES;
    TEST_ASSERT(is_error(ld_hashmap_set(&map, "", NULL), LC_ERR_NOSPC));
    map.key_bytes = real;
    TEST_ASSERT_OK(ld_hashmap_set(&map, "abc", NULL));
    ld_hashmap_check(&map);
    ld_hashmap_destroy(&map);
}
#endif

/* --- The ring buffer --- */

/* A limit of 5 on a ring of 16: the sixth push fails with LC_ERR_NOSPC,
 * the ring as it was, and is_full says so; push_n takes 5 at most, and
 * reserve offers 5 at most. Without a limit, the seventeenth push fails
 * with LC_ERR_FULL, as it always has. */
static void test_ringbuf_limit_on_the_count_is_nospc_and_full_is_full(void) {
    ld_ringbuf ring;
    TEST_REQUIRE_OK(ld_ringbuf_init_with(&ring, sizeof(uint32_t), 16, lc_allocator_heap(), limits_of(5, LD_NO_LIMIT)));
    TEST_ASSERT_EQ(ring.capacity, (size_t)16);
    TEST_ASSERT_EQ(ring.max_count, (size_t)5);
    for (uint32_t i = 0; i < 5; i++) {
        TEST_ASSERT(!ld_ringbuf_is_full(&ring));
        TEST_REQUIRE_OK(ld_ringbuf_push(&ring, &i));
    }
    uint32_t v = 5;
    TEST_ASSERT(is_error(ld_ringbuf_push(&ring, &v), LC_ERR_NOSPC));
    TEST_ASSERT(ld_ringbuf_is_full(&ring));
    TEST_ASSERT_EQ(ld_ringbuf_count(&ring), (size_t)5);
    TEST_ASSERT_EQ(ld_ringbuf_push_n(&ring, &v, 1).value, (int64_t)0);
    size_t count = 99;
    (void)ld_ringbuf_reserve(&ring, &count);
    TEST_ASSERT_EQ(count, (size_t)0);
    ld_ringbuf_check(&ring);

    uint32_t out;
    TEST_ASSERT(ld_ringbuf_pop(&ring, &out) && out == 0);
    TEST_ASSERT(!ld_ringbuf_is_full(&ring));
    TEST_ASSERT_OK(ld_ringbuf_push(&ring, &v));
    uint32_t drained[16];
    TEST_ASSERT_EQ(ld_ringbuf_pop_n(&ring, drained, 16).value, (int64_t)5);
    for (uint32_t i = 0; i < 5; i++) TEST_ASSERT_EQ(drained[i], i + 1);

    uint32_t many[16] = {0};
    TEST_ASSERT_EQ(ld_ringbuf_push_n(&ring, many, 16).value, (int64_t)5);
    TEST_ASSERT_EQ(ld_ringbuf_pop_n(&ring, drained, 16).value, (int64_t)5);
    uint32_t *span = ld_ringbuf_reserve(&ring, &count);
    TEST_ASSERT(span != NULL);
    TEST_ASSERT(count <= 5 && count >= 1);
    ld_ringbuf_commit(&ring, count);
    ld_ringbuf_check(&ring);
    ld_ringbuf_destroy(&ring);

    TEST_REQUIRE_OK(ld_ringbuf_init(&ring, sizeof(uint32_t), 16));
    TEST_ASSERT_EQ(ring.max_count, (size_t)16);
    TEST_ASSERT_EQ(ring.max_bytes, LD_NO_LIMIT);
    for (uint32_t i = 0; i < 16; i++) TEST_REQUIRE_OK(ld_ringbuf_push(&ring, &i));
    TEST_ASSERT(is_error(ld_ringbuf_push(&ring, &v), LC_ERR_FULL));
    ld_ringbuf_destroy(&ring);
}

/* A limit on the count at or above the capacity is the capacity: the ring
 * is full, LC_ERR_FULL, before the limit is met. */
static void test_ringbuf_limit_at_or_above_the_capacity_is_the_capacity(void) {
    const size_t limits[] = { 16, 17, 1000, LD_NO_LIMIT - 1 };
    for (size_t l = 0; l < sizeof limits / sizeof limits[0]; l++) {
        ld_ringbuf ring;
        TEST_REQUIRE_OK(ld_ringbuf_init_with(&ring, sizeof(uint32_t), 16, lc_allocator_heap(), limits_of(limits[l], LD_NO_LIMIT)));
        TEST_ASSERT_EQ(ring.max_count, (size_t)16);
        uint32_t many[17] = {0};
        TEST_ASSERT_EQ(ld_ringbuf_push_n(&ring, many, 17).value, (int64_t)16);
        TEST_ASSERT(is_error(ld_ringbuf_push(&ring, many), LC_ERR_FULL));
        ld_ringbuf_check(&ring);
        ld_ringbuf_destroy(&ring);
    }
}

/* max_bytes bounds the buffer, the capacity, rounded up to a power of 2,
 * times the element size: 16 of 4 bytes need 64. Past it, init fails with
 * LC_ERR_NOSPC before it allocates, the ring left with no buffer; a size
 * that does not fit is LC_ERR_NOMEM, though past the limit too. */
static void test_ringbuf_limit_on_bytes_refuses_a_larger_buffer(void) {
    ld_ringbuf ring;
    TEST_ASSERT(is_error(ld_ringbuf_init_with(&ring, sizeof(uint32_t), 9, lc_allocator_heap(), limits_of(LD_NO_LIMIT, 63)), LC_ERR_NOSPC));
    TEST_ASSERT(ring.data == NULL);
    ld_ringbuf_check(&ring);
    TEST_ASSERT(is_error(ld_ringbuf_init_with(&ring, 16, SIZE_MAX / 8, lc_allocator_heap(), limits_of(LD_NO_LIMIT, 10)), LC_ERR_NOMEM));
    TEST_ASSERT(ring.data == NULL);
    TEST_REQUIRE_OK(ld_ringbuf_init_with(&ring, sizeof(uint32_t), 9, lc_allocator_heap(), limits_of(LD_NO_LIMIT, 64)));
    TEST_ASSERT_EQ(ring.capacity, (size_t)16);
    TEST_ASSERT_EQ(ring.max_bytes, (size_t)64);
    ld_ringbuf_check(&ring);
    ld_ringbuf_destroy(&ring);
}

/* A limit of 0 is not "no limit": init fails with LC_ERR_INVAL, the ring
 * left with no buffer. */
static void test_ringbuf_limit_of_0_is_inval(void) {
    const ld_limits zeros[] = { limits_of(0, LD_NO_LIMIT), limits_of(LD_NO_LIMIT, 0), limits_of(0, 0) };
    for (size_t z = 0; z < sizeof zeros / sizeof zeros[0]; z++) {
        ld_ringbuf ring;
        TEST_ASSERT(is_error(ld_ringbuf_init_with(&ring, 4, 16, lc_allocator_heap(), zeros[z]), LC_ERR_INVAL));
        TEST_ASSERT(ring.data == NULL);
        TEST_ASSERT_EQ(ring.max_count, (size_t)0);
        ld_ringbuf_check(&ring);
    }
}

/* With no buffer, the ring has no limits either: every field is 0, as
 * the checker asks, after destroy as after a failed init. */
static void test_ringbuf_destroy_and_a_failed_init_leave_no_limits(void) {
    ld_ringbuf ring;
    TEST_REQUIRE_OK(ld_ringbuf_init_with(&ring, 4, 16, lc_allocator_heap(), limits_of(3, 100)));
    TEST_ASSERT_EQ(ring.max_count, (size_t)3);
    ld_ringbuf_destroy(&ring);
    TEST_ASSERT_EQ(ring.max_count, (size_t)0);
    TEST_ASSERT_EQ(ring.max_bytes, (size_t)0);
    ld_ringbuf_check(&ring);
    TEST_ASSERT(is_error(ld_ringbuf_init_with(&ring, 4, 16, lc_allocator_heap(), limits_of(3, 10)), LC_ERR_NOSPC));
    TEST_ASSERT_EQ(ring.max_count, (size_t)0);
    TEST_ASSERT_EQ(ring.max_bytes, (size_t)0);
    ld_ringbuf_check(&ring);
}

/* ===== main ===== */

int main(int argc, char **argv, char **envp) {
    (void)envp;
    test_init(argc, argv);

    /* Array tests */
    TEST_RUN(test_array_create);
    TEST_RUN(test_array_push_and_get);
    TEST_RUN(test_array_push_multiple);
    TEST_RUN(test_array_pop);
    TEST_RUN(test_array_pop_empty);
    TEST_RUN(test_array_clear);
    TEST_RUN(test_array_insert);
    TEST_RUN(test_array_remove);
    TEST_RUN(test_array_reserve);
    TEST_RUN(test_array_reserve_overflow);
    TEST_RUN(test_array_destroy);
    TEST_RUN(test_array_size_that_does_not_fit_is_nomem);
    TEST_RUN(test_array_no_memory_is_nomem);
    TEST_RUN(test_array_insert_past_the_count_is_inval);
    TEST_RUN(test_array_get_out_of_range_and_pop_of_empty);
    TEST_RUN(test_array_after_destroy_is_as_made);
    TEST_RUN(test_array_remove_out_of_range_is_inval);
    TEST_RUN(test_array_element_size_of_zero_is_inval);
    TEST_RUN(test_array_insert_of_an_element_past_the_count);
    TEST_RUN(test_array_push_of_an_element_past_the_count);
    TEST_RUN(test_array_pop_into_its_own_buffer);
    TEST_RUN(test_array_push_and_insert_of_every_offset_of_the_buffer);

    /* HashMap tests */
    TEST_RUN(test_hashmap_create);
    TEST_RUN(test_hashmap_set_and_find);
    TEST_RUN(test_hashmap_find_missing);
    TEST_RUN(test_hashmap_overwrite);
    TEST_RUN(test_hashmap_remove);
    TEST_RUN(test_hashmap_remove_missing);
    TEST_RUN(test_hashmap_contains);
    TEST_RUN(test_hashmap_count);
    TEST_RUN(test_hashmap_iterate);
    TEST_RUN(test_hashmap_many_keys);
    TEST_RUN(test_hashmap_destroy);
    TEST_RUN(test_hashmap_create_takes_its_key_at_its_first_set);
    TEST_RUN(test_hashmap_create_keyed_copies_the_callers_key);
    TEST_RUN(test_hashmap_callers_key_places_keys_alike_on_every_run);
    TEST_RUN(test_hashmap_two_maps_place_the_same_keys_differently);
    TEST_RUN(test_hashmap_destroy_wipes_the_key);
    TEST_RUN(test_wipe_zeroes_the_bytes_it_is_given);
    TEST_RUN(test_hashmap_set_without_getrandom);
    TEST_RUN(test_hashmap_growth_that_does_not_fit_fails);
    TEST_RUN(test_hashmap_find_and_remove_tell_a_null_value_from_a_missing_key);
    TEST_RUN(test_hashmap_set_of_a_key_held_replaces_only_its_value);
    TEST_RUN(test_hashmap_a_probe_compares_the_entry_length);
    TEST_RUN(test_hashmap_keys_colliding_under_fnv1a_insert_as_fast_as_random_keys);
    TEST_RUN(test_hashmap_copy_by_iterating_costs_what_random_order_does);
    TEST_RUN(test_hashmap_copy_between_maps_of_one_key_piles_up);
    TEST_RUN(test_hashmap_iterate_over_an_empty_map_calls_nothing);
    TEST_RUN(test_hashmap_iterate_removing_the_key_given_gives_every_key_once);
    TEST_RUN(test_hashmap_iterate_stopped_after_a_removal_ends_its_pass);
    TEST_RUN(test_hashmap_iterate_inside_a_pass_gives_every_entry);
    TEST_RUN(test_hashmap_a_new_value_inside_a_pass_goes_ahead);
    TEST_RUN(test_hashmap_remove_if_removes_what_its_predicate_says);
    TEST_RUN(test_hashmap_clear_frees_each_value_and_keeps_the_table_and_the_key);
    TEST_RUN(test_hashmap_remove_if_inside_a_pass_stops_the_program);
    TEST_RUN(test_hashmap_clear_inside_a_pass_stops_the_program);
    TEST_RUN(test_hashmap_a_change_inside_remove_if_stops_the_program);
    TEST_RUN(test_hashmap_a_change_inside_clear_stops_the_program);
    TEST_RUN(test_hashmap_a_generation_moved_inside_a_pass_stops_the_program);

    /* RingBuffer tests */
    TEST_RUN(test_ringbuf_init);
    TEST_RUN(test_ringbuf_init_rounds_up_to_a_power_of_2);
    TEST_RUN(test_ringbuf_init_refuses_an_element_size_of_0);
    TEST_RUN(test_ringbuf_init_says_no_memory_for_a_capacity_that_cannot_be_sized);
    TEST_RUN(test_ringbuf_init_says_no_memory);
    TEST_RUN(test_ringbuf_and_array_say_no_memory_alike);
    TEST_RUN(test_ringbuf_init_again);
    TEST_RUN(test_ringbuf_push_pop);
    TEST_RUN(test_ringbuf_peek);
    TEST_RUN(test_ringbuf_peek_empty);
    TEST_RUN(test_ringbuf_pop_empty);
    TEST_RUN(test_ringbuf_full);
    TEST_RUN(test_ringbuf_wraparound);
    TEST_RUN(test_ringbuf_clear);
    TEST_RUN(test_ringbuf_destroy);
    TEST_RUN(test_ringbuf_zeroed_has_no_buffer);
    TEST_RUN(test_ringbuf_a_push_without_a_buffer_traps);
    TEST_RUN(test_ringbuf_fifo_order);
    TEST_RUN(test_ringbuf_spsc_concurrent);
    TEST_RUN(test_ringbuf_observer_by_empty);
    TEST_RUN(test_ringbuf_observer_by_full);

    /* List tests */
    TEST_RUN(test_list_init);
    TEST_RUN(test_list_push_front);
    TEST_RUN(test_list_push_back);
    TEST_RUN(test_list_pop_front);
    TEST_RUN(test_list_pop_back);
    TEST_RUN(test_list_pop_empty);
    TEST_RUN(test_list_remove);
    TEST_RUN(test_list_for_each);
    TEST_RUN(test_list_is_empty);
    TEST_RUN(test_list_count);
    TEST_RUN(test_list_front_back);
    TEST_RUN(test_list_remove_idempotent);
    TEST_RUN(test_list_node_init);
    TEST_RUN(test_list_node_pushed_again_after_it_is_taken_out);
    TEST_RUN(test_list_remove_at_each_position_beside_another_list);
    TEST_RUN(test_list_for_each_safe_removes_the_node_it_is_at);
    TEST_RUN(test_list_moved_by_popping_and_pushing);

    /* The operations the five lacked */
    TEST_RUN(test_array_append_adds_n_at_once);
    TEST_RUN(test_array_ranges_of_its_own_buffer);
    TEST_RUN(test_array_append_of_itself_doubles_it);
    TEST_RUN(test_array_insert_and_remove_ranges);
    TEST_RUN(test_array_swap_remove_moves_the_last_into_the_gap);
    TEST_RUN(test_array_ranges_out_of_range_or_wrapping_are_refused);
    TEST_RUN(test_array_shrink_gives_the_buffer_back);
    TEST_RUN(test_hashmap_next_gives_what_iterate_gives);
    TEST_RUN(test_hashmap_next_over_an_empty_map_begins_no_pass);
    TEST_RUN(test_hashmap_next_removing_the_key_given_gives_every_key_once);
    TEST_RUN(test_hashmap_next_gives_a_new_value_set_ahead);
    TEST_RUN(test_hashmap_stop_ends_a_pass_left_early);
    TEST_RUN(test_hashmap_cursors_inside_one_another);
    TEST_RUN(test_hashmap_a_change_inside_a_cursor_stops_the_program);
    TEST_RUN(test_hashmap_a_cursor_misused_stops_the_program);
    TEST_RUN(test_hashmap_a_pass_left_going_on_in_a_function_stops_the_program);
    TEST_RUN(test_hashmap_shrink_gives_the_table_back);
    TEST_RUN(test_hashmap_shrink_makes_the_smallest_table);
    TEST_RUN(test_hashmap_shrink_of_no_entries_frees_the_table);
    TEST_RUN(test_list_insert_before_and_after_a_node);
    TEST_RUN(test_list_splice_moves_a_whole_list);
    TEST_RUN(test_list_inserts_refuse_a_bad_node_or_position);
    TEST_RUN(test_list_splice_refuses_a_bad_list_or_position);
    TEST_RUN(test_ringbuf_push_n_and_pop_n);
    TEST_RUN(test_ringbuf_n_whose_size_wraps_is_refused);
    TEST_RUN(test_ringbuf_spans_write_and_read_in_place);
    TEST_RUN(test_ringbuf_spans_past_their_end_trap);
    TEST_RUN(test_ringbuf_spans_across_threads);
    TEST_RUN(test_ringbuf_spans_across_threads_under_a_limit);

    /* The limits */
    TEST_RUN(test_array_with_no_limits_grows_as_before);
    TEST_RUN(test_array_limit_on_the_count_refuses_each_growth_past_it);
    TEST_RUN(test_array_limit_on_bytes_counts_the_buffer);
    TEST_RUN(test_array_limit_of_0_is_inval);
    TEST_RUN(test_array_size_that_does_not_fit_is_nomem_past_a_limit_too);
    TEST_RUN(test_array_set_limits_lowers_and_raises_them);
    TEST_RUN(test_array_limits_stay_through_destroy);
    TEST_RUN(test_hashmap_limit_on_the_count_refuses_a_new_key);
    TEST_RUN(test_hashmap_limit_on_bytes_counts_the_table_and_the_keys);
    TEST_RUN(test_hashmap_growth_past_max_bytes_is_refused_before_it_allocates);
    TEST_RUN(test_hashmap_limit_of_0_is_inval);
    TEST_RUN(test_hashmap_set_limits_lowers_and_raises_them);
    TEST_RUN(test_hashmap_set_limits_inside_a_pass);
    TEST_RUN(test_hashmap_removals_and_shrink_under_a_tight_limit);
    TEST_RUN(test_hashmap_limits_stay_through_destroy);
#ifndef LD_PARANOID
    TEST_RUN(test_hashmap_bytes_past_size_max_saturate);
#endif
    TEST_RUN(test_ringbuf_limit_on_the_count_is_nospc_and_full_is_full);
    TEST_RUN(test_ringbuf_limit_at_or_above_the_capacity_is_the_capacity);
    TEST_RUN(test_ringbuf_limit_on_bytes_refuses_a_larger_buffer);
    TEST_RUN(test_ringbuf_limit_of_0_is_inval);
    TEST_RUN(test_ringbuf_destroy_and_a_failed_init_leave_no_limits);

    return test_main();
}
