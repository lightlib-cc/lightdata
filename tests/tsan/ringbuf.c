/*
 * ringbuf — the ring buffer's threads, under ThreadSanitizer.
 *
 * <lightdata/ringbuf.h> says under "Threads" who may call what while a
 * ring runs: one producer, the only thread that pushes; one consumer, the
 * only one that pops or peeks; a role that passes to another thread only
 * through something that orders the two, such as a lock or a join; any
 * number of other threads that call count, is_empty and is_full; check,
 * by either side between its own calls; and clear with both sides quiet.
 * Each test here runs threads that keep those rules and checks what the
 * ring gives them, while ThreadSanitizer watches every access they make:
 *
 *   spsc      A producer pushes 0, 1, 2 ... and the consumer takes them,
 *             at capacities 1, 2, 4 and 64, so the index wraps at every
 *             push, at every other, and so on: each must come out whole,
 *             in order, with no gap. The consumer takes them by pop and
 *             by peek in turn: it reads a peeked element where it lies,
 *             in the slot, then pops it, which must give the same. Each
 *             side calls ld_ringbuf_check now and then, between its own
 *             calls. Two more threads call count, is_empty and is_full
 *             all the while, and a count above the capacity fails. Each
 *             capacity runs two rounds: the producer pushes a few
 *             elements more than the consumer takes, both are joined, the
 *             main thread, now both sides, sees them left and clears the
 *             ring, and the next round's threads, which their start
 *             orders after the clear, begin again at 0. The observers run
 *             on through the clear, as the header lets them.
 *   spans     The same numbers through the calls that work on a span of
 *             the ring, or on n elements at once, at capacities 1, 4 and
 *             64. The producer writes them in turn into the span that
 *             ld_ringbuf_reserve gives, element by element with plain
 *             stores, and commits part or all of it, and hands
 *             ld_ringbuf_push_n a run of them, which may take part; the
 *             consumer reads them in turn where they lie, in the span that
 *             ld_ringbuf_peek_span gives, with plain loads, and releases
 *             part or all of it, and takes a run by ld_ringbuf_pop_n. So
 *             a slot the producer writes in a span races with the
 *             consumer's last read of it unless the release that freed it
 *             comes before the reserve that gave it, and a slot the
 *             consumer reads with the producer's write unless the commit
 *             comes before the peek; ThreadSanitizer reports either.
 *   handoff   The producer's role passes along a chain of threads, each
 *             joined before the next starts, with the main thread pushing
 *             one element of its own between them; the consumer's passes
 *             among three threads by a lock, a mutex and a turn, with the
 *             number it expects next. Again each element must come out
 *             whole and in order.
 *
 * An element is 32 bytes: its number, the number's complement, its
 * product with an odd constant and its rotation, so a slot read before
 * its write was done shows as an element whose words disagree.
 *
 * What ThreadSanitizer sees. It reports a data race: two accesses to the
 * same bytes from two threads, at least one a write and not both atomic,
 * neither of which happens before the other. The ring's head and tail
 * are C11 atomics, and it models each load and store of them with its
 * memory order: a release store that an acquire load reads orders what
 * came before the store before what comes after the load, and a relaxed
 * one orders nothing. The slots are plain bytes. Push and pop copy them
 * with lc_bytes_copy, which is lightc's __builtin_memcpy in
 * <lightc/string.h>, and clang makes that a call that ThreadSanitizer
 * checks over the whole range; the consumer here reads a peeked slot with
 * plain loads, which it instruments. So a slot write that the consumer's
 * read of it does not come after, or a read that the producer's next
 * write into that slot does not come after, is a race it reports, by the
 * C11 model, whether or not the machine, as x86_64 does, orders more.
 * The ring reaches no inline assembly and no system call of lightc's:
 * its buffer comes from lc_heap_allocate, which the lane's shim makes
 * glibc's malloc, which ThreadSanitizer tracks.
 *
 * What it does not see: an order too weak between atomics alone, with no
 * plain access to race. count, is_empty and is_full read only head, tail
 * and the fields that init wrote before the threads started, so an order
 * of theirs too weak is no race here; tests/test_containers.c checks what
 * they answer to a third thread.
 *
 * A failed check prints FAIL and the test and ends the process with
 * status 1; a race ends it with ThreadSanitizer's report and status 66
 * (ci/tsan.sh sets halt_on_error). It prints PASS: ringbuf last when
 * every test passed, in about a second. An alarm ends it by SIGALRM after
 * DEADLINE_SECONDS, should a wait never end, as a ring that lost an
 * element would make one.
 */

