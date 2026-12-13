/*
 * test_hash.c: SipHash, of src/siphash.c, as src/internal.h declares it.
 *
 * The one source is built twice: at 1-3 in the library, as ld_siphash13,
 * and at 2-4, the paper's round counts, as ld_siphash24, which configure
 * builds for this suite alone. At 2-4 it must give the paper's own vector
 * and the 64 vectors of the reference implementation's form; at 1-3, the
 * vectors of Rust's and Python's SipHash-1-3. tests/siphash_vectors.h
 * holds them all and says where each came from: the reference's own file
 * was not at hand, so its 64 were made with Rust's SipHash-2-4. So the
 * code built at 1-3 is checked where published vectors exist, at 2-4, and
 * at 1-3 where other implementations give it; in the hosted lane,
 * tests/fuzz/diff_siphash.c compares ld_siphash13 with an oracle of its
 * own over 10,000 random keys and messages.
 *
 * Then what src/internal.h promises of both: each reads the key and the
 * message at any alignment, and nothing but their bytes, which a key or
 * message right against a page that cannot be read shows; each takes a
 * NULL message of length 0; and a child that runs them under a seccomp
 * filter that allows no system call but exit_group gets the vectors.
 */

#include "test.h"
#include "../src/internal.h"
#include "siphash_vectors.h"
#include <lightc/memory.h>

typedef uint64_t (*siphash_function)(const uint8_t key[16], const void *data, size_t length);

/* The message 00 01 02 .., byte i being i mod 256, at offset bytes past an
 * address aligned to 64, and a key, at its own offset, in buffers of
 * their own. */
#define MAX_OFFSET 15
static _Alignas(64) uint8_t message_buffer[MAX_OFFSET + SIPHASH_VECTOR_MAX_LENGTH];
static _Alignas(64) uint8_t key_buffer[MAX_OFFSET + 16];

static const uint8_t *place_message(size_t offset, size_t length) {
    for (size_t i = 0; i < length; i++) message_buffer[offset + i] = (uint8_t)i;
    return message_buffer + offset;
}

static const uint8_t *place_key(size_t offset, const uint8_t key[16]) {
    lc_bytes_copy(key_buffer + offset, key, 16);
    return key_buffer + offset;
}

/* The hash of the reference's vector at length n, from its 8 bytes. */
static uint64_t reference_hash(size_t n) {
    uint64_t hash = 0;
    for (size_t i = 0; i < 8; i++) hash |= (uint64_t)siphash24_reference[n][i] << (8 * i);
    return hash;
}

static void print_mismatch(const char *name, size_t length, size_t key_offset, size_t message_offset,
                           uint64_t got, uint64_t want) {
    _test_print_text("  ");
    _test_print_text(name);
    _test_print_text(" of ");
    lc_print_unsigned(TEST_FD, length);
    _test_print_text(" bytes, the key ");
    lc_print_unsigned(TEST_FD, key_offset);
    _test_print_text(" and the message ");
    lc_print_unsigned(TEST_FD, message_offset);
    _test_print_text(" bytes past alignment: ");
    lc_print_hex(TEST_FD, got);
    _test_print_text(", not ");
    lc_print_hex(TEST_FD, want);
    _test_print_text("\n");
}

/* The vectors of 2-4 and of 1-3 that differ, with the key and the message
 * at those offsets, each printed, unless quiet, as in a child that may
 * make no system call. */
static size_t vectors_that_differ(size_t key_offset, size_t message_offset, bool quiet) {
    size_t differ = 0;
    const uint8_t *key = place_key(key_offset, siphash13_keys[SIPHASH_KEY_REFERENCE]);
    for (size_t n = 0; n < 64; n++) {
        uint64_t got = ld_siphash24(key, place_message(message_offset, n), n);
        if (got == reference_hash(n)) continue;
        differ++;
        if (!quiet) print_mismatch("ld_siphash24", n, key_offset, message_offset, got, reference_hash(n));
    }
    for (size_t v = 0; v < SIPHASH13_VECTORS; v++) {
        const siphash_vector *vector = &siphash13_vectors[v];
        key = place_key(key_offset, siphash13_keys[vector->key]);
        uint64_t got = ld_siphash13(key, place_message(message_offset, vector->length), vector->length);
        if (got == vector->hash) continue;
        differ++;
        if (!quiet) print_mismatch("ld_siphash13", vector->length, key_offset, message_offset, got, vector->hash);
    }
    return differ;
}

