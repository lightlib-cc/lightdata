/*
 * DS-array-remove-silent — ld_array_remove of an index out of range, at
 * the count or past it, must say so, with LC_ERR_INVAL, and leave the
 * array as it was: an index out of range is input's to bring about, so it
 * is an error that the caller sees.
 *
 * remove returned nothing. Out of range it removed nothing and said
 * nothing, so a caller that removed by an index it was given could not
 * tell a removal from none. It now returns an lc_result.
 *
 * The program calls ld_array_remove through a pointer of the type that
 * returns an lc_result, which _Generic makes NULL where remove has another
 * type: so it builds against a tree where remove returned nothing, and
 * fails there by its first assertion.
 */

#include "test.h"
#include <lightdata/array.h>

typedef lc_result remove_fn(ld_array *arr, size_t index);

static remove_fn *remove_that_says(void) {
    return _Generic(&ld_array_remove,
                    remove_fn *: &ld_array_remove,
                    default: (remove_fn *)0);
}

/* remove of an empty array, and past the count of one with elements */
static void test_remove_out_of_range_says_inval(void) {
    remove_fn *array_remove = remove_that_says();
    TEST_REQUIRE(array_remove != 0);
    ld_array a = ld_array_create(sizeof(int64_t));
    TEST_ASSERT_EQ(array_remove(&a, 0).error, (int32_t)LC_ERR_INVAL);
    for (int64_t i = 0; i < 3; i++) {
        int64_t v = 10 * (i + 1);
        TEST_REQUIRE(!lc_ptr_is_err(ld_array_push(&a, &v)));
    }
    TEST_ASSERT_EQ(array_remove(&a, 3).error, (int32_t)LC_ERR_INVAL);
    TEST_ASSERT_EQ(array_remove(&a, SIZE_MAX).error, (int32_t)LC_ERR_INVAL);
    TEST_ASSERT_EQ(a.count, (size_t)3);
    TEST_ASSERT_EQ(*(int64_t *)ld_array_get(&a, 0), (int64_t)10);
    TEST_ASSERT_EQ(*(int64_t *)ld_array_get(&a, 1), (int64_t)20);
    TEST_ASSERT_EQ(*(int64_t *)ld_array_get(&a, 2), (int64_t)30);
    ld_array_destroy(&a);
}

/* remove in range says nothing went wrong */
static void test_remove_in_range_says_ok(void) {
    remove_fn *array_remove = remove_that_says();
    TEST_REQUIRE(array_remove != 0);
    ld_array a = ld_array_create(sizeof(int64_t));
    for (int64_t i = 0; i < 3; i++) {
        int64_t v = 10 * (i + 1);
        TEST_REQUIRE(!lc_ptr_is_err(ld_array_push(&a, &v)));
    }
    TEST_ASSERT(!lc_is_err(array_remove(&a, 2)));
    TEST_ASSERT(!lc_is_err(array_remove(&a, 0)));
    TEST_ASSERT_EQ(a.count, (size_t)1);
    TEST_ASSERT_EQ(*(int64_t *)ld_array_get(&a, 0), (int64_t)20);
    ld_array_destroy(&a);
}

int main(int argc, char **argv, char **envp) {
    (void)envp;
    test_init(argc, argv);
    TEST_RUN(test_remove_out_of_range_says_inval);
    TEST_RUN(test_remove_in_range_says_ok);
    return test_main();
}
