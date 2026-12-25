/*
 * canary — a data race on purpose, which ThreadSanitizer must report.
 *
 * ci/tsan.sh runs it before the threaded tests of tests/tsan/, and fails
 * the lane, without running them, unless it ends with ThreadSanitizer's
 * report of a data race. So a ThreadSanitizer that did not start, as on a
 * kernel whose address space it does not know, or one told to report
 * nothing, fails the lane, where the tests would have passed unwatched.
 *
 * Two threads each add 1 to a plain int, and neither add happens before
 * the other: the main thread's comes after it starts the other thread and
 * before it joins it. ThreadSanitizer finds the race when the second add
 * finds the record of the first among the few it keeps of the accesses to
 * those 8 bytes of memory. It can miss it: two adds at the same moment
 * can each find no record and each write its own to the same place, as
 * when both threads leave ThreadSanitizer's pthread_create together; and
 * the accesses of another variable in the same 8 bytes can take the
 * place of the first add's. On a laptop, a canary with the first made
 * ThreadSanitizer miss its race in 2 runs of 300, and one with the second
 * in up to 34; CI's x86_64 cell saw it miss the race of each. So:
 *
 *   - The other thread adds first, and then says so through an int it
 *     stores with relaxed order, which, as C has it, orders nothing, and
 *     so ThreadSanitizer sees no synchronization in it. The main thread
 *     waits for that store, and then a millisecond more, so that the
 *     other thread's record is in place on a machine that orders stores
 *     weakly, before its own add.
 *   - The other thread then waits, the same way, until the main thread
 *     has added, so that both threads live when ThreadSanitizer compares
 *     the two adds, and nothing need be kept of a thread that has ended.
 *   - Each of the three ints is alone in 64 bytes, so that no access but
 *     the two adds touches the bytes of the race.
 *
 * With these, the race was reported in each of 1,000 runs. alarm() bounds
 * each wait.
 *
 * With halt_on_error, which ci/tsan.sh sets, ThreadSanitizer ends the
 * process at the main thread's add, with status 66. Should the program
 * get to its end, it prints that no race was reported, and
 * ThreadSanitizer, which reports what it found as the process exits,
 * decides the status.
 */

#define _POSIX_C_SOURCE 200809L

#include <pthread.h>
#include <stdio.h>
#include <time.h>
#include <unistd.h>

#if defined(__has_feature)
#if __has_feature(thread_sanitizer)
#define BUILT_WITH_TSAN 1
#endif
#endif
#if defined(__SANITIZE_THREAD__)
#define BUILT_WITH_TSAN 1
#endif
#ifndef BUILT_WITH_TSAN
#error "tests/tsan/canary.c is built with -fsanitize=thread: ./configure hosted"
#endif

static _Alignas(64) int shared;
static _Alignas(64) int added;
static _Alignas(64) int answered;

static void *add(void *arg) {
    struct timespec pause = {0, 1000000};
    shared++;
    __atomic_store_n(&added, 1, __ATOMIC_RELAXED);
    while (!__atomic_load_n(&answered, __ATOMIC_RELAXED))
        nanosleep(&pause, NULL);
    return arg;
}

int main(void) {
    pthread_t other;
    struct timespec pause = {0, 1000000};
    alarm(30);
    if (pthread_create(&other, NULL, add, NULL) != 0) {
        fprintf(stderr, "canary: pthread_create failed\n");
        return 2;
    }
    while (!__atomic_load_n(&added, __ATOMIC_RELAXED))
        nanosleep(&pause, NULL);
    nanosleep(&pause, NULL);
    shared++;
    __atomic_store_n(&answered, 1, __ATOMIC_RELAXED);
    pthread_join(other, NULL);
    printf("canary: the two adds ran, and no race was reported before the exit\n");
    return 0;
}
