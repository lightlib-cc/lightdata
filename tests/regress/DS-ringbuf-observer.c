/*
 * DS-ringbuf-observer — a thread other than a ring's producer and consumer
 * must not be told that the ring is empty while it never is.
 *
 * ringbuf.h promises such a thread that ld_ringbuf_is_empty reads head,
 * then tail, as ld_ringbuf_count does, and is true only if the ring was
 * empty from the one read to the other. Its two loads were the operands of
 * one ==, in no order, and the compiler read tail first: when a push and a
 * pop both landed between the two reads, head had reached the tail already
 * read, and a ring that always held an element was called empty, though
 * count, which read head first, never said 0 of it. is_empty now reads
 * head, then tail, in two statements.
 *
 * A producer and a consumer keep one or two elements in a ring for a
 * second, while this thread calls is_empty and count in a loop.
 */

#include "test.h"
#include <lightc/thread.h>
#include <lightc/time.h>
#include <lightdata/ringbuf.h>
#include <stdatomic.h>

#define RUN_MS 1000

static ld_ringbuf ring;
static _Atomic(bool) stop;

/* Pushes only while its count, which is exact for it, says one element or
 * none: the ring then holds at most two. */
static int32_t producer(void *arg) {
    (void)arg;
    uint64_t next = 1;
    while (!atomic_load_explicit(&stop, memory_order_relaxed)) {
        if (ld_ringbuf_count(&ring) > 1) continue;
        if (!lc_is_err(ld_ringbuf_push(&ring, &next))) next++;
    }
    return 0;
}

/* Pops only while its count says two elements or more: the ring then
 * holds at least one, from the first push before the threads start. */
static int32_t consumer(void *arg) {
    (void)arg;
    uint64_t v;
    while (!atomic_load_explicit(&stop, memory_order_relaxed)) {
        if (ld_ringbuf_count(&ring) < 2) continue;
        (void)ld_ringbuf_pop(&ring, &v);
    }
    return 0;
}

/* A ring that is never empty is never called empty by a third thread. */
static void test_a_ring_never_empty_is_never_called_empty(void) {
    ring = ld_ringbuf_create(sizeof(uint64_t), 8);
    TEST_REQUIRE_NOT_NULL(ring.data);
    uint64_t first = 0;
    TEST_REQUIRE_OK(ld_ringbuf_push(&ring, &first));

    lc_thread p, c;
    TEST_REQUIRE_OK(lc_thread_create(&p, producer, NULL));
    TEST_REQUIRE_OK(lc_thread_create(&c, consumer, NULL));

    int64_t deadline = lc_time_monotonic_ms() + RUN_MS;
    uint64_t looks = 0, called_empty = 0, counted_none = 0;
    do {
        for (int i = 0; i < 256; i++, looks++) {
            if (ld_ringbuf_is_empty(&ring)) called_empty++;
            if (ld_ringbuf_count(&ring) == 0) counted_none++;
        }
    } while (lc_time_monotonic_ms() < deadline);
    atomic_store_explicit(&stop, true, memory_order_relaxed);
    lc_thread_join(&p);
    lc_thread_join(&c);

    TEST_ASSERT_EQ(called_empty, (uint64_t)0);
    TEST_ASSERT_EQ(counted_none, (uint64_t)0);
    TEST_ASSERT(looks > 0);
    /* The two sides ran: the ring moved past its first element. */
    TEST_ASSERT(atomic_load(&ring.tail) > 1);
    TEST_ASSERT(!ld_ringbuf_is_empty(&ring));
    ld_ringbuf_destroy(&ring);
}

int main(int argc, char **argv, char **envp) {
    (void)envp;
    test_init(argc, argv);
    TEST_RUN(test_a_ring_never_empty_is_never_called_empty);
    return test_main();
}
