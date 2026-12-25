/*
 * DS-ringbuf-create-silent — making a ring buffer must say when it fails:
 * LC_ERR_NOMEM when its buffer cannot be had, whether the heap refuses it
 * or its size in bytes does not fit in a size_t. The ring it leaves then
 * holds nothing, a destroy accepts it, and a push on it, which only a
 * program that went on past the error makes, stops the program.
 *
 * ld_ringbuf_create returned the ring alone, so it had no way to say that
 * it failed. A ring whose buffer could not be had came back with no buffer
 * and no error, and the program went on with it as if it were made; its
 * pushes then said LC_ERR_FULL, which tells a producer to wait for room,
 * not that there was never memory for any. ld_ringbuf_init replaces it: it
 * returns an lc_result with the error, and a push on a ring with no buffer
 * traps.
 *
 * The program reaches both functions through weak declarations of its
 * own, which the linker resolves to NULL where the library has no such
 * function, so it builds against a tree that has only create and against
 * one that has only init. Where it has init, ringbuf.h declares it too,
 * and the declaration here only makes the reference weak. Where it has
 * only create, the program makes its rings with create, which says
 * nothing: a ring it made counts as made, so the program fails by its
 * first assertion, and a push on a ring that has no buffer returns.
 * A weak reference takes no object out of liblightdata.a, and init is in
 * an object of its own from the change that made the containers allocate
 * through lightc's allocator, src/plain.c, which nothing else here names:
 * so tests/regress/DS-ringbuf-create-silent.ldflags names it to the
 * linker as undefined, -Wl,--undefined=ld_ringbuf_init, which takes that
 * object out where the library has it, and is nothing where it does not.
 *
 * A buffer that cannot be had is one of 2^60 bytes: it fits in a size_t,
 * but no address space of x86_64 or aarch64 holds it.
 */

#include "test.h"
#include "misuse.h"
#include <lightdata/ringbuf.h>

[[gnu::weak]] lc_result ld_ringbuf_init(ld_ringbuf *ring, size_t element_size, size_t min_capacity);
[[gnu::weak]] ld_ringbuf ld_ringbuf_create(size_t element_size, size_t min_capacity);

#define NO_MEMORY_SIZE      ((size_t)1 << 20)   /* 2^20 bytes */
#define NO_MEMORY_CAPACITY  ((size_t)1 << 40)   /* times 2^40: 2^60 bytes */

/* Makes a ring with whichever of the two the library has, and says what
 * that one said: create says nothing, so its ring counts as made. */
static lc_result make_ring(ld_ringbuf *ring, size_t element_size, size_t min_capacity) {
    if (ld_ringbuf_init != NULL) return ld_ringbuf_init(ring, element_size, min_capacity);
    if (ld_ringbuf_create == NULL) return lc_err(LC_ERR_NOSYS);
    *ring = ld_ringbuf_create(element_size, min_capacity);
    return lc_ok(0);
}

/* A ring whose buffer cannot be had says LC_ERR_NOMEM, and holds no
 * buffer; destroy accepts it, as many times as it is called. */
static void test_a_buffer_that_cannot_be_had_says_no_memory(void) {
    ld_ringbuf ring;
    lc_result made = make_ring(&ring, NO_MEMORY_SIZE, NO_MEMORY_CAPACITY);
    TEST_ASSERT_EQ(made.error, (int32_t)LC_ERR_NOMEM);
    TEST_ASSERT_NULL(ring.data);
    TEST_ASSERT_EQ(ring.capacity, (size_t)0);
    uint64_t out = 7;
    TEST_ASSERT(!ld_ringbuf_pop(&ring, &out));
    TEST_ASSERT_EQ(out, (uint64_t)7);
    TEST_ASSERT_NULL(ld_ringbuf_peek(&ring));
    TEST_ASSERT_EQ(ld_ringbuf_count(&ring), (size_t)0);
    ld_ringbuf_destroy(&ring);
    ld_ringbuf_destroy(&ring);
}

/* A ring whose size cannot be sized says LC_ERR_NOMEM too, as no memory
 * holds it: a capacity whose product with the element size wraps, and one
 * with no power of 2 to round up to in a size_t. */
static void test_a_size_that_cannot_be_sized_says_no_memory(void) {
    ld_ringbuf ring;
    TEST_ASSERT_EQ(make_ring(&ring, 16, (size_t)1 << 60).error, (int32_t)LC_ERR_NOMEM);
    TEST_ASSERT_NULL(ring.data);
    ld_ringbuf_destroy(&ring);
    TEST_ASSERT_EQ(make_ring(&ring, 1, SIZE_MAX).error, (int32_t)LC_ERR_NOMEM);
    TEST_ASSERT_NULL(ring.data);
    ld_ringbuf_destroy(&ring);
}

/* A push on a ring whose buffer could not be had stops the program: it
 * does not say LC_ERR_FULL, and so does not leave a producer waiting. */
static int32_t push_after_a_failed_make(void) {
    ld_ringbuf ring;
    (void)make_ring(&ring, NO_MEMORY_SIZE, NO_MEMORY_CAPACITY);
    if (ring.data != NULL) return MISUSE_STEP_SETUP;
    uint64_t element = 1;
    (void)ld_ringbuf_push(&ring, &element);
    return MISUSE_WENT_ON;
}

static void test_a_push_on_a_ring_not_made_traps(void) {
    misuse_expect_trap(push_after_a_failed_make, "ld_ringbuf_push");
}

/* A ring whose buffer can be had is made, and works. */
static void test_a_buffer_that_can_be_had_is_made(void) {
    ld_ringbuf ring;
    TEST_REQUIRE_OK(make_ring(&ring, sizeof(uint64_t), 5));
    TEST_REQUIRE_NOT_NULL(ring.data);
    TEST_ASSERT_EQ(ring.capacity, (size_t)8);
    uint64_t v = 42, out = 0;
    TEST_ASSERT_OK(ld_ringbuf_push(&ring, &v));
    TEST_ASSERT(ld_ringbuf_pop(&ring, &out));
    TEST_ASSERT_EQ(out, (uint64_t)42);
    ld_ringbuf_destroy(&ring);
}

int main(int argc, char **argv, char **envp) {
    (void)envp;
    test_init(argc, argv);
    TEST_RUN(test_a_buffer_that_cannot_be_had_says_no_memory);
    TEST_RUN(test_a_size_that_cannot_be_sized_says_no_memory);
    TEST_RUN(test_a_push_on_a_ring_not_made_traps);
    TEST_RUN(test_a_buffer_that_can_be_had_is_made);
    return test_main();
}
