/*
 * wipe.c: ld_wipe, stores of zeros that the compiler keeps.
 *
 * A compiler may remove a store that nothing reads before the memory is
 * written again, freed or out of scope: a dead store. Zeroing a key just
 * before it is freed, or before the object that holds it goes out of
 * scope, is such a store, so a plain loop or a memset there can be
 * removed, and the key left in memory.
 *
 * ld_wipe keeps its stores in three ways:
 *
 *   1. After the stores comes an empty asm statement that takes the
 *      buffer's address as an input and clobbers "memory". The compiler
 *      does not look inside an asm statement: it must assume that the
 *      statement reads and writes any memory it can reach, the buffer
 *      among it, since it was given its address. So every store to the
 *      buffer is read, as far as the compiler knows, and none is dead.
 *   2. The statement is volatile, so the compiler keeps it although it
 *      has no outputs, and with it the stores it may read.
 *   3. ld_wipe is in a source of its own: a caller in another source
 *      sees a call to a function it cannot see into, which may read the
 *      buffer and so cannot be removed either. Even when the two are
 *      compiled together, as by a link-time optimizer, the asm statement
 *      holds.
 *
 * The compiler may make the loop a call to memset, which lightc defines
 * for programs on it and the C library for the hosted lane, or a string
 * of stores of its own; either way the bytes are zero before the asm
 * statement. Linux's memzero_explicit is the same: a memset, then an
 * empty asm statement that takes the buffer and clobbers memory.
 */

#include "internal.h"

void ld_wipe(void *buffer, size_t length) {
    unsigned char *bytes = buffer;
    for (size_t i = 0; i < length; i++) bytes[i] = 0;
    __asm__ __volatile__("" : : "r"(buffer) : "memory");
}
