/*
 * test_version.c — <lightdata/version.h>: the version, the ABI tag and the
 * feature macros, as the compiler sees them.
 *
 * The macros must agree with each other: LD_VERSION_STRING is the three
 * numbers, in decimal, with dots between them; ld_version() is the three
 * as one number, with the minor and the patch under 100 so that no two
 * versions share it; and the ABI tag is ld_abi_MAJOR_MINOR of the same
 * numbers. Each feature macro of 0.1.0 is defined, as 0.1.0's number,
 * 10099, and what it covers is there, with the type it has here: the names and
 * types are checked as this file compiles, the values as it runs. A macro
 * keeps its value once its release is out; LD_HAS_LIMITS, LD_HAS_BYTES and
 * LD_HAS_BYTEMAP, of the next release, are checked to be a release's
 * number until then.
 *
 * tests/version.sh, which ninja test runs too, checks the files: that each
 * LD_HAS_ macro names a header that exists, that each header has its
 * macro and includes <lightdata/version.h>, and that the tag keeps a
 * header and a library of two minor versions from linking.
 */

#include "test.h"
#include <lightdata/version.h>
#include <lightdata/array.h>
#include <lightdata/bytes.h>
#include <lightdata/bytemap.h>
#include <lightdata/hashmap.h>
#include <lightdata/limits.h>
#include <lightdata/list.h>
#include <lightdata/ringbuf.h>
#include <lightdata/sort.h>
#include <lightc/string.h>

_Static_assert(LD_VERSION_MAJOR >= 0 && LD_VERSION_MINOR >= 0 && LD_VERSION_PATCH >= 0,
               "the version's numbers are not negative");
_Static_assert(LD_VERSION_MINOR < 100 && LD_VERSION_PATCH < 100,
               "the minor and the patch are under 100, so that ld_version() is one version's alone");

#if !defined(LD_HAS_ARRAY) || !defined(LD_HAS_HASHMAP) || !defined(LD_HAS_LIST) || \
    !defined(LD_HAS_RINGBUF) || !defined(LD_HAS_SORT)
#error "<lightdata/version.h> lacks a feature macro of lightdata 0.1.0"
#endif
#ifndef LD_HAS_LIMITS
#error "<lightdata/version.h> lacks LD_HAS_LIMITS, which <lightdata/limits.h> has"
#endif
#ifndef LD_HAS_BYTES
#error "<lightdata/version.h> lacks LD_HAS_BYTES, which <lightdata/bytes.h> has"
#endif
#ifndef LD_HAS_BYTEMAP
#error "<lightdata/version.h> lacks LD_HAS_BYTEMAP, which <lightdata/bytemap.h> has"
#endif

/* What each covers, by its type. */
_Static_assert(sizeof(ld_array) > 0, "LD_HAS_ARRAY covers ld_array");
_Static_assert(sizeof(ld_hashmap) > 0, "LD_HAS_HASHMAP covers ld_hashmap");
_Static_assert(sizeof(ld_list) > 0 && sizeof(ld_list_node) > 0, "LD_HAS_LIST covers ld_list and ld_list_node");
_Static_assert(sizeof(ld_ringbuf) > 0, "LD_HAS_RINGBUF covers ld_ringbuf");
_Static_assert(sizeof(ld_limits) == 2 * sizeof(size_t), "LD_HAS_LIMITS covers ld_limits, of max_count and max_bytes");
_Static_assert(sizeof(ld_bytes) > 0, "LD_HAS_BYTES covers ld_bytes");
_Static_assert(sizeof(ld_bytemap) > 0 && LD_KEYS_BORROWED != LD_KEYS_COPIED,
               "LD_HAS_BYTEMAP covers ld_bytemap and its flags");
_Static_assert(__builtin_types_compatible_p(ld_hashmap, ld_bytemap), "ld_hashmap is the byte map");
_Static_assert(__builtin_types_compatible_p(typeof(&ld_sort),
                                            void (*)(void *, size_t, size_t, ld_sort_compare, void *)),
               "LD_HAS_SORT covers ld_sort");

/* Write value in decimal at out, and return the end of what it wrote. */
static char *put_decimal(char *out, int64_t value) {
    char digits[24];
    size_t count = 0;
    do {
        digits[count++] = (char)('0' + value % 10);
        value /= 10;
    } while (value > 0);
    while (count > 0) *out++ = digits[--count];
    return out;
}

