/*
 * diff_siphash — ld_siphash13 against an oracle written here from the
 * paper.
 *
 * The oracle is SipHash-c-d as Aumasson and Bernstein's paper specifies
 * it (2012, section 2), in another form than src/siphash.c's, with which
 * it shares no code: it takes the round counts as arguments, keeps the
 * state as an array of four words, runs each SipRound as the paper draws
 * it, two halves side by side, and reads the padded message a byte at a
 * time, gathering each 8 into a word: the message's bytes, then zeros,
 * then b mod 256 as the last byte, b being the message's length.
 *
 * Before the first input, LLVMFuzzerInitialize checks, and prints what it
 * checked:
 *
 *   1. The oracle, against the known answers of tests/siphash_vectors.h:
 *      at 2-4, the paper's vector and the 64 of the reference
 *      implementation's form; at 1-3, the vectors of Rust's and Python's
 *      SipHash-1-3. So the oracle is known to be right before anything is
 *      compared with it.
 *   2. ld_siphash13 against the oracle at 1-3, over 10,000 random keys and
 *      messages of splitmix64 from a fixed seed, so every run checks the
 *      same: each message at every length from 0 to 64, and at one
 *      length from 65 to 4096; then 4 large ones, of 4097, 65535, 65537
 *      and 1048579 bytes.
 *
 * Then each input: a key of 16 bytes, a byte whose low 3 bits are an
 * offset, and the rest a message. ld_siphash13 of the whole message, and
 * of each of its prefixes of 0 to 256 bytes, must be the oracle's.
 *
 * Every key and message that ld_siphash13 is given lies in a block of
 * malloc's of its own that ends where it ends, at an offset of 0 to 7
 * bytes into it, so ASan stops a read of a byte past it, and UBSan a load
 * that needs an alignment. A message of length 0 at offset 0 is given as
 * NULL.
 *
 * It allows no difference.
 *
 * Input, read with tests/fuzz/fuzz.h: as above, the key's bytes past the
 * end of the input being 0. tests/fuzz/seeds.sh writes inputs of this
 * form.
 */
#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../../src/internal.h"
#include "../siphash_vectors.h"
#include "fuzz.h"

#define TARGET "diff_siphash"

#define RANDOM_CASES 10000
#define MAX_SHORT 64          /* every length to this, for each case */
#define MAX_LONG 4096         /* and one length past MAX_SHORT, to this */
#define PREFIXES 256          /* the prefixes of an input that are hashed */

/* --- The oracle --- */

static uint64_t rotate_left(uint64_t x, int bits) {
    return (x << bits) | (x >> (64 - bits));
}

/* One SipRound, as the paper draws it: two halves side by side. */
static void sip_round(uint64_t v[4]) {
    v[0] += v[1];                   v[2] += v[3];
    v[1] = rotate_left(v[1], 13);   v[3] = rotate_left(v[3], 16);
    v[1] ^= v[0];                   v[3] ^= v[2];
    v[0] = rotate_left(v[0], 32);
    v[2] += v[1];                   v[0] += v[3];
    v[1] = rotate_left(v[1], 17);   v[3] = rotate_left(v[3], 21);
    v[1] ^= v[2];                   v[3] ^= v[0];
    v[2] = rotate_left(v[2], 32);
}

/* SipHash-c-d of the b bytes at message under key. */
static uint64_t oracle(int c, int d, const uint8_t key[16], const uint8_t *message, size_t b) {
    uint64_t k[2] = { 0, 0 };
    for (int i = 0; i < 16; i++) k[i / 8] |= (uint64_t)key[i] << (8 * (i % 8));
    uint64_t v[4] = {
        k[0] ^ UINT64_C(0x736f6d6570736575),
        k[1] ^ UINT64_C(0x646f72616e646f6d),
        k[0] ^ UINT64_C(0x6c7967656e657261),
        k[1] ^ UINT64_C(0x7465646279746573),
    };
    /* The padded message: w = floor(b / 8) + 1 words of 8 bytes. */
    size_t padded = 8 * (b / 8 + 1);
    uint64_t m = 0;
    for (size_t j = 0; j < padded; j++) {
        uint8_t byte = j < b ? message[j] : j == padded - 1 ? (uint8_t)(b % 256) : 0;
        m |= (uint64_t)byte << (8 * (j % 8));
        if (j % 8 != 7) continue;
        v[3] ^= m;
        for (int r = 0; r < c; r++) sip_round(v);
        v[0] ^= m;
        m = 0;
    }
    v[2] ^= 0xff;
    for (int r = 0; r < d; r++) sip_round(v);
    return v[0] ^ v[1] ^ v[2] ^ v[3];
}

/* --- 1. The oracle against the known answers --- */

static uint8_t pattern[SIPHASH_VECTOR_MAX_LENGTH];   /* 00 01 02 .. */

static void oracle_differs(const char *what, int c, int d, size_t length, uint64_t got, uint64_t want) {
    fuzz_report(TARGET, "the oracle at %d-%d gives %#018" PRIx64 " for %s of %zu bytes, not %#018" PRIx64,
                c, d, got, what, length, want);
    fuzz_abort();
}

