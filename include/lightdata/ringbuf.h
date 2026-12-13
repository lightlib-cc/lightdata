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

/* Create ring buffer. Capacity is rounded up to next power of 2. */
ld_ringbuf ld_ringbuf_create(size_t element_size, size_t min_capacity);

/* Free the buffer. */
void ld_ringbuf_destroy(ld_ringbuf *ring);

/* Push element to tail. error = LC_ERR_FULL if full. */
[[nodiscard]] lc_result ld_ringbuf_push(ld_ringbuf *ring, const void *element);

/* Pop element from head. Returns false if empty. */
bool ld_ringbuf_pop(ld_ringbuf *ring, void *out);

/* Peek at head without removing. Returns NULL if empty. */
void *ld_ringbuf_peek(const ld_ringbuf *ring);

/* Number of elements currently in the buffer. */
size_t ld_ringbuf_count(const ld_ringbuf *ring);

/* Is the buffer empty? */
bool ld_ringbuf_is_empty(const ld_ringbuf *ring);

/* Is the buffer full? */
bool ld_ringbuf_is_full(const ld_ringbuf *ring);

/* Remove all elements. */
void ld_ringbuf_clear(ld_ringbuf *ring);

#endif