/* --- The vectors --- */

static void test_siphash24_gives_the_papers_vector(void) {
    const uint8_t *key = siphash13_keys[SIPHASH_KEY_REFERENCE];
    const uint8_t *message = place_message(0, SIPHASH24_PAPER_LENGTH);
    TEST_ASSERT_EQ(ld_siphash24(key, message, SIPHASH24_PAPER_LENGTH), (uint64_t)SIPHASH24_PAPER_HASH);
}

static void test_siphash24_gives_the_64_vectors_of_the_reference(void) {
    const uint8_t *key = siphash13_keys[SIPHASH_KEY_REFERENCE];
    size_t differ = 0;
    for (size_t n = 0; n < 64; n++) {
        uint64_t got = ld_siphash24(key, place_message(0, n), n);
        if (got == reference_hash(n)) continue;
        differ++;
        print_mismatch("ld_siphash24", n, 0, 0, got, reference_hash(n));
    }
    TEST_ASSERT_EQ(differ, (size_t)0);
}

static void test_siphash13_gives_the_vectors_of_rust_and_python(void) {
    size_t differ = 0;
    for (size_t v = 0; v < SIPHASH13_VECTORS; v++) {
        const siphash_vector *vector = &siphash13_vectors[v];
        uint64_t got = ld_siphash13(siphash13_keys[vector->key], place_message(0, vector->length), vector->length);
        if (got == vector->hash) continue;
        differ++;
        print_mismatch("ld_siphash13", vector->length, 0, 0, got, vector->hash);
    }
    TEST_ASSERT_EQ(differ, (size_t)0);
}

/* --- What the header promises --- */

/* Every vector again, with the key and the message each at every offset
 * from 0 to 15 bytes past alignment: a load that needs an alignment would
 * give another hash on an arch that ignores the low bits, trap in the
 * ubsan mode, or fault. */
static void test_any_alignment_gives_the_same_hash(void) {
    size_t differ = 0;
    for (size_t key_offset = 0; key_offset <= MAX_OFFSET; key_offset++)
        for (size_t message_offset = 0; message_offset <= MAX_OFFSET; message_offset++)
            differ += vectors_that_differ(key_offset, message_offset, false);
    TEST_ASSERT_EQ(differ, (size_t)0);
}

/* A message of length 0 may be NULL: nothing is read, and the hash is
 * that of the empty message. */
static void test_a_null_message_of_length_0(void) {
    const uint8_t *key = siphash13_keys[SIPHASH_KEY_REFERENCE];
    TEST_ASSERT_EQ(ld_siphash24(key, NULL, 0), reference_hash(0));
    TEST_ASSERT_EQ(ld_siphash13(key, NULL, 0), siphash13_vectors[0].hash);
    TEST_ASSERT_EQ(siphash13_vectors[0].length, (uint16_t)0);
}

/*
 * A page that can be read between two that cannot: each message, and then
 * each key, is placed right against the page below it, and right against
 * the page above it, and must hash as a copy elsewhere does. A read of a
 * byte before or past it would fault, and the test die of SIGSEGV.
 */
static const size_t guarded_lengths[] = {
    0,  1,  2,  3,  4,  5,  6,  7,  8,  9,  10, 11, 12, 13, 14, 15, 16, 17, 23, 24,
    25, 31, 32, 33, 63, 64, 65, 255, 256, 257, 4095, 4096,
};

static _Alignas(64) uint8_t copy_buffer[4096];

