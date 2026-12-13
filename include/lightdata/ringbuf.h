#ifndef LIGHTDATA_RINGBUF_H
#define LIGHTDATA_RINGBUF_H

#include <lightc/types.h>

/*
 * Ring buffer — fixed-size circular buffer.
 * Lock-free for single-producer single-consumer (SPSC).
 * Great for event queues, I/O buffers, producer-consumer patterns.
 * Capacity must be a power of 2 (for fast modulo via bitmask).
 *
 *   ld_ringbuf ring = ld_ringbuf_create(sizeof(int32_t), 1024);
 *   int32_t val = 42;
 *   ld_ringbuf_push(&ring, &val);
 *   ld_ringbuf_pop(&ring, &val);  // val == 42
 *   ld_ringbuf_destroy(&ring);
 *
 * Threads. One thread is the producer, the only one that pushes, and one
 * is the consumer, the only one that pops or peeks; they may be the same
 * thread, and a role passes to another thread only through something that
 * orders the two, such as a lock or a join. While they run, any number of
 * other threads may call count, is_empty and is_full, whose comments say
 * what each answer means to the producer, to the consumer and to another
 * thread. Clear needs the producer and the consumer quiet, as its comment
 * says, and destroy needs every other thread out of the buffer. Push, pop,
 * peek, count, is_empty, is_full and clear take no lock, allocate nothing
 * and make no system call.
 *
 * Misuse, and the answer each function gives it, the same in every build;
 * README.md's "Misuse" gives the rule. An error is an lc_result's .error.
 * An answer after "From 0.1.0" is one that a change before that release
 * makes, in place of the answer before it, which the code gives until
 * then.
 *
 *   A NULL ring, element or    Undefined: each is declared nonnull.
 *   out
 *   No memory, or a capacity   create: a ring with no buffer, as destroy
 *   that cannot be sized       leaves one, and no error. min_capacity
 *                              cannot be sized when it is above
 *                              SIZE_MAX / 2 + 1, or when the power of 2
 *                              it rounds up to, times element_size, does
 *                              not fit in a size_t. From 0.1.0,
 *                              ld_ringbuf_init returns LC_ERR_NOMEM or
 *                              LC_ERR_INVAL, and create is gone.
 *   A full ring                push: LC_ERR_FULL. A ring with no buffer is
 *                              full.
 *   An empty ring              pop: false. peek: NULL.
 *   A broken count found       Not looked for: undefined.
 *   A change during a pass     The ring has no pass of its own. What peek
 *                              gives stays until the consumer's next pop.
 *   Threads                    As Threads above says. A push from a thread
 *                              that is not the producer, a pop or a peek
 *                              from one that is not the consumer, a clear
 *                              while either is in a call, and a destroy
 *                              while any other thread is in the buffer
 *                              are a data race: undefined, and not
 *                              detected.
 *   After destroy              A ring with no buffer: push says
 *                              LC_ERR_FULL, pop false and peek NULL, and
 *                              count is 0. It may be destroyed again.
 *   Never made                 Undefined.
 */

typedef struct {
    uint8_t *data;
    size_t   element_size;
    size_t   capacity;      /* always power of 2 */
    size_t   mask;           /* capacity - 1, for fast modulo */
    /* head/tail are atomic so the SPSC contract above actually holds: the
     * producer publishes a slot write with a release store to `tail`, and the
     * consumer observes it (and the data) with an acquire load — and vice versa
     * for `head`. A single-threaded caller is unaffected. */
    _Atomic(size_t) head;    /* read position (owned by the consumer) */
    _Atomic(size_t) tail;    /* write position (owned by the producer) */
} ld_ringbuf;

/* Create ring buffer. Capacity is rounded up to next power of 2. When the
 * buffer cannot be allocated, or its size does not fit in a size_t, the
 * ring has no buffer, and its push says LC_ERR_FULL. */
