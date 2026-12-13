/*
 * internal.h: what lightdata's sources share, and no program may use.
 *
 * Nothing declared here is in a public header. A function of it is in
 * liblightdata.a under an ld_ name, as a public one is, so that it can
 * become public with no change of name.
 */

#ifndef LIGHTDATA_SRC_INTERNAL_H
#define LIGHTDATA_SRC_INTERNAL_H

#include <stddef.h>
#include <stdint.h>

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
