/*
 * DS-array-zero-size — an array made with an element size of 0 must
 * refuse push, insert and reserve, with LC_ERR_INVAL, and stay empty, with
 * no buffer, as many times as they are called.
 *
 * Such an array took pushes. Its first growth asked for a buffer of 0
 * bytes, and its second, past 8 elements, asked lc_heap_reallocate for 0
 * bytes again, which is a free: the buffer was freed, data was left NULL
 * under a capacity of 16, and the push said it succeeded, with a NULL
 * pointer for its element. push, insert and reserve now refuse an element
 * size of 0 before they size a buffer.
 */

#include "test.h"
#include <lightdata/array.h>

static void test_push_refuses_an_element_size_of_zero(void) {
    ld_array a = ld_array_create(0);
    uint8_t e = 7;
    for (int i = 0; i < 20; i++)
        TEST_REQUIRE_EQ(ld_array_push(&a, &e).error, (int32_t)LC_ERR_INVAL);
    TEST_ASSERT_EQ(a.count, (size_t)0);
    TEST_ASSERT_EQ(a.capacity, (size_t)0);
    TEST_ASSERT_NULL(ld_array_data(&a));
    ld_array_destroy(&a);
}

static void test_insert_refuses_an_element_size_of_zero(void) {
    ld_array a = ld_array_create(0);
    uint8_t e = 7;
    for (int i = 0; i < 20; i++)
        TEST_REQUIRE_EQ(ld_array_insert(&a, 0, &e).error, (int32_t)LC_ERR_INVAL);
    TEST_ASSERT_EQ(a.count, (size_t)0);
    TEST_ASSERT_EQ(a.capacity, (size_t)0);
    TEST_ASSERT_NULL(ld_array_data(&a));
    ld_array_destroy(&a);
}

static void test_reserve_refuses_an_element_size_of_zero(void) {
    ld_array a = ld_array_create(0);
    TEST_REQUIRE_EQ(ld_array_reserve(&a, 0).error, (int32_t)LC_ERR_INVAL);
    TEST_REQUIRE_EQ(ld_array_reserve(&a, 8).error, (int32_t)LC_ERR_INVAL);
    TEST_REQUIRE_EQ(ld_array_reserve(&a, 16).error, (int32_t)LC_ERR_INVAL);
    TEST_ASSERT_EQ(a.capacity, (size_t)0);
    TEST_ASSERT_NULL(ld_array_data(&a));
    ld_array_destroy(&a);
}

int main(int argc, char **argv, char **envp) {
    (void)envp;
    test_init(argc, argv);
    TEST_RUN(test_push_refuses_an_element_size_of_zero);
    TEST_RUN(test_insert_refuses_an_element_size_of_zero);
    TEST_RUN(test_reserve_refuses_an_element_size_of_zero);
    return test_main();
}