#include <inttypes.h>
#include <pthread.h>
#include <sched.h>
#include <stdarg.h>
#include <stdatomic.h>
#include <stdio.h>
#include <unistd.h>

#include <lightc/assert.h>
#include <lightdata/ringbuf.h>

#if defined(__has_feature)
#if __has_feature(thread_sanitizer)
#define BUILT_WITH_TSAN 1
#endif
#endif
#if defined(__SANITIZE_THREAD__)
#define BUILT_WITH_TSAN 1
#endif
#ifndef BUILT_WITH_TSAN
#error "tests/tsan/ringbuf.c is built with -fsanitize=thread: ./configure hosted"
#endif

#define DEADLINE_SECONDS 120
#define SPSC_COUNT       60000   /* elements the consumer takes in a round */
#define SPSC_ROUNDS      2
#define OBSERVERS        2
#define CHECK_EVERY      4096    /* each side calls ld_ringbuf_check after this many of its calls */
#define HANDOFF_CAPACITY 8
#define PRODUCERS        24      /* the threads the producer's role passes along */
#define PRODUCER_RUN     2000    /* pushes of each, then one of the main thread */
#define CONSUMERS        3       /* the threads the consumer's role passes among */
#define CONSUMER_RUN     777     /* pops of each before it hands the role on */

/* --- Failing, waiting and threads --- */

[[noreturn, gnu::format(printf, 2, 3)]]
static void fail(const char *test, const char *format, ...) {
    va_list args;
    va_start(args, format);
    fprintf(stderr, "FAIL: ringbuf: %s: ", test);
    vfprintf(stderr, format, args);
    fputc('\n', stderr);
    va_end(args);
    _exit(1);
}

/* The ring stops the program with lc_panic when ld_ringbuf_check finds an
 * invariant broken. The lane links no lightc library, whose lc_panic_at
 * ends the process through its own signal code, so this program gives
 * its own: a failure, which names where the ring panicked and why. */
void lc_panic_at(const char *file, int line, const char *message) {
    fail("lc_panic", "at %s:%d: %s", file ? file : "?", line, message ? message : "panic");
}

/* Wait a moment for the other side: yield the processor every 64 tries,
 * so that a side waiting on a ring of capacity 1 lets the other run on a
 * machine with fewer processors than threads. */
static void wait_a_moment(unsigned *tries) {
    if (++*tries % 64 == 0) sched_yield();
}

static void start(const char *test, pthread_t *thread, void *(*run)(void *), void *arg) {
    int error = pthread_create(thread, NULL, run, arg);
    if (error != 0) fail(test, "pthread_create failed with %d", error);
}

static void join(const char *test, pthread_t thread) {
    int error = pthread_join(thread, NULL);
    if (error != 0) fail(test, "pthread_join failed with %d", error);
}

/* --- Elements --- */

typedef struct {
    uint64_t number;
    uint64_t complement;   /* ~number */
    uint64_t product;      /* number times an odd constant */
    uint64_t rotated;      /* number rotated left by 17 */
} element;

#define ELEMENT_ODD 0x9e3779b97f4a7c15u

static element element_of(uint64_t number) {
    return (element){
        .number = number,
        .complement = ~number,
        .product = number * ELEMENT_ODD,
        .rotated = (number << 17) | (number >> 47),
    };
}

static bool element_whole(const element *e) {
    element expected = element_of(e->number);
    return e->complement == expected.complement && e->product == expected.product &&
           e->rotated == expected.rotated;
}

