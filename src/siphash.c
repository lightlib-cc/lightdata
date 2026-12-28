/*
 * siphash.c: SipHash-c-d, of Jean-Philippe Aumasson and Daniel J.
 * Bernstein's "SipHash: a fast short-input PRF" (INDOCRYPT 2012), with its
 * round counts c and d fixed when it is compiled: by LD_SIPHASH_C and
 * LD_SIPHASH_D, 1 and 3 unless the compile says otherwise. The library is
 * built at 1-3, which gives ld_siphash13; configure builds this same file
 * at 2-4 as well, the paper's own counts, which gives ld_siphash24, for
 * tests/test_hash.c alone. No allocation, no system call and no state.
 *
 * The steps are the paper's, of its section 2. The key is two words of 64
 * bits, k0 and k1, and the state four, v0 to v3, which start as the key
 * xored with the constants below. A message of b bytes is read as
 * floor(b / 8) + 1 words, little-endian: its whole words of 8 bytes, then
 * one of the b mod 8 bytes left, with b mod 256 in its top byte. Each word
 * m is compressed by xoring it into v3, running c SipRounds and xoring it
 * into v0. Then 0xff is xored into v2, d SipRounds run, and the hash is
 * v0 ^ v1 ^ v2 ^ v3.
 *
 * Each word, of the key or of the message, is put together from its bytes
 * with shifts, so no address needs an alignment, no byte is read through a
 * pointer of another type, and the order is little-endian on any arch:
 * GCC and clang make a whole word one load, and a byte swap where the
 * arch is big-endian, and the message's last word a load of each byte
 * left.
 *
 * Nothing here branches on the key or on the message's bytes, or indexes
 * memory by them: the time depends on b alone.
 */

#include "internal.h"

#ifndef LD_SIPHASH_C
#define LD_SIPHASH_C 1
#endif
#ifndef LD_SIPHASH_D
#define LD_SIPHASH_D 3
#endif

_Static_assert(LD_SIPHASH_C >= 1 && LD_SIPHASH_D >= 1, "SipHash takes at least one round of each kind");

/* The function's name: ld_siphash13 at 1-3, ld_siphash24 at 2-4. Two
 * steps, so that the counts are expanded before they are pasted. */
#define SIPHASH_NAME(c, d)  SIPHASH_PASTE(c, d)
#define SIPHASH_PASTE(c, d) ld_siphash##c##d

/* The 8 bytes at p as a little-endian word. */
static inline uint64_t load_le64(const uint8_t *p) {
    return (uint64_t)p[0] | (uint64_t)p[1] << 8 | (uint64_t)p[2] << 16 | (uint64_t)p[3] << 24 |
           (uint64_t)p[4] << 32 | (uint64_t)p[5] << 40 | (uint64_t)p[6] << 48 | (uint64_t)p[7] << 56;
}

/* x rotated left by n bits, 0 < n < 64. */
static inline uint64_t rotl(uint64_t x, unsigned n) {
    return (x << n) | (x >> (64 - n));
}

typedef struct {
    uint64_t v0, v1, v2, v3;
} state;

/* n SipRounds: the paper's two halves, each two additions, two rotations
 * and two xors, and a rotation of v0 and of v2 by 32 bits. */
static inline void sip_rounds(state *s, int n) {
    for (int i = 0; i < n; i++) {
        s->v0 += s->v1;
        s->v1 = rotl(s->v1, 13);
        s->v1 ^= s->v0;
        s->v0 = rotl(s->v0, 32);
        s->v2 += s->v3;
        s->v3 = rotl(s->v3, 16);
        s->v3 ^= s->v2;
        s->v0 += s->v3;
        s->v3 = rotl(s->v3, 21);
        s->v3 ^= s->v0;
        s->v2 += s->v1;
        s->v1 = rotl(s->v1, 17);
        s->v1 ^= s->v2;
        s->v2 = rotl(s->v2, 32);
    }
}

/* Compress the word m into the state. */
static inline void compress(state *s, uint64_t m) {
    s->v3 ^= m;
    sip_rounds(s, LD_SIPHASH_C);
    s->v0 ^= m;
}

uint64_t SIPHASH_NAME(LD_SIPHASH_C, LD_SIPHASH_D)(const uint8_t key[16], const void *data, size_t length) {
    const uint8_t *bytes = data;
    uint64_t k0 = load_le64(key), k1 = load_le64(key + 8);
    /* "somepseudorandomlygeneratedbytes", as four big-endian words. */
    state s = {
        k0 ^ 0x736f6d6570736575u,
        k1 ^ 0x646f72616e646f6du,
        k0 ^ 0x6c7967656e657261u,
        k1 ^ 0x7465646279746573u,
    };

    /* The whole words. bytes is indexed only below length, so a NULL with
     * length 0 is never added to or read. */
    size_t whole = length - length % 8;
    for (size_t i = 0; i < whole; i += 8)
        compress(&s, load_le64(bytes + i));

    /* The last word: the bytes left, then the length's low byte on top. */
    uint64_t last = (uint64_t)length << 56;
    switch (length % 8) {
    case 7: last |= (uint64_t)bytes[whole + 6] << 48; [[fallthrough]];
    case 6: last |= (uint64_t)bytes[whole + 5] << 40; [[fallthrough]];
    case 5: last |= (uint64_t)bytes[whole + 4] << 32; [[fallthrough]];
    case 4: last |= (uint64_t)bytes[whole + 3] << 24; [[fallthrough]];
    case 3: last |= (uint64_t)bytes[whole + 2] << 16; [[fallthrough]];
    case 2: last |= (uint64_t)bytes[whole + 1] << 8; [[fallthrough]];
    case 1: last |= (uint64_t)bytes[whole]; break;
    default: break;
    }
    compress(&s, last);

    /* Finalization. */
    s.v2 ^= 0xff;
    sip_rounds(&s, LD_SIPHASH_D);
    return s.v0 ^ s.v1 ^ s.v2 ^ s.v3;
}