static void test_the_version_string_is_the_three_numbers(void) {
    char expected[80];
    char *end = expected;
    end = put_decimal(end, LD_VERSION_MAJOR);
    *end++ = '.';
    end = put_decimal(end, LD_VERSION_MINOR);
    *end++ = '.';
    end = put_decimal(end, LD_VERSION_PATCH);
    const char *string = LD_VERSION_STRING;
    TEST_ASSERT_STR_EQ(string, lc_string_length(string), expected, (size_t)(end - expected));
    /* A string literal, whose size is its length and its NUL. */
    TEST_ASSERT_EQ(sizeof(LD_VERSION_STRING), (size_t)(end - expected) + 1);
}

static void test_ld_version_is_the_three_numbers_as_one(void) {
    TEST_ASSERT_EQ(ld_version(), LD_VERSION_MAJOR * 10000 + LD_VERSION_MINOR * 100 + LD_VERSION_PATCH);
    TEST_ASSERT_EQ(ld_version() / 10000, LD_VERSION_MAJOR);
    TEST_ASSERT_EQ(ld_version() / 100 % 100, LD_VERSION_MINOR);
    TEST_ASSERT_EQ(ld_version() % 100, LD_VERSION_PATCH);
}

static void test_the_abi_tag_is_of_the_major_and_the_minor(void) {
    char expected[80] = "ld_abi_";
    char *end = expected + lc_string_length(expected);
    end = put_decimal(end, LD_VERSION_MAJOR);
    *end++ = '_';
    end = put_decimal(end, LD_VERSION_MINOR);
    const char *tag = ld_version_text(LD_ABI_TAG);
    TEST_ASSERT_STR_EQ(tag, lc_string_length(tag), expected, (size_t)(end - expected));
}

/* A release's number: a version as ld_version() gives it, above 0, times
 * 100, plus 1 to 99. */
static bool is_release_number(int64_t value) {
    return value / 100 >= 1 && value % 100 >= 1;
}

static void test_each_feature_macro_is_its_releases_number(void) {
    TEST_ASSERT(is_release_number(LD_HAS_ARRAY));
    TEST_ASSERT(is_release_number(LD_HAS_HASHMAP));
    TEST_ASSERT(is_release_number(LD_HAS_LIST));
    TEST_ASSERT(is_release_number(LD_HAS_RINGBUF));
    TEST_ASSERT(is_release_number(LD_HAS_SORT));
    /* 0.1.0's, which each keeps. */
    TEST_ASSERT_EQ(LD_HAS_ARRAY, 10099);
    TEST_ASSERT_EQ(LD_HAS_HASHMAP, 10099);
    TEST_ASSERT_EQ(LD_HAS_LIST, 10099);
    TEST_ASSERT_EQ(LD_HAS_RINGBUF, 10099);
    TEST_ASSERT_EQ(LD_HAS_SORT, 10099);
    /* The next release's, 0.2.0's, until it is out. */
    TEST_ASSERT(is_release_number(LD_HAS_LIMITS));
    TEST_ASSERT_EQ(LD_HAS_LIMITS, 20099);
    TEST_ASSERT(is_release_number(LD_HAS_BYTES));
    TEST_ASSERT_EQ(LD_HAS_BYTES, 20099);
    TEST_ASSERT(is_release_number(LD_HAS_BYTEMAP));
    TEST_ASSERT_EQ(LD_HAS_BYTEMAP, 20099);
}

/* #if takes each macro, as a program may test it. */
static void test_if_takes_each_feature_macro(void) {
    int found = 0;
#if LD_HAS_ARRAY
    found++;
#endif
#if LD_HAS_HASHMAP
    found++;
#endif
#if LD_HAS_LIST
    found++;
#endif
#if LD_HAS_RINGBUF
    found++;
#endif
#if LD_HAS_SORT
    found++;
#endif
#if LD_HAS_LIMITS
    found++;
#endif
#if LD_HAS_BYTES
    found++;
#endif
#if LD_HAS_BYTEMAP
    found++;
#endif
#if LD_VERSION_MAJOR * 10000 + LD_VERSION_MINOR * 100 + LD_VERSION_PATCH >= 1
    found++;
#endif
    TEST_ASSERT_EQ(found, 9);
}

int main(int argc, char **argv, char **envp) {
    (void)envp;
    test_init(argc, argv);

    TEST_RUN(test_the_version_string_is_the_three_numbers);
    TEST_RUN(test_ld_version_is_the_three_numbers_as_one);
    TEST_RUN(test_the_abi_tag_is_of_the_major_and_the_minor);
    TEST_RUN(test_each_feature_macro_is_its_releases_number);
    TEST_RUN(test_if_takes_each_feature_macro);
    return test_main();
}
