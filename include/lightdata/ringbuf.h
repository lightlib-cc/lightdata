#ifndef LIGHTDATA_RINGBUF_H
#define LIGHTDATA_RINGBUF_H

#include <lightc/types.h>
#include <lightdata/version.h>

/*
 * Ring buffer — fixed-size circular buffer.
 * Lock-free for single-producer single-consumer (SPSC).
 * Great for event queues, I/O buffers, producer-consumer patterns.
 * Its capacity is a power of 2, min_capacity rounded up, so that an index
 * is taken modulo the capacity with a mask.
 *
 *   ld_ringbuf ring;
 *   lc_result made = ld_ringbuf_init(&ring, sizeof(int32_t), 1000);
 *   if (lc_is_err(made)) return made;   // LC_ERR_NOMEM, or LC_ERR_INVAL
 *                                       // its capacity is now 1024
 *   int32_t val = 42;
 *   if (lc_is_err(ld_ringbuf_push(&ring, &val))) { ... }   // full
 *   ld_ringbuf_pop(&ring, &val);        // val == 42
 *   ld_ringbuf_destroy(&ring);
 *
 * A ring with no buffer. ld_ringbuf_init makes a ring, and when it fails
 * it leaves one with no buffer, as ld_ringbuf_destroy does; a ring that is
 * all zero, as in static storage or memory from lc_heap_allocate_zeroed,
 * is one too. Such a ring is not made: its capacity is 0, so pop says
 * false, peek NULL and count 0, is_empty and is_full say true, and clear
 * and destroy do nothing. A push on it stops the program, as only a
 * mistake of the program makes one: LC_ERR_FULL, the answer of a ring of
 * capacity 0, would have its producer wait for room that never comes.
 * ld_ringbuf_init makes it a ring again.
 *
 * The fields of the struct are the ring's own: a program writes them only
 * by zeroing the ring, which makes one with no buffer, and reads and
 * writes them otherwise only through these functions. ld_ringbuf_check
 * finds what a stray write into them breaks, as far as it can tell.
 *
 * Threads. One thread is the producer, the only one that pushes, and one
 * is the consumer, the only one that pops or peeks; they may be the same
 * thread, and a role passes to another thread only through something that
 * orders the two, such as a lock or a join. While they run, any number of
 * other threads may call count, is_empty and is_full, whose comments say
 * what each answer means to the producer, to the consumer and to another
 * thread. Clear needs the producer and the consumer quiet, as its comment
 * says, and init and destroy need every other thread out of the buffer,
 * so something such as the start of a thread, a lock or a join must order
 * init before another thread's first call. Check may be called by the
 * producer and the consumer as they run, and by another thread while they
 * are quiet, as its comment says.
 *
 * Hostile input. The ring never grows: init fixes its capacity, the
 * smallest power of 2 no less than min_capacity, so below twice it, or 1,
 * and its buffer, that many elements of element_size bytes, which is all
 * the memory it ever holds. That capacity is its limit: a producer that
 * input makes push faster than the consumer pops meets LC_ERR_FULL, at
 * once, and never makes the ring take more memory; it drops the element,
 * or tries again later, as the program decides. Each call takes a bounded
 * number of steps, whatever the other side does, and none waits, spins or
 * takes a lock: push and pop O(1) and a copy of one element; peek, count,
 * is_empty, is_full, clear and check O(1); init and destroy O(1) and one
 * heap call. The ring has no key and compares no elements, so no call
 * takes time that depends on what an element holds.
 *
 * Misuse, and the answer each function gives it, the same in every build
 * but for what LD_PARANOID adds; README.md's "Misuse" gives the rule. An
 * error is an lc_result's .error. A trap is __builtin_trap() in push, pop
 * and clear, which ends the process at once, by SIGILL on x86_64 and
 * SIGTRAP on aarch64, prints nothing and makes no system call, as they
 * promise; and lc_panic elsewhere, which names the call and ends the
 * process.
 *
 *   A NULL ring, element or    Undefined: each is declared nonnull.
 *   out
 *   An element size of 0       init: LC_ERR_INVAL, and a ring with no
 *                              buffer.
 *   A capacity that cannot     init: LC_ERR_NOMEM, as for no memory, and
 *   be sized                   a ring with no buffer. min_capacity cannot
 *                              be sized when it is above SIZE_MAX / 2 + 1,
 *                              or when the power of 2 it rounds up to,
 *                              times element_size, does not fit in a
 *                              size_t: no memory holds such a buffer.
 *   No memory                  init: LC_ERR_NOMEM, and a ring with no
 *                              buffer.
 *   A full ring                push: LC_ERR_FULL; the ring is as it was.
 *   An empty ring              pop: false. peek: NULL.
 *   A ring with no buffer      push: a trap. The rest answer as for a ring
 *                              of capacity 0, as said above.
 *   A ring made again while    init: the buffer is never freed, as init
 *   it has a buffer            reads nothing of the ring it makes. Destroy
 *                              it first.
 *   A broken ring, such as a   check: a trap, through lc_panic, which
 *   mask that is not the       names the invariant that broke. The other
 *   capacity less 1            functions do not look for one: undefined.
 *                              In a build with LD_PARANOID each that may
 *                              change the ring checks it as it returns:
 *                              init and destroy trap as check does, and
 *                              push, pop and clear with __builtin_trap(),
 *                              naming nothing (see check's comment).
 *   A change during a pass     The ring has no pass of its own. What peek
 *                              gives stays until the consumer's next pop.
 *   Threads                    As Threads above says. A push from a thread
 *                              that is not the producer, a pop or a peek
 *                              from one that is not the consumer, a clear
 *                              while either is in a call, and an init or
 *                              a destroy while any other thread is in the
 *                              buffer are a data race: undefined, and not
 *                              detected. A check from another thread
 *                              while they run may trap on a sound ring
 *                              (see its comment).
 *   After destroy              A ring with no buffer, as said above: it
 *                              may be destroyed again, and made again by
 *                              init.
 *   Never made                 Undefined, but for a ring that is all
 *                              zero, which is one with no buffer.
 *
 * Promises, for each function: whether it calls lightc's heap, which
 * system calls it may make, whether a signal handler and the child of a
 * raw clone may call it, and which threads may.
 *
 *               Heap        System calls   Handler, clone   Threads
 *   init        allocates   heap, P        no               alone
 *   destroy     frees       heap, P        no               alone
 *   push        no          none           yes              producer
 *   pop         no          none           yes              consumer
 *   peek        no          none           yes              consumer
 *   count       no          none           yes              any
 *   is_empty    no          none           yes              any
 *   is_full     no          none           yes              any
 *   clear       no          none           yes              quiet
 *   check       no          trap           yes              a side, or
 *                                                           any when quiet
 *
 *   allocates  lc_heap_allocate of the buffer, when init can size it.
 *   frees      lc_heap_free of the buffer.
 *   heap       the heap's, as it maps and unmaps memory. Neither a signal
 *              handler nor the child of a raw clone may make a heap call
 *              (<lightc/heap.h>), so neither may call init or destroy.
 *   none       none in any build: push, pop and clear stop the program,
 *              where they do, with __builtin_trap(), which makes none
 *              (Misuse, above).
 *   trap       lc_panic's, to stop the program when the ring is broken: a
 *              write to fd 2 and SIGABRT, which a signal handler and the
 *              child of a raw clone may make.
 *   P          a trap, in a build with LD_PARANOID only, where the
 *              function checks the ring as it returns. Else none.
 *   alone      no other thread in the ring while it runs (Threads, above).
 *   producer,  the one thread of that role (Threads, above).
 *   consumer
 *   any        any thread, at any time, with what its comment says the
 *              answer means to it.
 *   quiet      the producer and the consumer quiet, as clear's comment
 *              says.
 *   a side     the producer or the consumer, between its own calls, as
 *              check's comment says.
 *
 * A signal handler is one more caller, as a thread is, and may hold a
 * role as a thread may: a handler that pushes is the producer, so no
 * other push may run while it does, the one it may have interrupted among
 * them.
 */