/* The producer's push of number, waiting while the ring is full. */
static void push_number(const char *test, ld_ringbuf *ring, uint64_t number, unsigned *tries) {
    element e = element_of(number);
    for (;;) {
        lc_result pushed = ld_ringbuf_push(ring, &e);
        if (pushed.error == 0) return;
        if (pushed.error != LC_ERR_FULL)
            fail(test, "push of %" PRIu64 " gave error %" PRId32 ", not LC_ERR_FULL", number, pushed.error);
        wait_a_moment(tries);
    }
}

/* The consumer's pop of the element it expects, number, waiting while the
 * ring is empty. When peek is true it first peeks, and reads the element
 * where it lies, in the slot, which the pop then frees. */
static void take_number(const char *test, ld_ringbuf *ring, uint64_t number, bool peek, unsigned *tries) {
    element got;
    if (peek) {
        const element *at;
        while ((at = ld_ringbuf_peek(ring)) == NULL) wait_a_moment(tries);
        element seen = *at;
        if (!ld_ringbuf_pop(ring, &got)) fail(test, "pop after a peek of %" PRIu64 " found the ring empty", number);
        if (seen.number != got.number || seen.complement != got.complement || seen.product != got.product ||
            seen.rotated != got.rotated)
            fail(test, "peek saw %" PRIu64 " and pop gave %" PRIu64, seen.number, got.number);
    } else {
        while (!ld_ringbuf_pop(ring, &got)) wait_a_moment(tries);
    }
    if (!element_whole(&got)) fail(test, "element %" PRIu64 " came out torn, as %" PRIu64, number, got.number);
    if (got.number != number) fail(test, "expected %" PRIu64 ", got %" PRIu64, number, got.number);
}

/* --- spsc --- */

typedef struct {
    ld_ringbuf    ring;
    const char   *test;
    uint64_t      take;         /* elements the consumer takes in a round */
    uint64_t      leave;        /* elements the producer pushes past them, left in the ring */
    _Atomic(bool) observers_stop;
} spsc;

typedef struct {
    spsc    *s;
    uint64_t looks, held, empty, full;   /* written by the observer, read after its join */
} spsc_observer;

static void *spsc_produce(void *arg) {
    spsc *s = arg;
    unsigned tries = 0;
    for (uint64_t n = 0; n < s->take + s->leave; n++) {
        push_number(s->test, &s->ring, n, &tries);
        if (n % CHECK_EVERY == 0) ld_ringbuf_check(&s->ring);
    }
    return NULL;
}

static void *spsc_consume(void *arg) {
    spsc *s = arg;
    unsigned tries = 0;
    for (uint64_t n = 0; n < s->take; n++) {
        take_number(s->test, &s->ring, n, n & 1, &tries);
        if (n % CHECK_EVERY == 0) ld_ringbuf_check(&s->ring);
    }
    return NULL;
}

/* A third thread: count, is_empty and is_full until told to stop. Of what
 * they answer it, the header promises only that count is never above the
 * capacity; the rest it counts, to print. */
static void *spsc_observe(void *arg) {
    spsc_observer *o = arg;
    spsc *s = o->s;
    size_t capacity = s->ring.capacity;   /* init wrote it before this thread started */
    while (!atomic_load_explicit(&s->observers_stop, memory_order_relaxed)) {
        for (int i = 0; i < 64; i++) {
            size_t n = ld_ringbuf_count(&s->ring);
            if (n > capacity) fail(s->test, "a third thread's count was %zu, above the capacity, %zu", n, capacity);
            o->held += n > 0;
            o->empty += ld_ringbuf_is_empty(&s->ring);
            o->full += ld_ringbuf_is_full(&s->ring);
            o->looks++;
        }
        sched_yield();
    }
    return NULL;
}