static size_t guarded_differ(siphash_function hash, const char *name, uint8_t *low, uint8_t *high) {
    static const uint8_t key[16] = {
        0x5d, 0x02, 0xe7, 0x91, 0x3c, 0xa8, 0x46, 0xbf, 0x10, 0x7e, 0xc3, 0x29, 0x84, 0xf5, 0x6a, 0xd8,
    };
    size_t differ = 0;
    for (size_t k = 0; k < sizeof guarded_lengths / sizeof guarded_lengths[0]; k++) {
        size_t n = guarded_lengths[k];
        /* The message's bytes at the bottom of the page, then at its top. */
        uint8_t *at[2] = { low, high - n };
        for (size_t where = 0; where < 2; where++) {
            lc_bytes_copy(copy_buffer, at[where], n);
            uint64_t got = hash(key, at[where], n), want = hash(key, copy_buffer, n);
            if (got == want) continue;
            differ++;
            print_mismatch(name, n, 0, (size_t)(uintptr_t)at[where] % 64, got, want);
        }
    }
    /* The key at the bottom of the page, then at its top. */
    const uint8_t *keys[2] = { low, high - 16 };
    for (size_t where = 0; where < 2; where++) {
        lc_bytes_copy(copy_buffer, keys[where], 16);
        const uint8_t *message = place_message(0, 64);
        uint64_t got = hash(keys[where], message, 64), want = hash(copy_buffer, message, 64);
        if (got == want) continue;
        differ++;
        print_mismatch(name, 64, (size_t)(uintptr_t)keys[where] % 64, 0, got, want);
    }
    return differ;
}