ld_ringbuf ld_ringbuf_create(size_t element_size, size_t min_capacity);

/* Free the buffer. The ring then has none, as Misuse above says. A NULL
 * ring is undefined. */
[[gnu::nonnull(1)]]
void ld_ringbuf_destroy(ld_ringbuf *ring);

/* Push element to tail. error = LC_ERR_FULL if full, or if the ring has no
 * buffer. Only the producer may call it. A NULL ring or element is
 * undefined. */
[[nodiscard, gnu::nonnull(1, 2)]]
lc_result ld_ringbuf_push(ld_ringbuf *ring, const void *element);

/* Pop element from head. Returns false if empty. Only the consumer may
 * call it. A NULL ring or out is undefined. */
[[gnu::nonnull(1, 2)]]
bool ld_ringbuf_pop(ld_ringbuf *ring, void *out);

/* Peek at head without removing. Returns NULL if empty. Only the consumer
 * may call it, and the element stays where it points until the consumer's
 * next pop. A NULL ring is undefined. */
[[gnu::nonnull(1)]]
void *ld_ringbuf_peek(const ld_ringbuf *ring);

/*
 * Get the number of elements in the buffer, never more than its capacity.
 *
 * To the producer and the consumer it is exact when read, and until that
 * side's next call the other side can move it only one way: down for the
 * producer, as the consumer pops, so the producer's next capacity - count
 * pushes succeed; up for the consumer, as the producer pushes, so the
 * consumer's next count pops succeed.
 *
 * To any other thread it is a hint, which may be stale by the time it
 * returns. It reads head, then tail, so it is never less than the number
 * the buffer held at any moment between the two reads: if the producer
 * and the consumer keep at least k elements in the buffer, it is at least
 * k. It can be more than the buffer ever held at once, as pushes made
 * between the reads count and pops made between them do not, up to the
 * capacity, which it never exceeds.
 *
 * A NULL ring is undefined.
 */
[[gnu::nonnull(1)]]
size_t ld_ringbuf_count(const ld_ringbuf *ring);

/*
 * Tell whether the buffer is empty.
 *
 * To the producer, true holds until its next push, and false may have
 * turned true since, as the consumer pops. To the consumer, false holds
 * until its next pop, and true may have turned false since, as the
 * producer pushes.
 *
 * To any other thread it reads head, then tail, as count does, and is true
 * exactly when count would be 0. True means the buffer was empty from the
 * first read to the second, so a buffer that the producer and the
 * consumer never let go empty never gives true. False means it held an
 * element at some moment of the call; it may be empty by the time the
 * call returns.
 *
 * A NULL ring is undefined.
 */
[[gnu::nonnull(1)]]
bool ld_ringbuf_is_empty(const ld_ringbuf *ring);

/*
 * Tell whether the buffer is full, holding as many elements as its
 * capacity.
 *
 * To the producer, false holds until its next push, which then succeeds,
 * and true may have turned false since, as the consumer pops. To the
 * consumer, true holds until its next pop, and false may have turned true
 * since, as the producer pushes.
 *
 * To any other thread it is count == capacity, with count's excess: false
 * means the buffer was not full at any moment between the two reads, but
 * true may be said of a buffer that was never full.
 *
 * A NULL ring is undefined.
 */
[[gnu::nonnull(1)]]
bool ld_ringbuf_is_full(const ld_ringbuf *ring);

/*
 * Remove all elements, setting head and tail back to 0.
 *
 * The producer and the consumer must be quiet: neither may be in a call on
 * the buffer while it runs, and each must be ordered after it, as by a
 * lock, a join or the start of its thread, before its next call. Another
 * thread that calls count meanwhile still gets no more than the capacity,
 * but none of the rest that count, is_empty and is_full promise it.
 *
 * A NULL ring is undefined.
 */
[[gnu::nonnull(1)]]
void ld_ringbuf_clear(ld_ringbuf *ring);

#endif