/* The count of vectors checked. */
static size_t check_the_oracle(void) {
    for (size_t i = 0; i < sizeof pattern; i++) pattern[i] = (uint8_t)i;
    const uint8_t *reference_key = siphash13_keys[SIPHASH_KEY_REFERENCE];
    uint64_t got = oracle(2, 4, reference_key, pattern, SIPHASH24_PAPER_LENGTH);
    if (got != SIPHASH24_PAPER_HASH)
        oracle_differs("the paper's vector", 2, 4, SIPHASH24_PAPER_LENGTH, got, SIPHASH24_PAPER_HASH);
    for (size_t n = 0; n < 64; n++) {
        uint64_t want = 0;
        for (size_t i = 0; i < 8; i++) want |= (uint64_t)siphash24_reference[n][i] << (8 * i);
        got = oracle(2, 4, reference_key, pattern, n);
        if (got != want) oracle_differs("the reference's vector", 2, 4, n, got, want);
    }
    for (size_t i = 0; i < SIPHASH13_VECTORS; i++) {
        const siphash_vector *vector = &siphash13_vectors[i];
        got = oracle(1, 3, siphash13_keys[vector->key], pattern, vector->length);
        if (got != vector->hash) oracle_differs("the vector of Rust and Python", 1, 3, vector->length, got, vector->hash);
    }
    return 1 + 64 + SIPHASH13_VECTORS;
}

/* --- 2. ld_siphash13 against the oracle --- */

/* A copy of the size bytes at bytes, offset bytes into a block of malloc's
 * that ends where the copy ends; *block is what to free. */
static uint8_t *place(const uint8_t *bytes, size_t size, size_t offset, void **block) {
    *block = malloc(offset + size);
    if (*block == NULL) {
        if (offset + size != 0) abort();
        return NULL;
    }
    uint8_t *at = (uint8_t *)*block + offset;
    if (size != 0) memcpy(at, bytes, size);
    return at;
}

static size_t messages_checked;

/* ld_siphash13 of the length bytes at message under key must be the
 * oracle's, with both at offset bytes past a block's start. */
static void compare(const uint8_t key[16], const uint8_t *message, size_t length, size_t offset) {
    void *key_block, *message_block;
    const uint8_t *k = place(key, 16, offset, &key_block);
    const uint8_t *m = place(message, length, offset, &message_block);
    uint64_t got = ld_siphash13(k, length == 0 && offset == 0 ? NULL : m, length);
    uint64_t want = oracle(1, 3, k, m, length);
    if (got != want) {
        fuzz_report(TARGET, "ld_siphash13 gives %#018" PRIx64 " for %zu bytes at offset %zu, the oracle %#018" PRIx64,
                    got, length, offset, want);
        fuzz_print_bytes("key", key, 16);
        fuzz_print_bytes("message", message, length < 512 ? length : 512);
        fuzz_abort();
    }
    messages_checked++;
    free(key_block);
    free(message_block);
}

static uint64_t random_state = 0x5195a5u;

static uint64_t random_next(void) {
    uint64_t z = (random_state += UINT64_C(0x9e3779b97f4a7c15));
    z = (z ^ (z >> 30)) * UINT64_C(0xbf58476d1ce4e5b9);
    z = (z ^ (z >> 27)) * UINT64_C(0x94d049bb133111eb);
    return z ^ (z >> 31);
}

static void random_bytes(uint8_t *out, size_t size) {
    uint64_t r = 0;
    for (size_t i = 0; i < size; i++) {
        if (i % 8 == 0) r = random_next();
        out[i] = (uint8_t)(r >> (8 * (i % 8)));
    }
}

static void check_random_cases(void) {
    static const size_t large[] = { 4097, 65535, 65537, 1048579 };
    static uint8_t message[1048579];
    uint8_t key[16];
    for (size_t i = 0; i < RANDOM_CASES; i++) {
        random_bytes(key, sizeof key);
        random_bytes(message, MAX_LONG);
        for (size_t n = 0; n <= MAX_SHORT; n++) compare(key, message, n, (i + n) % 8);
        size_t n = MAX_SHORT + 1 + random_next() % (MAX_LONG - MAX_SHORT);
        compare(key, message, n, i % 8);
    }
    for (size_t i = 0; i < sizeof large / sizeof large[0]; i++) {
        random_bytes(key, sizeof key);
        random_bytes(message, large[i]);
        compare(key, message, large[i], i % 8);
    }
}

int LLVMFuzzerInitialize(int *argc, char ***argv) {
    (void)argc;
    (void)argv;
    size_t vectors = check_the_oracle();
    check_random_cases();
    fprintf(stderr,
            TARGET ": the oracle gives the %zu known answers; ld_siphash13 gives the oracle's hash of %d random"
                   " keys and messages, each at every length from 0 to %d and at one from %d to %d, and of 4"
                   " larger: %zu messages\n",
            vectors, RANDOM_CASES, MAX_SHORT, MAX_SHORT + 1, MAX_LONG, messages_checked);
    return 0;
}

/* --- Each input --- */

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size) {
    fuzz_input in = fuzz_input_of(data, size);
    uint8_t key[16] = { 0 };
    size_t got;
    const uint8_t *bytes = fuzz_take_bytes(&in, sizeof key, &got);
    if (got != 0) memcpy(key, bytes, got);
    size_t offset = fuzz_take_u8(&in) % 8;
    const uint8_t *message = in.data;
    size_t length = in.size;
    for (size_t n = 0; n <= length && n <= PREFIXES; n++) compare(key, message, n, offset);
    if (length > PREFIXES) compare(key, message, length, offset);
    return 0;
}
