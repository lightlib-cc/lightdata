/*
 * DS-array-alias-spare — ld_array_insert must add the bytes its element
 * held when it was called, also when the element is in the array's buffer
 * past the count: one just popped, or one that clear left there.
 *
 * insert took an element for the array's own only among the live
 * elements. One in the slot past the count is where the shift of the tail
 * moves the last element, so the shift overwrote it before insert copied
 * it, and insert added a copy of another element. insert now looks for
 * the element in the whole buffer, its spare capacity included, and keeps
 * its bytes from the shift.
 */

#include "test.h"
#include <lightdata/array.h>

/* insert of the element just popped, with room to spare */
static void test_insert_of_the_element_just_popped(void) {
    ld_array a = ld_array_create(sizeof(int64_t));
    TEST_REQUIRE(!lc_is_err(ld_array_reserve(&a, 16)));
    for (int64_t i = 0; i < 3; i++) {
        int64_t v = 10 * (i + 1);
        TEST_REQUIRE(!lc_ptr_is_err(ld_array_push(&a, &v)));
    }
    int64_t *last = ld_array_get(&a, 2), out;
    TEST_REQUIRE(ld_array_pop(&a, &out));
    TEST_REQUIRE(!lc_ptr_is_err(ld_array_insert(&a, 0, last)));
    TEST_ASSERT_EQ(*(int64_t *)ld_array_get(&a, 0), (int64_t)30);
    TEST_ASSERT_EQ(*(int64_t *)ld_array_get(&a, 1), (int64_t)10);
    TEST_ASSERT_EQ(*(int64_t *)ld_array_get(&a, 2), (int64_t)20);
    ld_array_destroy(&a);
}

/* The same when the element's slot is the only free one */
static void test_insert_of_the_element_just_popped_from_a_full_array(void) {
    ld_array a = ld_array_create(sizeof(int64_t));
    for (int64_t i = 0; i < 8; i++) {
        int64_t v = 100 + i;
        TEST_REQUIRE(!lc_ptr_is_err(ld_array_push(&a, &v)));
    }
    TEST_REQUIRE_EQ(a.count, a.capacity);
    int64_t *last = ld_array_get(&a, 7), out;
    TEST_REQUIRE(ld_array_pop(&a, &out));
    TEST_REQUIRE(!lc_ptr_is_err(ld_array_insert(&a, 0, last)));
    TEST_ASSERT_EQ(*(int64_t *)ld_array_get(&a, 0), (int64_t)107);
    for (size_t i = 1; i < 8; i++)
        TEST_ASSERT_EQ(*(int64_t *)ld_array_get(&a, i), (int64_t)(100 + i - 1));
    ld_array_destroy(&a);
}

/* After a clear, inserting each old element at 0, the first first, gives
 * the array reversed: each is in the slot past the count when it is
 * inserted */
static void test_insert_after_clear_reverses_the_array(void) {
    ld_array a = ld_array_create(sizeof(int64_t));
    for (int64_t i = 0; i < 3; i++) {
        int64_t v = i + 1;
        TEST_REQUIRE(!lc_ptr_is_err(ld_array_push(&a, &v)));
    }
    int64_t *slot[3];
    for (size_t i = 0; i < 3; i++) slot[i] = ld_array_get(&a, i);
    ld_array_clear(&a);
    for (size_t i = 0; i < 3; i++)
        TEST_REQUIRE(!lc_ptr_is_err(ld_array_insert(&a, 0, slot[i])));
    TEST_ASSERT_EQ(*(int64_t *)ld_array_get(&a, 0), (int64_t)3);
    TEST_ASSERT_EQ(*(int64_t *)ld_array_get(&a, 1), (int64_t)2);
    TEST_ASSERT_EQ(*(int64_t *)ld_array_get(&a, 2), (int64_t)1);
    ld_array_destroy(&a);
}

int main(int argc, char **argv, char **envp) {
    (void)envp;
    test_init(argc, argv);
    TEST_RUN(test_insert_of_the_element_just_popped);
    TEST_RUN(test_insert_of_the_element_just_popped_from_a_full_array);
    TEST_RUN(test_insert_after_clear_reverses_the_array);
    return test_main();
}