static void spsc_run(size_t min_capacity, size_t capacity) {
    static spsc s;   /* shared with the threads, each joined before this returns; set anew by each run */
    char test[64];
    snprintf(test, sizeof test, "spsc at capacity %zu", capacity);
    s = (spsc){ .test = test, .take = SPSC_COUNT, .leave = capacity < 3 ? capacity : 3 };

    lc_result made = ld_ringbuf_init(&s.ring, sizeof(element), min_capacity);
    if (made.error != 0) fail(test, "init gave error %" PRId32, made.error);
    if (s.ring.capacity != capacity) fail(test, "init of %zu made a capacity of %zu", min_capacity, s.ring.capacity);

    spsc_observer observers[OBSERVERS] = { 0 };
    pthread_t observer_threads[OBSERVERS];
    for (int i = 0; i < OBSERVERS; i++) {
        observers[i].s = &s;
        start(test, &observer_threads[i], spsc_observe, &observers[i]);
    }

    for (int round = 0; round < SPSC_ROUNDS; round++) {
        pthread_t producer, consumer;
        start(test, &consumer, spsc_consume, &s);
        start(test, &producer, spsc_produce, &s);
        join(test, producer);
        join(test, consumer);
        /* Both sides joined: this thread holds both roles, so the count is
         * exact to it. */
        size_t left = ld_ringbuf_count(&s.ring);
        if (left != s.leave) fail(test, "round %d left %zu elements, not %" PRIu64, round, left, s.leave);
        ld_ringbuf_check(&s.ring);
        ld_ringbuf_clear(&s.ring);
        if (ld_ringbuf_count(&s.ring) != 0 || !ld_ringbuf_is_empty(&s.ring))
            fail(test, "round %d: the ring was not empty after clear", round);
    }

    atomic_store_explicit(&s.observers_stop, true, memory_order_relaxed);
    uint64_t looks = 0, held = 0, empty = 0, full = 0;
    for (int i = 0; i < OBSERVERS; i++) {
        join(test, observer_threads[i]);
        looks += observers[i].looks;
        held += observers[i].held;
        empty += observers[i].empty;
        full += observers[i].full;
    }
    if (looks == 0) fail(test, "the observers made no observation");
    ld_ringbuf_destroy(&s.ring);
    printf("ok: %s: %d rounds of %" PRIu64 " elements; %d observers looked %" PRIu64
           " times, saw elements %" PRIu64 " times, empty %" PRIu64 ", full %" PRIu64 "\n",
           test, SPSC_ROUNDS, s.take, OBSERVERS, looks, held, empty, full);
}

/* --- spans --- */

#define SPANS_COUNT 60000   /* elements through the ring, at each capacity */
#define SPANS_RUN   5       /* the most a push_n or pop_n is given at once */

typedef struct {
    ld_ringbuf  ring;
    const char *test;
} spans;

/* The producer: by turns, a span it writes in place and commits part of,
 * up to the elements left, and a run it hands push_n, which takes what
 * room there is. */
static void *spans_produce(void *arg) {
    spans *s = arg;
    unsigned tries = 0;
    uint64_t n = 0, turn = 0;
    while (n < SPANS_COUNT) {
        size_t done;
        if (turn++ % 2 == 0) {
            size_t count;
            element *span = ld_ringbuf_reserve(&s->ring, &count);
            if (span == NULL) {
                if (count != 0) fail(s->test, "reserve gave no span, and a count of %zu", count);
                wait_a_moment(&tries);
                continue;
            }
            size_t want = 1 + (size_t)(turn % 3);
            done = count < want ? count : want;
            if (done > SPANS_COUNT - n) done = (size_t)(SPANS_COUNT - n);
            for (size_t i = 0; i < done; i++) span[i] = element_of(n + i);
            ld_ringbuf_commit(&s->ring, done);
        } else {
            element run[SPANS_RUN];
            size_t want = 1 + (size_t)(turn % SPANS_RUN);
            if (want > SPANS_COUNT - n) want = (size_t)(SPANS_COUNT - n);
            for (size_t i = 0; i < want; i++) run[i] = element_of(n + i);
            lc_result pushed = ld_ringbuf_push_n(&s->ring, run, want);
            if (pushed.error != 0) fail(s->test, "push_n of %zu gave error %" PRId32, want, pushed.error);
            done = (size_t)pushed.value;
            if (done > want) fail(s->test, "push_n of %zu said it took %zu", want, done);
            if (done == 0) wait_a_moment(&tries);
        }
        n += done;
        if (turn % CHECK_EVERY == 0) ld_ringbuf_check(&s->ring);
    }
    return NULL;
}