typedef struct {
    uint8_t *data;          /* the buffer, or NULL when the ring has none */
    size_t   element_size;
    size_t   capacity;      /* a power of 2, or 0 with no buffer */
    size_t   mask;           /* capacity - 1, for fast modulo; 0 with no buffer */
    /* head/tail are atomic so the SPSC contract above actually holds: the
     * producer publishes a slot write with a release store to `tail`, and the
     * consumer observes it (and the data) with an acquire load — and vice versa
     * for `head`. A single-threaded caller is unaffected. */
    _Atomic(size_t) head;    /* read position (owned by the consumer) */
    _Atomic(size_t) tail;    /* write position (owned by the producer) */
} ld_ringbuf;

/*
 * Make an empty ring of at least min_capacity elements of element_size
 * bytes. Its capacity is the smallest power of 2 no less than
 * min_capacity, so 1 for a min_capacity of 0, and its buffer, which holds
 * that many elements, comes from lightc's heap.
 *
 * error = LC_ERR_INVAL for an element_size of 0. error = LC_ERR_NOMEM
 * when the heap cannot give the buffer, and when min_capacity cannot be
 * sized: above SIZE_MAX / 2 + 1, or rounded up to a power of 2 whose
 * product with element_size does not fit in a size_t. No memory holds a
 * buffer of that size either, so it gets the answer of one too large for
 * the heap, as in the array and the hash map: a caller has one answer for
 * a buffer too large to have, whichever side of SIZE_MAX its size is.
 *
 * It writes the whole of *ring and reads none of it. When it fails, the
 * ring is one with no buffer, as the top comment says: destroy accepts
 * it, and a push on it traps. A ring that has a buffer loses it to init,
 * which cannot see it: destroy it first. No other thread may be in the
 * ring while init runs. A NULL ring is undefined.
 */
