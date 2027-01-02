/*
 * internal.h: what lightdata's sources share, and no program may use.
 *
 * Nothing declared here is in a public header. A function of it is in
 * liblightdata.a under an ld_ name, as a public one is, so that it can
 * become public with no change of name.
 */

#ifndef LIGHTDATA_SRC_INTERNAL_H
#define LIGHTDATA_SRC_INTERNAL_H

#include <lightc/allocator.h>
#include <lightc/assert.h>
#include <lightdata/bytemap.h>
#include <lightdata/hashmap.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* --- Traps: the misuse that only a bug or a corruption can bring about --- */

/*
 * README.md's "Misuse" draws the line: what input can bring about is an
 * error, an lc_result's, or the NULL or false of a lookup; what only a bug
 * or a corruption can bring about stops the program, in every build. Each
 * such stop in lightdata's sources is one of these two, and nothing calls
 * lc_panic or __builtin_trap but through them. Which of the two a function
 * uses is its promise, not the misuse's: one that may make system calls
 * uses ld_trap, and one that promises to make none, as ld_sort does,
 * ld_trap_no_syscall, so its source never names lc_panic, and a program
 * that calls only it links none of lightc's code for one.
 *
 * Each takes the name of the public call the program made, call, and what
 * went wrong, why, both string literals: a trap in a static helper still
 * names the call the program made, where __func__ would name the helper.
 * Being literals, they are joined at compile time into one constant
 * message, "CALL: WHY", so nothing is formatted at the moment of failure,
 * when the state the trap found may be broken; a call or a why that is
 * not a literal does not compile. tests/regress/misuse.h checks that a
 * trap's process died as each says, and that the panic named the call.
 */

/*
 * Stop the program through lc_panic: print "FILE:LINE: CALL: WHY", FILE
 * and LINE those of the trap, to fd 2, and end the process by SIGABRT,
 * through the crash handler of lc_on_crash when one is installed. It
 * makes system calls, and does not return.
 */
#define ld_trap(call, why) lc_panic_at(__FILE__, __LINE__, call ": " why)

/*
 * Stop the program through __builtin_trap(): an instruction that ends the
 * process at once, by SIGILL on x86_64 and SIGTRAP on aarch64, with no
 * system call, no lock and no write, so a signal handler and the child of
 * a raw clone may meet it. It prints nothing: call and why are only
 * checked to be literals, and the trap's address, which a core or a
 * debugger gives, leads to the line that says what went wrong.
 */
#define ld_trap_no_syscall(call, why) ((void)sizeof(call ": " why), __builtin_trap())

/* --- The allocator: lightc's, of <lightc/allocator.h> --- */

/*
 * The alignment of each buffer of elements a container asks its allocator
 * for, the array's and the ring's: 16, what every block of lightc's heap
 * has, which the elements had when the containers allocated from the heap
 * alone, and the most the heap kind gives until lightc's heap aligns
 * further. A table of the map's asks the alignment of its entries, and a
 * key's copy 1, as each is bytes of a known type.
 */
#define LD_BUFFER_ALIGNMENT ((size_t)16)

/*
 * Whether allocator is one of lightc's, as lightc's functions take it: a
 * kind lightc has, with a context of NULL for the heap and pages, and one
 * for an arena and a buffer. What a stray write leaves is no such one, as
 * a zeroed allocator is not. The checkers read it, so that a container
 * whose allocator was overwritten is named before its next allocation,
 * which lightc would stop with a trap that names nothing of lightdata's.
 * It reads only its argument, allocates nothing and makes no system call.
 */
static inline bool ld_allocator_sound(lc_allocator allocator) {
    switch (allocator.kind) {
    case LC_ALLOCATOR_HEAP:
    case LC_ALLOCATOR_PAGES:
        return allocator.context == NULL;
    case LC_ALLOCATOR_ARENA:
    case LC_ALLOCATOR_BUFFER:
        return allocator.context != NULL;
    default:
        return false;
    }
}

/* --- SipHash: src/siphash.c --- */

/*
 * SipHash-1-3 of the length bytes at data, under the 16-byte key: SipHash
 * (Aumasson and Bernstein, 2012) with 1 compression round for each 8 bytes
 * and 3 finalization rounds, as Rust's standard hash map uses it.
 * It is a keyed function: to whoever does not know the key, its outputs
 * look random.
 *
 * key is the caller's 16 bytes, the paper's k0 then k1, each 8 bytes
 * little-endian. It reads the 16 bytes of the key and the length bytes at
 * data, each once, at any alignment, and nothing else; data may be NULL
 * when length is 0. It allocates nothing, makes no system call and keeps
 * no state, so any thread may call it, at any time, as may a signal
 * handler and the child of a raw clone; and it cannot fail. Its time
 * depends on length alone, not on the key or the bytes.
 */