static void test_reads_no_byte_before_or_past_its_key_and_message(void) {
    size_t page = lc_runtime_page_size();
    uint8_t *area = lc_kernel_map_memory(NULL, 3 * page, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    TEST_REQUIRE(area != MAP_FAILED);
    uint8_t *low = area + page, *high = area + 2 * page;
    for (size_t i = 0; i < page; i++) low[i] = (uint8_t)(i * 167 + 13);
    TEST_REQUIRE(lc_kernel_protect_memory(area, page, PROT_NONE) == 0);
    TEST_REQUIRE(lc_kernel_protect_memory(high, page, PROT_NONE) == 0);

    size_t differ = guarded_differ(ld_siphash13, "ld_siphash13", low, high) +
                    guarded_differ(ld_siphash24, "ld_siphash24", low, high);
    TEST_ASSERT_EQ(differ, (size_t)0);
    (void)lc_kernel_unmap_memory(area, 3 * page);
}

/* --- No system call: a child under a seccomp filter --- */

/* As <linux/seccomp.h>, <linux/filter.h> and <linux/audit.h> give them. */
#define SECCOMP_RET_KILL_PROCESS 0x80000000u
#define SECCOMP_RET_ALLOW        0x7fff0000u
#define BPF_LD_W_ABS             0x20    /* BPF_LD | BPF_W | BPF_ABS */
#define BPF_JEQ_K                0x15    /* BPF_JMP | BPF_JEQ | BPF_K */
#define BPF_RET_K                0x06    /* BPF_RET | BPF_K */
#define SECCOMP_DATA_NR          0       /* offsetof(struct seccomp_data, nr) */
#define SECCOMP_DATA_ARCH        4       /* offsetof(struct seccomp_data, arch) */
#if defined(__x86_64__)
#define AUDIT_ARCH_THIS 0xc000003eu      /* AUDIT_ARCH_X86_64 */
#elif defined(__aarch64__)
#define AUDIT_ARCH_THIS 0xc00000b7u      /* AUDIT_ARCH_AARCH64 */
#endif

typedef struct {
    uint16_t code;
    uint8_t  jt;
    uint8_t  jf;
    uint32_t k;
} bpf_insn;

typedef struct {
    uint16_t        length;
    const bpf_insn *filter;
} bpf_program;

/* Every system call of this arch, for the probe below. */
static const bpf_insn allow_all[] = {
    { BPF_LD_W_ABS, 0, 0, SECCOMP_DATA_ARCH },
    { BPF_JEQ_K, 1, 0, AUDIT_ARCH_THIS },
    { BPF_RET_K, 0, 0, SECCOMP_RET_KILL_PROCESS },
    { BPF_RET_K, 0, 0, SECCOMP_RET_ALLOW },
};

/* exit_group of this arch alone: any other call kills the process. */
static const bpf_insn allow_exit_group[] = {
    { BPF_LD_W_ABS, 0, 0, SECCOMP_DATA_ARCH },
    { BPF_JEQ_K, 0, 3, AUDIT_ARCH_THIS },
    { BPF_LD_W_ABS, 0, 0, SECCOMP_DATA_NR },
    { BPF_JEQ_K, 0, 1, SYS_exit_group },
    { BPF_RET_K, 0, 0, SECCOMP_RET_ALLOW },
    { BPF_RET_K, 0, 0, SECCOMP_RET_KILL_PROCESS },
};

/* Put the calling process under the filter: true when it is. */
static bool enter_filter(const bpf_insn *filter, size_t length) {
    bpf_program program = { (uint16_t)length, filter };
    if (lc_kernel_prctl(PR_SET_NO_NEW_PRIVS, 1, 0, 0, 0) != 0) return false;
    return lc_kernel_prctl(PR_SET_SECCOMP, SECCOMP_MODE_FILTER, (uint64_t)(uintptr_t)&program, 0, 0) == 0;
}

/* Run body in a child and give its wait status, or -1 when it could not
 * be forked or waited for. */
static int32_t in_child(int32_t (*body)(void)) {
    lc_sysret pid = lc_kernel_fork();
    if (pid == 0) lc_kernel_exit(body());
    if (pid < 0) return -1;
    int32_t status = 0;
    if (lc_kernel_wait_for_child((int32_t)pid, &status, 0) != pid) return -1;
    return status;
}

/* Does a seccomp filter work here? qemu-user does not run a guest's: it
 * refuses it, or hands it to its own process, whose calls are of the
 * host's arch, which the filter then kills. */
static int32_t probe_body(void) {
    return enter_filter(allow_all, sizeof allow_all / sizeof allow_all[0]) ? 0 : 1;
}

/* 0 when every vector, at offsets 0 and 3, gives its hash under the
 * filter; 1 when one differs; 2 when the filter is refused. */
static int32_t no_syscall_body(void) {
    if (!enter_filter(allow_exit_group, sizeof allow_exit_group / sizeof allow_exit_group[0])) return 2;
    size_t differ = vectors_that_differ(0, 0, true) + vectors_that_differ(3, 3, true);
    return differ == 0 ? 0 : 1;
}

static void test_makes_no_system_call(void) {
    if (in_child(probe_body) != 0) TEST_SKIP("seccomp filters do not work here, as under qemu-user");
    int32_t status = in_child(no_syscall_body);
    TEST_REQUIRE(status != -1);
    int32_t killed_by = status & 0x7f, code = (status >> 8) & 0xff;
    if (killed_by == LC_SIGSYS) _test_print_text("  the child made a system call that the filter does not allow\n");
    if (killed_by == 0 && code == 1) _test_print_text("  a vector differed in the child\n");
    if (killed_by == 0 && code == 2) _test_print_text("  the child could not install the filter\n");
    TEST_ASSERT_EQ(killed_by, 0);
    TEST_ASSERT_EQ(code, 0);
}

int main(int argc, char **argv, char **envp) {
    (void)envp;
    test_init(argc, argv);

    TEST_RUN(test_siphash24_gives_the_papers_vector);
    TEST_RUN(test_siphash24_gives_the_64_vectors_of_the_reference);
    TEST_RUN(test_siphash13_gives_the_vectors_of_rust_and_python);
    TEST_RUN(test_any_alignment_gives_the_same_hash);
    TEST_RUN(test_a_null_message_of_length_0);
    TEST_RUN(test_reads_no_byte_before_or_past_its_key_and_message);
    TEST_RUN(test_makes_no_system_call);
    return test_main();
}
