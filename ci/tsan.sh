#!/bin/sh
# ci/tsan.sh — run the threaded tests of the hosted lane under
# ThreadSanitizer.
#
# ./configure hosted builds, beside the fuzz targets, the threaded tests of
# tests/tsan/ in build/tsan/: each a program that runs a structure's
# threads as its header allows and checks what they get, built with
# clang's -fsanitize=thread against glibc and its threads, as lightc's
# threads are not in the lane (see "The hosted lane" in configure).
# ThreadSanitizer reports a data race: two accesses to the same bytes from
# two threads, at least one a write and not both atomic, neither of which
# happens before the other.
#
# Usage, from anywhere:
#
#   sh ci/tsan.sh programs
#       Print the threaded tests, one a line: the hosted_tsan lines of
#       configure.
#
#   sh ci/tsan.sh check [build/tsan/NAME...]
#       Run build/tsan/canary, which races on purpose, and fail unless
#       ThreadSanitizer reports its race, without running the tests: a
#       ThreadSanitizer that could not start, as on a kernel whose address
#       space it does not know, or one told to report nothing, fails here
#       and never passes a test it did not watch. Then run each test given,
#       or every one, and print a line for each: PASS and how long it took,
#       or the first line of its failure and the log's end. A test passes
#       when it exits with status 0, prints "PASS: NAME" last, and its log
#       holds no report of ThreadSanitizer's, each of which ends with a
#       line "SUMMARY: ThreadSanitizer: ". Exit 1 when the canary or a
#       test failed. ninja hosted-tsan runs it.
#
# Each program's log is build/tsan/NAME.log. A failure's first line is the
# first line of the log that is the program's "FAIL: ", or
# ThreadSanitizer's "WARNING: ThreadSanitizer: ", "FATAL: " or "ERROR: ";
# in a GitHub Actions run, check also gives it as an error annotation that
# names the program. TSAN_OPTIONS is the environment's, or else
# halt_on_error=1, so that the first race ends the program with its
# report and status 66. ThreadSanitizer prints a stack's source lines when
# it finds llvm-symbolizer: on PATH, in TSAN_SYMBOLIZER_PATH, or else in
# the first /usr/lib/llvm-*/bin, where Ubuntu's LLVM puts it.
#
# To add a threaded test, tests/tsan/NAME.c:
#   1. Write it with glibc's threads and stdio: threads that call the
#      structure only as its header allows, and checks of what each gets,
#      each failure printed as "FAIL: NAME: ..." and ending the process
#      with status 1, and "PASS: NAME" printed last. A comment at its top
#      says what it runs and checks, and what ThreadSanitizer cannot see
#      there. Its waits are bounded, as by alarm(). It defines lc_panic_at
#      when it links a structure that may panic, as tests/tsan/ringbuf.c
#      does, as the lane links no lightc library.
#   2. Add "hosted_tsan NAME" beside the hosted_tsan lines of configure,
#      and a hosted_source line for each source of lightdata's it needs
#      that the lane does not compile yet.
#   3. Show that it finds a race: weaken one release or acquire of the
#      structure to relaxed, in a copy outside the tree, build the test
#      against it, and see ThreadSanitizer report the race.
# ninja hosted-test, and CI's hosted cells, then run it with the others.

set -u
CDPATH= cd -- "$(dirname -- "$0")/.." || exit 1
LC_ALL=C
export LC_ALL
: "${TSAN_OPTIONS:=halt_on_error=1}"
export TSAN_OPTIONS
if [ -z "${TSAN_SYMBOLIZER_PATH:-}" ] && ! command -v llvm-symbolizer > /dev/null 2>&1; then
    for symbolizer in /usr/lib/llvm-*/bin/llvm-symbolizer; do
        if [ -x "$symbolizer" ]; then
            TSAN_SYMBOLIZER_PATH=$symbolizer
            export TSAN_SYMBOLIZER_PATH
            break
        fi
    done
fi

programs() {
    sed -n 's/^[[:space:]]*hosted_tsan \([a-z][a-z0-9_]*\).*/\1/p' configure
}

# The first line of a failure in the log $1, or nothing. The warning of a
# ThreadSanitizer that runs the program again with a fixed address space,
# as one may on a kernel whose mappings are too random for it, is no
# failure.
first_line() {
    grep -E 'FAIL: |WARNING: ThreadSanitizer: |FATAL: |ERROR: ' "$1" |
        grep -v 'memory layout is incompatible' | head -n 1
}

# In a GitHub Actions run, an error annotation: title $1, message $2. A
# message escapes %, CR and LF; the titles here have none of the
# characters a title escapes too.
annotate() {
    if [ "${GITHUB_ACTIONS:-}" = true ]; then
        msg=$(printf '%s' "$2" | sed -e 's/%/%25/g' -e 's/\r/%0D/g')
        echo "::error title=$1::$msg"
    fi
}

