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
 * before it joins it. ThreadSanitizer sees that whichever add runs first,
 * and with halt_on_error, which ci/tsan.sh sets, ends the process at
 * once, with status 66. Should the program get to its end, it prints that
 * no race was reported, and ThreadSanitizer, which reports what it found
 * as the process exits, decides the status.
 */

#include <pthread.h>
#include <stdio.h>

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

static int shared;

static void *add(void *arg) {
    shared++;
    return arg;
}

int main(void) {
    pthread_t other;
    if (pthread_create(&other, NULL, add, NULL) != 0) {
        fprintf(stderr, "canary: pthread_create failed\n");
        return 2;
    }
    shared++;
    pthread_join(other, NULL);
    printf("canary: the two adds ran, and no race was reported before the exit\n");
    return 0;
}