uint64_t ld_siphash13(const uint8_t key[16], const void *data, size_t length);

/*
 * SipHash-2-4, the paper's own round counts, of the same arguments, with
 * the same promises. It is not in liblightdata.a: configure builds it from
 * src/siphash.c again, with the round counts 2 and 4, for
 * tests/test_hash.c, which checks it against the reference's vectors and
 * so checks the code that ld_siphash13 is built from.
 */
uint64_t ld_siphash24(const uint8_t key[16], const void *data, size_t length);

/* --- The hash map: src/bytemap.c --- */

/*
 * Whether flags are ones the byte map's make functions know: LD_KEYS_COPIED,
 * 0, or LD_KEYS_BORROWED. Each make function stops the program on any
 * other, as only a mistake of the program passes one; src/plain.c's ask it
 * too, so that the trap names the function the program called.
 */
static inline bool ld_bytemap_flags_known(unsigned flags) {
    return (flags & ~LD_KEYS_BORROWED) == 0;
}

/*
 * The functions below are named ld_hashmap_, as they were before the hash
 * map became a layer over ld_bytemap; ld_hashmap is the type ld_bytemap
 * is (<lightdata/hashmap.h>), so each applies to a map of either name.
 */

/*
 * The size of the table that a map's table of capacity slots grows to:
 * twice as many slots, or 16 when it has none, in *slots, and their size
 * in bytes, of sizeof (ld_hashmap_entry) each, in *bytes. False, with
 * neither written, when either does not fit in a size_t. ld_hashmap_set
 * sizes each table it allocates with it. It is here, and not static, so
 * that tests/test_containers.c can check it at capacities that no table
 * in memory can have: a set reads its map's table before it would grow
 * it, so a map with such a capacity cannot be made for it to check.
 *
 * It allocates nothing, makes no system call and keeps no state, and it
 * cannot fail but as it says.
 */
bool ld_hashmap_grown_size(size_t capacity, size_t *slots, size_t *bytes);

/*
 * The probe bound of a table of capacity slots, a power of two of at
 * least 16: 2 log2(capacity) + 64, the most slots past its home slot that
 * an entry of it may lie before ld_hashmap_set takes the map's key as
 * known, and rekeys the map, once for each table. src/bytemap.c gives
 * the reason for it, beside its definition. It is here so that the tests
 * compare a map's longest distance with the bound the map uses.
 *
 * It allocates nothing, makes no system call and keeps no state.
 */
size_t ld_hashmap_probe_bound(size_t capacity);

/*
 * The shift bound: 1,152, the most entries a stretch of a map's table may
 * hold, entries in consecutive slots each past its home slot, before
 * ld_hashmap_set takes the map's key as known, and rekeys the map, with
 * the same once for each table as the probe bound. A removal moves the
 * entries of one stretch, and a set of a new key moves on entries into
 * one, so while the table's rekey is not spent, neither moves more. It is
 * the same at every capacity, and above the 768 entries a table of 1,024
 * slots holds, so no smaller table reaches it. src/bytemap.c gives the
 * reason for it, beside its use. It is here so that the tests compare a
 * map's stretches with the bound the map uses.
 */
#define LD_HASHMAP_SHIFT_BOUND ((size_t)1152)

/*
 * The rekeys a set, an insert, a reserve or a shrink made in map since
 * a make function or destroy last left it empty, or a shrink, and,
 * in *skipped, those that the probe bound or the shift bound called for
 * and the map did not make: its table or its key could not be had, or the
 * key is the caller's. Each table of the map spends at most one, made or
 * skipped, so the two together are at most the tables it has had, of 16
 * slots up to its capacity. They are for the tests: the program's own
 * concern is only that the map works, rekeyed or not.
 *
 * It reads the map and nothing else, allocates nothing and makes no
 * system call. A NULL map or skipped is undefined.
 */
size_t ld_hashmap_rekeys(const ld_hashmap *map, size_t *skipped);

/* --- The wipe: src/wipe.c --- */

/*
 * Set the length bytes at buffer to zero, with stores that the compiler
 * keeps even when nothing reads the bytes again, as before they are freed
 * or go out of scope: for a key or another secret that must not outlive
 * its use. src/wipe.c says why the compiler cannot remove them.
 *
 * buffer may be NULL when length is 0. It allocates nothing, makes no
 * system call and keeps no state, so any thread may call it, at any time,
 * as may a signal handler and the child of a raw clone; and it cannot
 * fail. Its time depends on length alone.
 */
void ld_wipe(void *buffer, size_t length);

#endif /* LIGHTDATA_SRC_INTERNAL_H */