# What ThreadSanitizer needs of the machine, for a canary that failed: on
# aarch64 it knows only some sizes of the address space, and says so as
# it stops; the kernel's configuration gives the size, where it can be
# read.
machine() {
    echo "The machine: $(uname -m), Linux $(uname -r), $(ldd --version 2>/dev/null | head -n 1)"
    va=$(cat /proc/sys/kernel/randomize_va_space 2>/dev/null)
    rnd=$(cat /proc/sys/vm/mmap_rnd_bits 2>/dev/null)
    echo "Its randomization: randomize_va_space ${va:-unreadable}, mmap_rnd_bits ${rnd:-unreadable}"
    if [ "$(uname -m)" = aarch64 ]; then
        bits=$(grep -h '^CONFIG_ARM64_VA_BITS=' "/boot/config-$(uname -r)" 2>/dev/null)
        echo "Its address space: ${bits:-not in /boot/config-$(uname -r)}"
    fi
}

canary() {
    bin=build/tsan/canary
    log=build/tsan/canary.log
    echo "--- $bin ---"
    if [ ! -x "$bin" ]; then
        echo "FAIL: $bin is not built: run ./configure hosted and ninja"
        return 1
    fi
    "$bin" > "$log" 2>&1
    status=$?
    if [ "$status" -ne 0 ] && grep -q 'WARNING: ThreadSanitizer: data race' "$log"; then
        echo "PASS: ThreadSanitizer runs, and reported the canary's race"
        return 0
    fi
    line=$(grep -m 1 -E 'FATAL: |ERROR: ' "$log")
    if [ -n "$line" ]; then
        why="ThreadSanitizer did not start: $line"
    else
        why="ThreadSanitizer reported no race in the canary, which has one (status $status, TSAN_OPTIONS=$TSAN_OPTIONS)"
    fi
    echo "FAIL: $why"
    tail -n 20 "$log"
    machine
    [ -n "$line" ] || canary_again "$bin" "$log"
    annotate "ThreadSanitizer does not run" "$why"
    return 1
}

# For a canary that ran and reported nothing: run it again without
# address-space randomization, which tells a layout ThreadSanitizer
# mistakes from a cause that holds whatever the layout; then once more
# with ThreadSanitizer's own account of how it started, verbosity=2. Each
# log is kept beside the canary's.
canary_again() {
    if command -v setarch > /dev/null 2>&1; then
        setarch "$(uname -m)" -R "$1" > "$2.norandom" 2>&1
        again=$?
        if grep -q 'WARNING: ThreadSanitizer: data race' "$2.norandom"; then
            echo "Without address-space randomization (setarch -R), it reports the race (status $again)."
        else
            echo "Without address-space randomization (setarch -R), it reports no race either (status $again)."
        fi
    fi
    TSAN_OPTIONS="$TSAN_OPTIONS:verbosity=2" "$1" > "$2.verbose" 2>&1
    echo "Its run with verbosity=2 (status $?), first 40 lines:"
    head -n 40 "$2.verbose"
}

check() {
    [ $# -gt 0 ] || set -- $(programs | sed 's|^|build/tsan/|')
    if ! canary; then
        echo
        echo "The threaded tests: not run, as ThreadSanitizer would not have watched them."
        return 1
    fi
    failed=0
    for bin in "$@"; do
        name=$(basename -- "$bin")
        log=build/tsan/$name.log
        echo "--- $bin ---"
        if [ ! -x "$bin" ]; then
            echo "FAIL: $bin is not built: run ./configure hosted and ninja"
            failed=1
            continue
        fi
        started=$(date +%s)
        "$bin" > "$log" 2>&1
        status=$?
        took=$(($(date +%s) - started))
        if [ "$status" -eq 0 ] && [ "$(tail -n 1 "$log")" = "PASS: $name" ] &&
           ! grep -q '^SUMMARY: ThreadSanitizer: ' "$log"; then
            grep '^ok: ' "$log"
            echo "PASS: $name, in $took s"
        else
            line=$(first_line "$log")
            line=${line:-it exited with status $status, without its PASS line, and nothing said why}
            echo "FAIL: $line"
            tail -n 40 "$log"
            annotate "threaded test $name failed under ThreadSanitizer" "$line"
            failed=1
        fi
    done
    echo
    if [ "$failed" -ne 0 ]; then
        echo "The threaded tests: a test failed under ThreadSanitizer."
        return 1
    fi
    echo "The threaded tests: every one passed, and ThreadSanitizer reported no race."
}

command=${1:-}
[ $# -gt 0 ] && shift
case "$command" in
    programs) programs ;;
    check)    check "$@" ;;
    *)
        echo "usage: sh ci/tsan.sh programs | check [build/tsan/NAME...]" >&2
        exit 2
        ;;
esac
