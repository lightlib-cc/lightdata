#ifndef LIGHTDATA_RINGBUF_H
#define LIGHTDATA_RINGBUF_H

#include <lightc/allocator.h>
#include <lightc/types.h>
#include <lightdata/limits.h>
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
 * Memory. The ring's buffer comes from the allocator it is made with
 * (<lightc/allocator.h>): lightc's heap for ld_ringbuf_init, the caller's
 * choice for ld_ringbuf_init_with, of pages, an arena or a buffer the
 * caller gives. The ring keeps that allocator while it has the buffer,
 * and destroy passes the buffer's size to its free, as lightc's allocator
 * asks. The buffer is aligned to 16 bytes, whatever the allocator.
 *
 * Limits (<lightdata/limits.h>). ld_ringbuf_init_with takes limits,
 * max_count and max_bytes, each LD_NO_LIMIT for none, and ld_ringbuf_init
 * none; the ring keeps them while it has its buffer, as it does its
 * capacity, and no call changes them. max_bytes bounds the buffer, which
 * is all the ring holds from its allocator: init refuses one of more
 * bytes, with LC_ERR_NOSPC, before it allocates. max_count bounds the
 * elements it holds at once, below its capacity, which is a power of 2,
 * when it is lower: the ring keeps the lower of the two as its max_count,
 * and a push that would hold more than it is refused with LC_ERR_NOSPC,
 * where one past the capacity says LC_ERR_FULL. push_n, reserve and
 * commit take no more than max_count allows, as they take no more than
 * the capacity does.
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
 * Threads. One thread is the producer, the only one that pushes, with
 * push, push_n or reserve and commit, and one is the consumer, the only
 * one that pops or peeks, with pop, pop_n, peek or peek_span and release;
 * they may be the same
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
 * the memory it ever holds, and which max_bytes bounds when min_capacity
 * comes from input. That capacity, or max_count below it, is its limit: a
 * producer that input makes push faster than the consumer pops meets
 * LC_ERR_FULL, or LC_ERR_NOSPC at max_count, at once, and never makes the
 * ring take more memory; it drops the element, or tries again later, as
 * the program decides. Each call takes a bounded
 * number of steps, whatever the other side does, and none waits, spins or
 * takes a lock: push and pop O(1) and a copy of one element; push_n and
 * pop_n O(1) and a copy of the k elements they move, k at most the
 * capacity, whatever n is asked; peek, reserve, commit, peek_span,
 * release, count, is_empty, is_full, clear and check O(1); init and
 * destroy O(1) and one call of the allocator. The ring has no key and
 * compares no elements, so no call takes time that depends on what an
 * element holds.
 *
 * Spans. reserve and commit split a push in two, so that the producer
 * writes its elements in place, as a read from a socket does into the span
 * reserve gives, with no copy between: reserve gives the free slots from
 * the tail on, as many as follow one another before the end of the buffer
 * wraps them round, and commit makes the first n of them elements, which
 * the consumer then sees. peek_span and release split a pop the same way:
 * peek_span gives the elements from the head on, as many as follow one
 * another, to read in place, as a write to a socket does, and release
 * frees the first n. A span is one run of memory, so it holds fewer slots
 * than are free, or elements than are held, when those wrap round the
 * end; a second call after the commit or the release gives the rest. Each
 * side keeps the order of push and pop: the bytes the producer writes
 * into the span before its commit are in place for the consumer once it
 * sees them, and the consumer's reads of a span are done before the
 * producer may write its slots again.
 *
 * Misuse, and the answer each function gives it, the same in every build
 * but for what LD_PARANOID adds; README.md's "Misuse" gives the rule. An
 * error is an lc_result's .error. A trap is __builtin_trap() in push, pop,
 * clear and every function of the spans and of n elements, which ends the
 * process at once, by SIGILL on x86_64 and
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
 *                              size_t: no memory holds such a buffer. So
 *                              too past max_bytes.
 *   A limit of 0               init_with: LC_ERR_INVAL, and a ring with no
 *                              buffer.
 *   Past a limit               init_with: LC_ERR_NOSPC, when the buffer
 *                              would be larger than max_bytes, and a ring
 *                              with no buffer. push: LC_ERR_NOSPC, when
 *                              the ring holds max_count elements, below
 *                              its capacity; the ring is as it was.
 *                              push_n: as many as max_count leaves room
 *                              for, 0 at it. reserve: a span of no more,
 *                              and NULL at it.
 *   No memory                  init: LC_ERR_NOMEM, when the allocator
 *                              cannot give the buffer, and a ring with no
 *                              buffer.
 *   An allocator that is none  init: the allocator stops the program, in
 *   of lightc's, as a zeroed   lightc, by a trap. check: a trap, naming
 *   one                        it, on a ring whose allocator a stray
 *                              write changed.
 *   A full ring                push: LC_ERR_FULL; the ring is as it was.
 *                              push_n: as many as there is room for, 0
 *                              when full. reserve: a span of 0, and NULL.
 *   An empty ring              pop: false. peek: NULL. pop_n: 0.
 *                              peek_span: a span of 0, and NULL.
 *   A range whose size wraps   push_n and pop_n: LC_ERR_INVAL, when n
 *                              times the element size does not fit in a
 *                              size_t; no element is moved, and the ring
 *                              is as it was.
 *   A count past the span      commit, more than the free slots before
 *                              the end of the buffer, and release, more
 *                              than the elements before it: a trap, as a
 *                              commit would count slots never written and
 *                              a release free elements never read, before
 *                              either changes the ring. A count whose
 *                              size wraps is one of those.
 *   A ring with no buffer      push, push_n, reserve and commit: a trap.
 *                              The rest answer as for a ring of capacity
 *                              0, as said above: release of 0 does
 *                              nothing, and of more traps.
 *   A ring made again while    init: the buffer is never freed, as init
 *   it has a buffer            reads nothing of the ring it makes. Destroy
 *                              it first.
 *   A broken ring, such as a   check: a trap, through lc_panic, which
 *   mask that is not the       names the invariant that broke. The other
 *   capacity less 1            functions do not look for one: undefined.
 *                              In a build with LD_PARANOID each that may
 *                              change the ring checks it as it returns:
 *                              init and destroy trap as check does, and
 *                              push, pop, clear, commit, release, push_n
 *                              and pop_n with __builtin_trap(), naming
 *                              nothing (see check's comment).
 *   A change during a pass     The ring has no pass of its own. What peek
 *                              and peek_span give stays until the
 *                              consumer's next pop, pop_n or release
 *                              frees it; the span reserve gives is the
 *                              producer's until its commit.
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
 * Promises, for each function: whether it calls the ring's allocator,
 * which system calls it may make, whether a signal handler and the child
 * of a raw clone may call it, and which threads may.
 *
 *               Allocator   System calls   Handler, clone   Threads
 *   init, and   allocates   alloc, P       alloc            alone
 *   init_with
 *   destroy     frees       alloc, P       alloc            alone
 *   push        no          none           yes              producer
 *   pop         no          none           yes              consumer
 *   peek        no          none           yes              consumer
 *   push_n      no          none           yes              producer
 *   pop_n       no          none           yes              consumer
 *   reserve     no          none           yes              producer
 *   commit      no          none           yes              producer
 *   peek_span   no          none           yes              consumer
 *   release     no          none           yes              consumer
 *   count       no          none           yes              any
 *   is_empty    no          none           yes              any
 *   is_full     no          none           yes              any
 *   clear       no          none           yes              quiet
 *   check       no          trap           yes              a side, or
 *                                                           any when quiet
 *
 *   allocates  lc_allocator_allocate of the buffer, when init can size
 *              it: from the heap for init.
 *   frees      lc_allocator_free of the buffer, when there is one.
 *   alloc      the allocator's: the heap's, as it maps and unmaps memory;
 *              mmap and munmap for pages; none for an arena or a buffer.
 *              A signal handler or the child of a raw clone may call init
 *              or destroy only where the allocator's kind may be used
 *              (<lightc/allocator.h>): never with the heap
 *              (<lightc/heap.h>) or pages, so never init; with an arena
 *              or a buffer that nothing else uses meanwhile.
 *   none       none in any build: push, pop, clear and the functions of
 *              spans and of n elements stop the program, where they do,
 *              with __builtin_trap(), which makes none (Misuse, above).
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
    size_t   max_count;     /* the most elements held at once: the lower of the limit and the
                               capacity; 0 with no buffer */
    size_t   max_bytes;     /* the limit on the buffer's size in bytes, or LD_NO_LIMIT; 0 with no
                               buffer */
    lc_allocator allocator; /* where the buffer comes from; all zero with no buffer */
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
 * that many elements, comes from lightc's heap, with no limits: it is
 * ld_ringbuf_init_with of lc_allocator_heap() and LD_LIMITS_NONE, so a
 * program that calls it links the heap.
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

/*
 * Make an empty ring as ld_ringbuf_init does, whose buffer comes from
 * allocator, one of lightc's (<lightc/allocator.h>), which the ring keeps
 * while it has the buffer: an arena or a buffer must outlive the ring. It
 * holds limits, max_count and max_bytes, each LD_NO_LIMIT for none
 * (Limits, above): the lower of max_count and its capacity is the most
 * elements it holds at once.
 *
 * error = LC_ERR_INVAL or LC_ERR_NOMEM as for ld_ringbuf_init, INVAL too
 * for a limit of 0, and NOMEM when the allocator cannot give the buffer;
 * LC_ERR_NOSPC when the buffer, the capacity times element_size, would be
 * larger than max_bytes, before it allocates. The ring then has no
 * buffer, as there. An allocator that is none of lightc's stops the
 * program when init allocates. A NULL ring is undefined.
 */
[[nodiscard, gnu::nonnull(1)]]
lc_result ld_ringbuf_init_with(ld_ringbuf *ring, size_t element_size, size_t min_capacity,
                               lc_allocator allocator, ld_limits limits);

/* Free the buffer, to the ring's allocator. The ring then has none, as
 * the top comment says: it may be destroyed again, or made again by init.
 * A NULL ring is undefined. */
[[gnu::nonnull(1)]]
void ld_ringbuf_destroy(ld_ringbuf *ring);

/* Push element to tail. error = LC_ERR_FULL if full, holding as many
 * elements as its capacity, or LC_ERR_NOSPC when it holds max_count, its
 * limit, below the capacity; the ring is then as it was. Only the producer
 * may call it. On a ring with no buffer it traps, as the top comment says.
 * A NULL ring or element is undefined. */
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
 * Push as many of the n elements at `elements`, n * element_size bytes,
 * as there is room for, in their order, and say how many: value = the
 * count pushed, from 0, when the ring is full, or holds max_count, to n.
 * Only the producer may call it. The consumer sees them all at once, with one store, as it sees
 * one push.
 *
 * error = LC_ERR_INVAL when n * element_size does not fit in a size_t, a
 * range no memory holds; nothing is pushed, and no byte at elements read.
 * On a ring with no buffer it traps, as push does. It takes O(1) time and
 * a copy of the elements pushed, in two pieces when they wrap round the
 * end of the buffer, makes no system call, and traps with
 * __builtin_trap(). A NULL ring or elements is undefined, even when n is 0.
 */
[[nodiscard, gnu::nonnull(1, 2)]]
lc_result ld_ringbuf_push_n(ld_ringbuf *ring, const void *elements, size_t n);

/*
 * Pop as many as n elements, as there are, into out, in their order, and
 * say how many: value = the count popped, from 0, when the ring is empty,
 * to n. Only the consumer may call it. The producer sees their slots free
 * all at once, with one store.
 *
 * error = LC_ERR_INVAL when n * element_size does not fit in a size_t;
 * nothing is popped, and no byte at out written. It takes O(1) time and a
 * copy of the elements popped, makes no system call, and traps with
 * __builtin_trap() only under LD_PARANOID. A NULL ring or out is
 * undefined, even when n is 0.
 */
[[nodiscard, gnu::nonnull(1, 2)]]
lc_result ld_ringbuf_pop_n(ld_ringbuf *ring, void *out, size_t n);

/*
 * The producer's span: the free slots from the tail on, in one run of the
 * buffer, for the producer to write elements into in place. Returns the
 * first slot, and their number in *count: as many as are free, under
 * max_count too, or as follow before the end of the buffer, whichever is
 * fewer. When the ring is full, or holds max_count, *count is 0 and it
 * returns NULL. Only the producer may call it.
 *
 * Nothing changes until ld_ringbuf_commit counts what was written: the
 * consumer sees none of the span, and a second reserve gives the same
 * first slot again, with as many slots or more, as the consumer may free
 * some meanwhile. It traps on a ring with no buffer, as push does. It
 * takes O(1) time and makes no system call but __builtin_trap(). A NULL
 * ring or count is undefined.
 */
[[nodiscard, gnu::nonnull(1, 2)]]
void *ld_ringbuf_reserve(ld_ringbuf *ring, size_t *count);

/*
 * Make the first n slots of the producer's span elements, which the
 * consumer then sees, in their order, after the ring's elements: the push
 * of what the producer wrote there, with no copy. n may be fewer than the
 * span held, and 0, which changes nothing; the slots after the first n
 * stay free.
 *
 * n must be within what a reserve would give now, the span's slots and
 * those the consumer freed since: more stops the program with
 * __builtin_trap(), before the ring changes, as the consumer would read
 * slots never written. So a count from a read that failed, as one taken
 * from a negative result, traps rather than commits. It traps on a ring
 * with no buffer too. Only the producer may call it. It takes O(1) time
 * and makes no system call. A NULL ring is undefined.
 */
[[gnu::nonnull(1)]]
void ld_ringbuf_commit(ld_ringbuf *ring, size_t n);

/*
 * The consumer's span: the elements from the head on, in one run of the
 * buffer, for the consumer to read in place. Returns the first, and their
 * number in *count: as many as the ring holds, or as follow before the
 * end of the buffer, whichever is fewer. When the ring is empty, or has
 * no buffer, *count is 0 and it returns NULL. Only the consumer may call
 * it.
 *
 * Nothing changes until ld_ringbuf_release frees what was read: the
 * elements stay where it points, and a second peek_span gives the same
 * first element again, with as many or more. It takes O(1) time and makes
 * no system call. A NULL ring or count is undefined.
 */
[[nodiscard, gnu::nonnull(1, 2)]]
void *ld_ringbuf_peek_span(const ld_ringbuf *ring, size_t *count);

/*
 * Free the first n elements of the consumer's span, whose slots the
 * producer may then write again: the pop of what the consumer read in
 * place, with no copy. n may be fewer than the span held, and 0, which
 * changes nothing.
 *
 * n must be within what a peek_span would give now, the span's elements
 * and those the producer added since before the end of the buffer: more
 * stops the program with __builtin_trap(), before the ring changes, as it
 * would free elements never read, and leave the ring counting more than
 * it holds. Only the consumer may call it. It takes O(1) time and makes no
 * system call. A NULL ring is undefined.
 */
[[gnu::nonnull(1)]]
void ld_ringbuf_release(ld_ringbuf *ring, size_t n);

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
 * Tell whether the buffer is full, holding as many elements as it may at
 * once: its max_count, which is its capacity unless its limit is lower.
 *
 * To the producer, false holds until its next push, which then succeeds,
 * and true may have turned false since, as the consumer pops. To the
 * consumer, true holds until its next pop, and false may have turned true
 * since, as the producer pushes.
 *
 * To any other thread it is count >= max_count, with count's excess: false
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
 *     no element size, capacity or mask, no limits, no allocator, and a
 *     head and a tail of 0.
 *   - A ring with a buffer has an allocator of lightc's: a kind lightc
 *     has, with a context for an arena or a buffer and none for the heap
 *     or pages. It has an element size above 0, a capacity that
 *     is a power of 2, a mask of the capacity less 1, and a buffer whose
 *     size in bytes, the capacity times the element size, fits in a
 *     size_t.
 *   - Its limits (Limits, above): a max_count from 1 up to the capacity,
 *     and a buffer no larger than max_bytes.
 *   - It holds no more elements than its capacity: tail - head, which
 *     never wraps, is at most the capacity; nor than its max_count.
 *
 * It cannot see whether the buffer is as large as that product, as
 * lightc's allocator does not say how large a block is, nor whether the
 * allocator is the one that gave the buffer, nor anything of the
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
