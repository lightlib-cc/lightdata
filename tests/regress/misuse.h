/*
 * misuse.h — death tests for a misuse of lightdata's API that only a
 * mistake of the program can make, and that lightdata answers by stopping
 * the program with an lc_panic that names the call, in every build: a
 * change to a map inside a pass over it, which DS-hashmap-iter-mutate and
 * tests/test_containers.c check.
 *
 * lc_panic prints "FILE:LINE: MESSAGE" to fd 2 and ends the process by
 * SIGABRT. misuse_expect_panic(scenario, call) runs scenario in a child
 * whose fd 2 is a pipe, waits for the child MISUSE_WAIT_MS at most, then
 * kills it with SIGKILL, and checks that it died of SIGABRT, and that what
 * it wrote holds "CALL: ", the call's name as the panic's message begins
 * with it. A scenario that gets past its misuse returns MISUSE_WENT_ON,
 * and one whose setup fails returns the step that failed, from 10 up; the
 * child exits with what it returns. The child is made not dumpable, with
 * an RLIMIT_CORE of 0, so that its death dumps no core.
 */

#ifndef LIGHTDATA_TESTS_REGRESS_MISUSE_H
#define LIGHTDATA_TESTS_REGRESS_MISUSE_H

#include "test.h"
#include <lightc/print.h>
#include <lightc/signal.h>
#include <lightc/string.h>
#include <lightc/syscall.h>
#include <lightc/time.h>

#define MISUSE_WAIT_MS      2000   /* for the child, before SIGKILL */
#define MISUSE_DUMPABLE     4      /* PR_SET_DUMPABLE, <linux/prctl.h> */
#define MISUSE_RLIMIT_CORE  4      /* RLIMIT_CORE, <asm-generic/resource.h> */

/* How a scenario's child exits when it does not die */
enum {
    MISUSE_WENT_ON = 3,     /* the misuse returned, and the scenario went on */
    MISUSE_STEP_SETUP = 10, /* the scenario could not set up its map */
    MISUSE_STEP_STDERR,     /* the child could not make the pipe its fd 2 */
};

static inline void misuse_say(const char *text) {
    lc_print_string(TEST_FD, text, lc_string_length(text));
}

/* Waits for the child pid wait_ms at most, then kills it with SIGKILL and
 * reaps it. Its wait status, or -1; *killed says whether it was killed. */
static inline int32_t misuse_wait(int32_t pid, int64_t wait_ms, bool *killed) {
    int64_t start = lc_time_now_monotonic();
    int32_t status = -1;
    *killed = false;
    for (;;) {
        lc_sysret got = lc_kernel_wait_for_child(pid, &status, WNOHANG);
        if (got == pid) return status;
        if (got < 0 && got != -LC_ERR_INTR) return -1;
        if (lc_time_now_monotonic() - start >= wait_ms * 1000000) break;
        lc_time_sleep_milliseconds(1);
    }
    *killed = true;
    (void)lc_kernel_send_signal(pid, SIGKILL);
    (void)lc_kernel_wait_for_child(pid, &status, 0);
    return status;
}

static char misuse_said[1024];

static inline void misuse_say_end(int32_t status, bool killed) {
    if (killed) {
        misuse_say("was still running after 2 s, and was killed: the misuse went on");
    } else if (status == -1) {
        misuse_say("could not be waited for");
    } else if ((status & 0x7f) != 0) {
        misuse_say("was killed by signal ");
        lc_print_signed(TEST_FD, status & 0x7f);
        if ((status & 0x7f) == LC_SIGABRT) misuse_say(", SIGABRT");
        if ((status & 0x7f) == LC_SIGSEGV) misuse_say(", SIGSEGV");
    } else {
        misuse_say("exited with status ");
        lc_print_signed(TEST_FD, (status >> 8) & 0xff);
        if (((status >> 8) & 0xff) == MISUSE_WENT_ON) misuse_say(": the misuse returned");
    }
}

/* Runs scenario in a child, and checks that it ends by lc_panic, which
 * names call. */
static inline void misuse_expect_panic(int32_t (*scenario)(void), const char *call) {
    int32_t pipe[2];
    TEST_REQUIRE(lc_kernel_create_pipe(pipe, O_CLOEXEC | O_NONBLOCK) == 0);
    lc_sysret pid = lc_kernel_fork();
    if (pid == 0) {
        lc_kernel_close_file(pipe[0]);
        if (lc_kernel_duplicate_fd(pipe[1], 2, 0) < 0) lc_kernel_exit(MISUSE_STEP_STDERR);
        uint64_t none[2] = { 0, 0 };   /* struct rlimit */
        (void)lc_syscall4(SYS_prlimit64, 0, MISUSE_RLIMIT_CORE, (int64_t)none, 0);
        (void)lc_kernel_prctl(MISUSE_DUMPABLE, 0, 0, 0, 0);
        lc_kernel_exit(scenario());
    }
    lc_kernel_close_file(pipe[1]);
    if (pid < 0) lc_kernel_close_file(pipe[0]);
    TEST_REQUIRE(pid > 0);
    bool killed;
    int32_t status = misuse_wait((int32_t)pid, MISUSE_WAIT_MS, &killed);
    lc_sysret got = lc_kernel_read_bytes(pipe[0], misuse_said, sizeof misuse_said - 1);
    lc_kernel_close_file(pipe[0]);
    size_t said = got > 0 ? (size_t)got : 0;
    misuse_said[said] = 0;

    char needle[64];
    size_t call_length = lc_string_length(call);
    TEST_REQUIRE(call_length + 2 < sizeof needle);
    lc_bytes_copy(needle, call, call_length);
    lc_bytes_copy(needle + call_length, ": ", 2);
    bool named = lc_string_contains(misuse_said, said, needle, call_length + 2);

    misuse_say("  ");
    misuse_say(call);
    misuse_say(": the child ");
    misuse_say_end(status, killed);
    if (said > 0) {
        misuse_say(", and wrote:\n    ");
        lc_print_string(TEST_FD, misuse_said, said);
        if (misuse_said[said - 1] != '\n') lc_print_newline(TEST_FD);
    } else {
        misuse_say(", and wrote nothing\n");
    }
    TEST_ASSERT(!killed);                         /* the misuse went on, for 2 s */
    TEST_ASSERT_EQ(status & 0x7f, LC_SIGABRT);    /* lc_panic's */
    TEST_ASSERT(named);                           /* "CALL: " */
}

#endif /* LIGHTDATA_TESTS_REGRESS_MISUSE_H */