/* The consumer: by turns, a span it reads in place and releases part of,
 * and a run that pop_n gives it; each element whole, and the one it
 * expects. */
static void *spans_consume(void *arg) {
    spans *s = arg;
    unsigned tries = 0;
    uint64_t n = 0, turn = 0;
    while (n < SPANS_COUNT) {
        size_t done;
        if (turn++ % 2 == 0) {
            size_t count;
            const element *span = ld_ringbuf_peek_span(&s->ring, &count);
            if (span == NULL) {
                if (count != 0) fail(s->test, "peek_span gave no span, and a count of %zu", count);
                wait_a_moment(&tries);
                continue;
            }
            size_t want = 1 + (size_t)(turn % 4);
            done = count < want ? count : want;
            for (size_t i = 0; i < done; i++) {
                element seen = span[i];
                if (!element_whole(&seen)) fail(s->test, "element %" PRIu64 " lay torn in the span", n + i);
                if (seen.number != n + i) fail(s->test, "expected %" PRIu64 " in the span, saw %" PRIu64, n + i, seen.number);
            }
            ld_ringbuf_release(&s->ring, done);
        } else {
            element run[SPANS_RUN];
            size_t want = 1 + (size_t)(turn % SPANS_RUN);
            lc_result popped = ld_ringbuf_pop_n(&s->ring, run, want);
            if (popped.error != 0) fail(s->test, "pop_n of %zu gave error %" PRId32, want, popped.error);
            done = (size_t)popped.value;
            if (done > want) fail(s->test, "pop_n of %zu said it gave %zu", want, done);
            for (size_t i = 0; i < done; i++) {
                if (!element_whole(&run[i])) fail(s->test, "element %" PRIu64 " came out of pop_n torn", n + i);
                if (run[i].number != n + i) fail(s->test, "expected %" PRIu64 " from pop_n, got %" PRIu64, n + i, run[i].number);
            }
            if (done == 0) wait_a_moment(&tries);
        }
        n += done;
        if (turn % CHECK_EVERY == 0) ld_ringbuf_check(&s->ring);
    }
    return NULL;
}

static void spans_run(size_t capacity) {
    static spans s;   /* as spsc_run's */
    char test[64];
    snprintf(test, sizeof test, "spans at capacity %zu", capacity);
    s = (spans){ .test = test };
    lc_result made = ld_ringbuf_init(&s.ring, sizeof(element), capacity);
    if (made.error != 0) fail(test, "init gave error %" PRId32, made.error);
    if (s.ring.capacity != capacity) fail(test, "init of %zu made a capacity of %zu", capacity, s.ring.capacity);
    pthread_t producer, consumer;
    start(test, &consumer, spans_consume, &s);
    start(test, &producer, spans_produce, &s);
    join(test, producer);
    join(test, consumer);
    if (!ld_ringbuf_is_empty(&s.ring)) fail(test, "the ring was not empty at the end");
    ld_ringbuf_check(&s.ring);
    ld_ringbuf_destroy(&s.ring);
    printf("ok: %s: %d elements by spans and runs\n", test, SPANS_COUNT);
}

/* --- handoff --- */

typedef struct {
    ld_ringbuf      ring;
    pthread_mutex_t lock;
    pthread_cond_t  turn_passed;
    unsigned        turn;         /* the consumer that holds the role: turn % CONSUMERS */
    uint64_t        next;         /* the number the consumer expects next, passed with the role */
    uint64_t        total;
    uint64_t        handed;       /* times the consumer's role passed */
} handoff;

typedef struct {
    handoff *h;
    unsigned index;
} handoff_consumer;

typedef struct {
    handoff *h;
    uint64_t first;
} handoff_producer;

#define HANDOFF_TEST "handoff"

/* One link of the producer's chain: PRODUCER_RUN pushes from first. */
static void *handoff_produce(void *arg) {
    handoff_producer *p = arg;
    unsigned tries = 0;
    for (uint64_t n = p->first; n < p->first + PRODUCER_RUN; n++) push_number(HANDOFF_TEST, &p->h->ring, n, &tries);
    return NULL;
}