[[nodiscard, gnu::nonnull(1)]]
lc_result ld_ringbuf_init(ld_ringbuf *ring, size_t element_size, size_t min_capacity);

/* Free the buffer. The ring then has none, as the top comment says: it
 * may be destroyed again, or made again by init. A NULL ring is
 * undefined. */
[[gnu::nonnull(1)]]
void ld_ringbuf_destroy(ld_ringbuf *ring);

/* Push element to tail. error = LC_ERR_FULL if full; the ring is then as
 * it was. Only the producer may call it. On a ring with no buffer it
 * traps, as the top comment says. A NULL ring or element is undefined. */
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

/*
 * Check the ring's invariants: return when each holds, and stop the
 * program with lc_panic, naming ld_ringbuf_check and the invariant that
 * does not, when one does not, as a stray write into the struct can make.
 * They are, in the order it checks them:
 *
 *   - A ring with no buffer has every field 0, as the top comment says:
 *     no element size, capacity or mask, and a head and a tail of 0.
 *   - A ring with a buffer has an element size above 0, a capacity that
 *     is a power of 2, a mask of the capacity less 1, and a buffer whose
 *     size in bytes, the capacity times the element size, fits in a
 *     size_t.
 *   - It holds no more elements than its capacity: tail - head, which
 *     never wraps, is at most the capacity.
 *
 * It cannot see whether the buffer is as large as that product, as
 * lightc's heap does not say how large a block is, nor anything of the
 * elements, which are the caller's bytes.
 *
 * It takes constant time, allocates nothing, changes nothing, takes no
 * lock and makes no system call but lc_panic's. It reads head, then tail,
 * as count does, so:
 *
 *   - The producer and the consumer may each call it while the other side
 *     runs, between their own calls: one of the two indices is their own,
 *     so the count is exact to them when read, as count's comment says,
 *     and never above the capacity.
 *   - Any other thread may call it only while both are quiet, as for
 *     clear: to it, head and tail, read one after the other, may be
 *     further apart than the capacity while the two sides run, as count's
 *     comment says, and the check would take that for a broken ring.
 *
 * A build with LD_PARANOID defined calls it as each function that may
 * change the ring returns, as README.md says, from the thread that called
 * that function: init and destroy call it. Push, pop and clear promise to
 * make no system call, so there they check the same invariants but, when
 * one does not hold, stop the program with __builtin_trap(), as push does
 * on a ring with no buffer: by SIGILL on x86_64 and SIGTRAP on aarch64,
 * printing nothing, and with no system call in that build either. The
 * trap's address leads to the check, and ld_ringbuf_check of the ring
 * names the invariant. A NULL ring is undefined.
 */
[[gnu::nonnull(1)]]
void ld_ringbuf_check(const ld_ringbuf *ring);

#endif