/* One of the consumers: it waits for its turn under the lock, takes the
 * number expected next, pops up to CONSUMER_RUN elements without the
 * lock, then hands the role and the number on under it. */
static void *handoff_consume(void *arg) {
    handoff_consumer *c = arg;
    handoff *h = c->h;
    unsigned tries = 0;
    for (;;) {
        pthread_mutex_lock(&h->lock);
        while (h->turn % CONSUMERS != c->index && h->next < h->total) pthread_cond_wait(&h->turn_passed, &h->lock);
        uint64_t next = h->next, total = h->total;
        pthread_mutex_unlock(&h->lock);
        if (next >= total) return NULL;

        uint64_t end = total - next < CONSUMER_RUN ? total : next + CONSUMER_RUN;
        for (; next < end; next++) take_number(HANDOFF_TEST, &h->ring, next, next & 1, &tries);

        pthread_mutex_lock(&h->lock);
        h->next = next;
        h->turn++;
        h->handed++;
        pthread_cond_broadcast(&h->turn_passed);
        pthread_mutex_unlock(&h->lock);
    }
}

static void handoff_run(void) {
    static handoff h;   /* as spsc_run's */
    h = (handoff){ .total = (uint64_t)PRODUCERS * (PRODUCER_RUN + 1) };
    if (pthread_mutex_init(&h.lock, NULL) != 0 || pthread_cond_init(&h.turn_passed, NULL) != 0)
        fail(HANDOFF_TEST, "the lock could not be made");
    lc_result made = ld_ringbuf_init(&h.ring, sizeof(element), HANDOFF_CAPACITY);
    if (made.error != 0) fail(HANDOFF_TEST, "init gave error %" PRId32, made.error);

    handoff_consumer consumers[CONSUMERS];
    pthread_t consumer_threads[CONSUMERS];
    for (unsigned i = 0; i < CONSUMERS; i++) {
        consumers[i] = (handoff_consumer){ .h = &h, .index = i };
        start(HANDOFF_TEST, &consumer_threads[i], handoff_consume, &consumers[i]);
    }

    /* The producer's role: thread k, then this thread, which its join
     * orders after thread k, then thread k + 1, which its start orders
     * after this thread. */
    unsigned tries = 0;
    for (uint64_t k = 0; k < PRODUCERS; k++) {
        handoff_producer p = { .h = &h, .first = k * (PRODUCER_RUN + 1) };
        pthread_t producer;
        start(HANDOFF_TEST, &producer, handoff_produce, &p);
        join(HANDOFF_TEST, producer);
        push_number(HANDOFF_TEST, &h.ring, p.first + PRODUCER_RUN, &tries);
    }

    for (unsigned i = 0; i < CONSUMERS; i++) join(HANDOFF_TEST, consumer_threads[i]);
    if (h.next != h.total) fail(HANDOFF_TEST, "the consumers took %" PRIu64 " of %" PRIu64, h.next, h.total);
    if (!ld_ringbuf_is_empty(&h.ring)) fail(HANDOFF_TEST, "the ring was not empty at the end");
    ld_ringbuf_check(&h.ring);
    ld_ringbuf_destroy(&h.ring);
    pthread_cond_destroy(&h.turn_passed);
    pthread_mutex_destroy(&h.lock);
    printf("ok: %s: %" PRIu64 " elements; the producer's role passed along %d threads and back to this "
           "one between each, the consumer's %" PRIu64 " times among %d threads\n",
           HANDOFF_TEST, h.total, PRODUCERS, h.handed, CONSUMERS);
}

int main(void) {
    setvbuf(stdout, NULL, _IOLBF, 0);
    alarm(DEADLINE_SECONDS);
    spsc_run(0, 1);
    spsc_run(2, 2);
    spsc_run(3, 4);
    spsc_run(64, 64);
    spans_run(1);
    spans_run(4);
    spans_run(64);
    handoff_run();
    printf("PASS: ringbuf\n");
    return 0;
}
