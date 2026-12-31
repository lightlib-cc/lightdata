/*
 * test_bytes.c — tests for ld_bytes, the byte buffer (<lightdata/bytes.h>).
 *
 * test_bytes_pages runs them again with lc_allocator_heap wrapped to give
 * lightc's pages (tests/over_pages.c), so every buffer here made with
 * ld_bytes_create, or with lc_allocator_heap(), is over pages there: the
 * tests that look at a capacity ask the buffer's allocator which it is,
 * as a block of pages is a whole number of pages. tests/test_check.c
 * breaks each invariant of ld_bytes_check, tests/test_allocator.c has each
 * allocation refused in turn and counts the bytes held, and
 * tests/test_pages_only.c uses a buffer over pages in a program with no
 * heap.o, as a growing buffer of pages written by hand did.
 */

#include "test.h"
#include "regress/misuse.h"   /* misuse_expect_panic, for the misuse lightdata stops */
#include <lightc/memory.h>
#include <lightc/string.h>
#include <lightdata/bytes.h>

/* The capacity of a first block that holds need bytes, and of each growth
 * from capacity to hold need, as bytes.h's "Memory" gives them: 64, or
 * twice the capacity, doubled until it holds need; a whole number of pages
 * over pages. */
static size_t grown(const ld_bytes *b, size_t capacity, size_t need) {
    size_t c = capacity == 0 ? 64 : capacity * 2;
    while (c < need) c *= 2;
    if (b->allocator.kind == LC_ALLOCATOR_PAGES) c = (c + LC_PAGE_SIZE - 1) / LC_PAGE_SIZE * LC_PAGE_SIZE;
    return c;
}

/* The buffer holds the n bytes at expect, readable, with the NUL after. */
static void holds(const ld_bytes *b, const void *expect, size_t n) {
    ld_bytes_check(b);
    TEST_ASSERT_EQ(ld_bytes_count(b), n);
    TEST_ASSERT_EQ(ld_bytes_is_empty(b), n == 0);
    if (n > 0 && ld_bytes_count(b) == n) {
        TEST_ASSERT(lc_bytes_compare(ld_bytes_data(b), expect, n) == 0);
        TEST_ASSERT_EQ(ld_bytes_data(b)[n], (uint8_t)0);
    }
}

/* ========================================================================
 * Made, appended to, read
 * ======================================================================== */

static void test_bytes_create(void) {
    ld_bytes b = ld_bytes_create();
    ld_bytes_check(&b);
    TEST_ASSERT_EQ(ld_bytes_count(&b), (size_t)0);
    TEST_ASSERT(ld_bytes_is_empty(&b));
    TEST_ASSERT_NULL(ld_bytes_data(&b));
    TEST_ASSERT_EQ(ld_bytes_text(&b)[0], '\0');
    TEST_ASSERT_EQ(b.max_count, LD_NO_LIMIT);
    TEST_ASSERT_EQ(b.max_bytes, LD_NO_LIMIT);
    ld_bytes_destroy(&b);
    ld_bytes_check(&b);
}

static void test_bytes_append_and_text(void) {
    ld_bytes b = ld_bytes_create();
    TEST_REQUIRE_OK(ld_bytes_append(&b, "hello", 5));
    holds(&b, "hello", 5);
    TEST_REQUIRE_OK(ld_bytes_append(&b, ", world", 7));
    holds(&b, "hello, world", 12);
    const char *text = ld_bytes_text(&b);
    TEST_ASSERT_STR_EQ(text, lc_string_length(text), "hello, world", (size_t)12);
    TEST_ASSERT((const void *)text == (const void *)ld_bytes_data(&b));
    TEST_ASSERT_EQ(b.capacity, grown(&b, 0, 13));
    ld_bytes_destroy(&b);
}

/* Bytes with a NUL among them are all readable; the text ends at it. */
static void test_bytes_binary_with_a_nul(void) {
    ld_bytes b = ld_bytes_create();
    static const uint8_t bin[] = { 'a', 0, 'b', 0xff, 0 };
    TEST_REQUIRE_OK(ld_bytes_append(&b, bin, sizeof bin));
    holds(&b, bin, sizeof bin);
    TEST_ASSERT_EQ(lc_string_length(ld_bytes_text(&b)), (size_t)1);
    ld_bytes_destroy(&b);
}

/* Many small appends: the bytes in order, through the growths, each to
 * twice the capacity. */
static void test_bytes_many_small_appends(void) {
    ld_bytes b = ld_bytes_create();
    size_t capacity = 0;
    for (uint32_t i = 0; i < 20000; i++) {
        uint8_t byte = (uint8_t)(i * 7);
        TEST_REQUIRE_OK(ld_bytes_append(&b, &byte, 1));
        if (b.capacity != capacity) {
            TEST_ASSERT_EQ(b.capacity, grown(&b, capacity, i + 2));
            capacity = b.capacity;
        }
    }
    ld_bytes_check(&b);
    TEST_ASSERT_EQ(ld_bytes_count(&b), (size_t)20000);
    const uint8_t *data = ld_bytes_data(&b);
    for (uint32_t i = 0; i < 20000; i++) TEST_REQUIRE_EQ(data[i], (uint8_t)(i * 7));
    ld_bytes_destroy(&b);
}

/* An append of 0 bytes adds nothing and changes nothing, a reserve going
 * on among it. */
static void test_bytes_append_of_nothing(void) {
    ld_bytes b = ld_bytes_create();
    TEST_ASSERT_OK(ld_bytes_append(&b, "", 0));
    TEST_ASSERT_NULL(ld_bytes_data(&b));
    TEST_REQUIRE_OK(ld_bytes_append(&b, "ab", 2));
    size_t room = 0;
    TEST_REQUIRE_PTR_OK(ld_bytes_reserve(&b, 4, &room));
    TEST_ASSERT_OK(ld_bytes_append(&b, "x", 0));
    TEST_ASSERT_EQ(b.reserved, room);
    ld_bytes_commit(&b, 0);
    holds(&b, "ab", 2);
    ld_bytes_destroy(&b);
}

/* The buffer's own readable bytes, copied as they were when the call
 * began, across a growth and across a move to the front. */
static void test_bytes_append_of_its_own_bytes(void) {
    ld_bytes b = ld_bytes_create();
    TEST_REQUIRE_OK(ld_bytes_append(&b, "abcdefgh", 8));
    for (int i = 0; i < 10; i++) TEST_REQUIRE_OK(ld_bytes_append(&b, ld_bytes_data(&b), ld_bytes_count(&b)));
    TEST_ASSERT_EQ(ld_bytes_count(&b), (size_t)8 << 10);
    const uint8_t *data = ld_bytes_data(&b);
    for (size_t i = 0; i < ld_bytes_count(&b); i++) TEST_REQUIRE_EQ(data[i], (uint8_t)('a' + i % 8));
    ld_bytes_check(&b);

    /* The middle of them, after a consume, so that the append moves them
     * to the front, or grows. */
    ld_bytes_clear(&b);
    TEST_REQUIRE_OK(ld_bytes_append(&b, "0123456789", 10));
    TEST_REQUIRE_OK(ld_bytes_consume(&b, 2));
    TEST_REQUIRE_OK(ld_bytes_append(&b, ld_bytes_data(&b) + 3, 4));   /* "5678" */
    holds(&b, "234567895678", 12);
    ld_bytes_destroy(&b);
}

/* Bytes that lie in the block but are not all readable, and a range that
 * runs past the end of the address space: LC_ERR_INVAL, none read, the
 * buffer as it was. */
static void test_bytes_append_of_bytes_not_readable_is_inval(void) {
    ld_bytes b = ld_bytes_create();
    TEST_REQUIRE_OK(ld_bytes_append(&b, "0123456789", 10));
    TEST_REQUIRE_OK(ld_bytes_consume(&b, 4));
    const uint8_t *front = ld_bytes_data(&b);
    TEST_ASSERT_EQ(ld_bytes_append(&b, front - 2, 2).error, (int32_t)LC_ERR_INVAL);    /* consumed */
    TEST_ASSERT_EQ(ld_bytes_append(&b, front - 1, 3).error, (int32_t)LC_ERR_INVAL);    /* across the front */
    TEST_ASSERT_EQ(ld_bytes_append(&b, front + 4, 4).error, (int32_t)LC_ERR_INVAL);    /* across the end */
    TEST_ASSERT_EQ(ld_bytes_append(&b, front + 6, 1).error, (int32_t)LC_ERR_INVAL);    /* the NUL */
    size_t room = 0;
    uint8_t *p = ld_bytes_reserve(&b, 8, &room).value;
    TEST_REQUIRE_NOT_NULL(p);
    lc_bytes_fill(p, 'r', 8);
    TEST_ASSERT_EQ(ld_bytes_append(&b, p, 8).error, (int32_t)LC_ERR_INVAL);           /* the room */
    TEST_ASSERT_EQ(b.reserved, room);                                                   /* still going on */
    ld_bytes_commit(&b, 0);
    TEST_ASSERT_EQ(ld_bytes_append(&b, (const void *)(UINTPTR_MAX - 8), 16).error, (int32_t)LC_ERR_INVAL);
    TEST_ASSERT_EQ(ld_bytes_append(&b, front, SIZE_MAX).error, (int32_t)LC_ERR_INVAL);
    holds(&b, "456789", 6);
    ld_bytes_destroy(&b);
}

/* ========================================================================
 * Reserve, then commit
 * ======================================================================== */

static void test_bytes_reserve_and_commit(void) {
    ld_bytes b = ld_bytes_create();
    size_t room = 0;
    lc_result_ptr r = ld_bytes_reserve(&b, 100, &room);
    TEST_REQUIRE_PTR_OK(r);
    TEST_ASSERT(room >= 100);
    TEST_ASSERT_EQ(room, b.capacity - 1);   /* all but the NUL's byte */
    TEST_ASSERT_EQ(ld_bytes_count(&b), (size_t)0);   /* nothing readable yet */
    lc_bytes_copy(r.value, "read into place", 15);
    ld_bytes_commit(&b, 15);
    holds(&b, "read into place", 15);
    TEST_ASSERT_EQ(b.reserved, (size_t)0);

    /* A second reserve, with nothing moved, gives the same room again; a
     * commit of fewer than the room leaves the rest not readable. */
    size_t again = 0;
    uint8_t *p = ld_bytes_reserve(&b, 10, &room).value;
    uint8_t *q = ld_bytes_reserve(&b, 1, &again).value;
    TEST_ASSERT(p == q);
    TEST_ASSERT_EQ(room, again);
    lc_bytes_fill(q, 'x', again);
    ld_bytes_commit(&b, 3);
    holds(&b, "read into placexxx", 18);
    ld_bytes_commit(&b, 0);                  /* no reserve going on: 0 is all it may count */
    holds(&b, "read into placexxx", 18);

    /* room may be NULL. */
    p = ld_bytes_reserve(&b, 2, NULL).value;
    TEST_REQUIRE_NOT_NULL(p);
    p[0] = '!';
    ld_bytes_commit(&b, 1);
    holds(&b, "read into placexxx!", 19);
    ld_bytes_destroy(&b);
}

/* A reserve of 0 gives the room there is, and the first block when there
 * is none. */
static void test_bytes_reserve_of_nothing(void) {
    ld_bytes b = ld_bytes_create();
    size_t room = 0;
    TEST_REQUIRE_PTR_OK(ld_bytes_reserve(&b, 0, &room));
    TEST_ASSERT_NOT_NULL(b.data);
    TEST_ASSERT_EQ(room, b.capacity - 1);
    ld_bytes_commit(&b, 0);
    ld_bytes_check(&b);
    ld_bytes_destroy(&b);
}

/* Each call that changes the buffer but commit ends a reserve, and the
 * byte after the readable ones is the NUL again, whatever was written
 * there. */
static void test_bytes_each_change_ends_a_reserve(void) {
    for (int call = 0; call < 6; call++) {
        ld_bytes b = ld_bytes_create();
        TEST_REQUIRE_OK(ld_bytes_append(&b, "abcd", 4));
        size_t room = 0;
        uint8_t *p = ld_bytes_reserve(&b, 16, &room).value;
        TEST_REQUIRE_NOT_NULL(p);
        lc_bytes_fill(p, 'z', room);   /* the NUL's byte among them */
        switch (call) {
        case 0: TEST_REQUIRE_OK(ld_bytes_append(&b, "e", 1)); break;
        case 1: TEST_REQUIRE_OK(ld_bytes_consume(&b, 1)); break;
        case 2: ld_bytes_clear(&b); break;
        case 3: TEST_REQUIRE_OK(ld_bytes_shrink(&b)); break;
        case 4: TEST_REQUIRE_OK(ld_bytes_set_limits(&b, LD_LIMITS_NONE)); break;
        default: TEST_REQUIRE_PTR_OK(ld_bytes_reserve(&b, 1, NULL)); ld_bytes_commit(&b, 0); break;
        }
        TEST_ASSERT_EQ(b.reserved, (size_t)0);
        ld_bytes_check(&b);   /* the NUL is there */
        TEST_ASSERT_EQ(ld_bytes_text(&b)[ld_bytes_count(&b)], '\0');
        ld_bytes_destroy(&b);
    }
}

/* What commit and text do with a mistake of the program: each stops it. */
static ld_bytes misuse_bytes;

static int32_t commit_past_the_room(void) {
    size_t room = 0;
    if (lc_ptr_is_err(ld_bytes_reserve(&misuse_bytes, 8, &room))) return MISUSE_STEP_SETUP;
    ld_bytes_commit(&misuse_bytes, room + 1);
    return MISUSE_WENT_ON;
}

static int32_t commit_a_failed_read(void) {
    if (lc_ptr_is_err(ld_bytes_reserve(&misuse_bytes, 8, NULL))) return MISUSE_STEP_SETUP;
    int64_t got = -11;   /* -EAGAIN, as a read returns it */
    ld_bytes_commit(&misuse_bytes, (size_t)got);
    return MISUSE_WENT_ON;
}

static int32_t commit_with_no_reserve(void) {
    ld_bytes_commit(&misuse_bytes, 1);
    return MISUSE_WENT_ON;
}

static int32_t commit_after_an_append_ended_it(void) {
    if (lc_ptr_is_err(ld_bytes_reserve(&misuse_bytes, 8, NULL))) return MISUSE_STEP_SETUP;
    if (lc_is_err(ld_bytes_append(&misuse_bytes, "a", 1))) return MISUSE_STEP_SETUP;
    ld_bytes_commit(&misuse_bytes, 4);
    return MISUSE_WENT_ON;
}

static int32_t text_while_a_reserve_goes_on(void) {
    if (lc_ptr_is_err(ld_bytes_reserve(&misuse_bytes, 8, NULL))) return MISUSE_STEP_SETUP;
    (void)ld_bytes_text(&misuse_bytes);
    return MISUSE_WENT_ON;
}

static void test_bytes_commit_past_the_room_and_text_in_a_reserve_trap(void) {
    misuse_bytes = ld_bytes_create();
    TEST_REQUIRE_OK(ld_bytes_append(&misuse_bytes, "data", 4));
    misuse_expect_panic(commit_past_the_room, "ld_bytes_commit");
    misuse_expect_panic(commit_a_failed_read, "ld_bytes_commit");
    misuse_expect_panic(commit_with_no_reserve, "ld_bytes_commit");
    misuse_expect_panic(commit_after_an_append_ended_it, "ld_bytes_commit");
    misuse_expect_panic(text_while_a_reserve_goes_on, "ld_bytes_text");
    ld_bytes_destroy(&misuse_bytes);
}

/* ========================================================================
 * Consume
 * ======================================================================== */

/* A consume moves no byte: the bytes after it stay where they were. The
 * consume of the last byte starts the buffer again at its front. */
static void test_bytes_consume_moves_nothing(void) {
    ld_bytes b = ld_bytes_create();
    TEST_REQUIRE_OK(ld_bytes_append(&b, "0123456789", 10));
    const uint8_t *data = ld_bytes_data(&b);
    const uint8_t *block = b.data;
    TEST_REQUIRE_OK(ld_bytes_consume(&b, 3));
    TEST_ASSERT(ld_bytes_data(&b) == data + 3);
    TEST_ASSERT(b.data == block);
    holds(&b, "3456789", 7);
    TEST_ASSERT_OK(ld_bytes_consume(&b, 0));
    holds(&b, "3456789", 7);
    TEST_ASSERT_EQ(ld_bytes_consume(&b, 8).error, (int32_t)LC_ERR_INVAL);
    TEST_ASSERT_EQ(ld_bytes_consume(&b, SIZE_MAX).error, (int32_t)LC_ERR_INVAL);
    holds(&b, "3456789", 7);
    TEST_REQUIRE_OK(ld_bytes_consume(&b, 7));
    TEST_ASSERT_EQ(b.start, (size_t)0);
    TEST_ASSERT(ld_bytes_data(&b) == block);
    holds(&b, "", 0);
    TEST_ASSERT_EQ(ld_bytes_text(&b)[0], '\0');
    ld_bytes_destroy(&b);

    ld_bytes none = ld_bytes_create();
    TEST_ASSERT_OK(ld_bytes_consume(&none, 0));
    TEST_ASSERT_EQ(ld_bytes_consume(&none, 1).error, (int32_t)LC_ERR_INVAL);
    ld_bytes_check(&none);
}

/* The room consumed at the front is given back when the back has not the
 * room asked: by a move to the front when that room is at least as large
 * as the readable bytes, which moves them in the same block; else by a
 * growth, which copies them alone into a new block. */
static void test_bytes_front_given_back_or_grown(void) {
    ld_bytes b = ld_bytes_create();
    uint8_t chunk[256];
    for (size_t i = 0; i < sizeof chunk; i++) chunk[i] = (uint8_t)i;
    size_t capacity = grown(&b, 0, 1);
    size_t fill = capacity - 1;   /* readable bytes the first block holds */
    while (ld_bytes_count(&b) < fill) {
        size_t n = fill - ld_bytes_count(&b) < sizeof chunk ? fill - ld_bytes_count(&b) : sizeof chunk;
        TEST_REQUIRE_OK(ld_bytes_append(&b, chunk, n));
    }
    TEST_ASSERT_EQ(b.capacity, capacity);
    const uint8_t *block = b.data;

    /* Consume more than half: the front is larger than what is left, so
     * an append the back has no room for moves them there. */
    size_t keep = fill / 4;
    TEST_REQUIRE_OK(ld_bytes_consume(&b, fill - keep));
    uint8_t expect[8];
    lc_bytes_copy(expect, ld_bytes_data(&b), keep < 8 ? keep : 8);
    TEST_REQUIRE_OK(ld_bytes_append(&b, chunk, 8));
    TEST_ASSERT(b.data == block);
    TEST_ASSERT_EQ(b.capacity, capacity);
    TEST_ASSERT_EQ(b.start, (size_t)0);
    TEST_ASSERT_EQ(ld_bytes_count(&b), keep + 8);
    TEST_ASSERT(lc_bytes_compare(ld_bytes_data(&b), expect, keep < 8 ? keep : 8) == 0);
    ld_bytes_check(&b);

    /* Fill it again, then consume less than half: the front is smaller
     * than what is left, so the buffer grows instead. */
    while (ld_bytes_count(&b) < fill) TEST_REQUIRE_OK(ld_bytes_append(&b, chunk, 1));
    TEST_REQUIRE_OK(ld_bytes_consume(&b, fill / 4));
    size_t left = ld_bytes_count(&b);
    TEST_REQUIRE_OK(ld_bytes_append(&b, chunk, 2));
    TEST_ASSERT_EQ(b.capacity, grown(&b, capacity, left + 3));
    TEST_ASSERT_EQ(b.start, (size_t)0);
    TEST_ASSERT_EQ(ld_bytes_count(&b), left + 2);
    ld_bytes_check(&b);
    ld_bytes_destroy(&b);
}

/* Over a block that cannot grow, a buffer of the caller's that holds
 * nothing more, an append the back has no room for, with a front smaller
 * than the readable bytes, still succeeds when the block holds it once
 * they move to its front; only one the block cannot hold either is
 * LC_ERR_NOMEM. */
static void test_bytes_refused_growth_moves_to_the_front(void) {
    static _Alignas(16) uint8_t memory[64];
    lc_allocator_buffer fixed;
    ld_bytes b = ld_bytes_create_with(lc_allocator_from_buffer(&fixed, memory, sizeof memory), LD_LIMITS_NONE);
    TEST_REQUIRE_OK(ld_bytes_append(&b, "0123456789abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMN", 50));
    TEST_REQUIRE_OK(ld_bytes_consume(&b, 10));   /* 40 readable from 10 */
    TEST_REQUIRE_OK(ld_bytes_append(&b, "OPQRSTUVWXYZ!@#$%^&*", 20));
    TEST_ASSERT(b.data == memory);
    TEST_ASSERT_EQ(b.start, (size_t)0);
    holds(&b, "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ!@#$%^&*", 60);
    TEST_ASSERT_EQ(ld_bytes_append(&b, "1234", 4).error, (int32_t)LC_ERR_NOMEM);
    holds(&b, "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ!@#$%^&*", 60);
    ld_bytes_destroy(&b);
}

/* A consumer and a producer at once, in a buffer that stays small: the
 * bytes come out in order, and the block stops growing. */
static void test_bytes_stream_through_a_small_buffer(void) {
    ld_bytes b = ld_bytes_create();
    uint32_t next_in = 0, next_out = 0;
    size_t most = 0;
    for (int round = 0; round < 3000; round++) {
        size_t n = 1 + (size_t)(round * 37) % 300, room = 0;
        uint8_t *p = ld_bytes_reserve(&b, n, &room).value;
        TEST_REQUIRE_NOT_NULL(p);
        for (size_t i = 0; i < n; i++) p[i] = (uint8_t)(next_in++ * 13);
        ld_bytes_commit(&b, n);
        size_t take = ld_bytes_count(&b) > 200 ? ld_bytes_count(&b) - (size_t)(round % 7) * 20 : 0;
        const uint8_t *data = ld_bytes_data(&b);
        for (size_t i = 0; i < take; i++) TEST_REQUIRE_EQ(data[i], (uint8_t)(next_out++ * 13));
        TEST_REQUIRE_OK(ld_bytes_consume(&b, take));
        if (b.capacity > most) most = b.capacity;
        ld_bytes_check(&b);
    }
    TEST_ASSERT(most <= grown(&b, 0, 1) * 16);
    ld_bytes_destroy(&b);
}

/* ========================================================================
 * Clear, shrink, destroy
 * ======================================================================== */

static void test_bytes_clear_keeps_the_block(void) {
    ld_bytes b = ld_bytes_create();
    TEST_REQUIRE_OK(ld_bytes_append(&b, "abc", 3));
    TEST_REQUIRE_OK(ld_bytes_consume(&b, 1));
    const uint8_t *block = b.data;
    size_t capacity = b.capacity;
    ld_bytes_clear(&b);
    TEST_ASSERT(b.data == block);
    TEST_ASSERT_EQ(b.capacity, capacity);
    TEST_ASSERT_EQ(b.start, (size_t)0);
    holds(&b, "", 0);
    TEST_ASSERT_EQ(ld_bytes_text(&b)[0], '\0');
    ld_bytes none = ld_bytes_create();
    ld_bytes_clear(&none);
    ld_bytes_check(&none);
    ld_bytes_destroy(&b);
}

static void test_bytes_shrink(void) {
    ld_bytes b = ld_bytes_create();
    uint8_t chunk[1000];
    lc_bytes_fill(chunk, 'q', sizeof chunk);
    for (int i = 0; i < 20; i++) TEST_REQUIRE_OK(ld_bytes_append(&b, chunk, sizeof chunk));
    TEST_REQUIRE_OK(ld_bytes_consume(&b, 19990));
    TEST_REQUIRE_OK(ld_bytes_shrink(&b));
    TEST_ASSERT_EQ(b.capacity, grown(&b, 0, 1) == 64 ? (size_t)11 : (size_t)LC_PAGE_SIZE);
    TEST_ASSERT_EQ(b.start, (size_t)0);
    holds(&b, chunk, 10);
    size_t capacity = b.capacity;
    TEST_REQUIRE_OK(ld_bytes_shrink(&b));   /* no smaller: nothing */
    TEST_ASSERT_EQ(b.capacity, capacity);
    TEST_REQUIRE_OK(ld_bytes_append(&b, "zz", 2));
    holds(&b, "qqqqqqqqqqzz", 12);
    ld_bytes_clear(&b);
    TEST_REQUIRE_OK(ld_bytes_shrink(&b));   /* empty: the block is freed */
    TEST_ASSERT_NULL(b.data);
    TEST_ASSERT_EQ(b.capacity, (size_t)0);
    ld_bytes_check(&b);
    TEST_REQUIRE_OK(ld_bytes_shrink(&b));   /* no block: nothing */
    TEST_REQUIRE_OK(ld_bytes_append(&b, "again", 5));
    holds(&b, "again", 5);
    ld_bytes_destroy(&b);
}

static void test_bytes_after_destroy_is_as_made(void) {
    ld_bytes b = ld_bytes_create_with(lc_allocator_heap(), (ld_limits){ .max_count = 100, .max_bytes = 1000 });
    TEST_REQUIRE_OK(ld_bytes_append(&b, "abc", 3));
    lc_allocator kept = b.allocator;
    ld_bytes_destroy(&b);
    TEST_ASSERT_NULL(b.data);
    TEST_ASSERT_EQ(ld_bytes_count(&b), (size_t)0);
    TEST_ASSERT_EQ(b.allocator.kind, kept.kind);
    TEST_ASSERT_EQ(b.max_count, (size_t)100);
    TEST_ASSERT_EQ(b.max_bytes, (size_t)1000);
    ld_bytes_check(&b);
    ld_bytes_destroy(&b);
    TEST_REQUIRE_OK(ld_bytes_append(&b, "x", 1));
    holds(&b, "x", 1);
    ld_bytes_destroy(&b);
}

/* ========================================================================
 * Limits, and sizes that do not fit
 * ======================================================================== */

/* max_count, the readable bytes: an append or a reserve past it is refused
 * before it allocates, the buffer as it was; a consume makes room. */
static void test_bytes_max_count(void) {
    ld_bytes b = ld_bytes_create_with(lc_allocator_heap(), (ld_limits){ .max_count = 10, .max_bytes = LD_NO_LIMIT });
    TEST_ASSERT_EQ(ld_bytes_append(&b, "0123456789X", 11).error, (int32_t)LC_ERR_NOSPC);
    TEST_ASSERT_NULL(b.data);
    TEST_REQUIRE_OK(ld_bytes_append(&b, "0123456789", 10));
    TEST_ASSERT_EQ(ld_bytes_append(&b, "X", 1).error, (int32_t)LC_ERR_NOSPC);
    TEST_ASSERT_EQ(ld_bytes_reserve(&b, 1, NULL).error, (int32_t)LC_ERR_NOSPC);
    holds(&b, "0123456789", 10);
    size_t room = 99;
    TEST_REQUIRE_PTR_OK(ld_bytes_reserve(&b, 0, &room));   /* the room max_count leaves: none */
    TEST_ASSERT_EQ(room, (size_t)0);
    ld_bytes_commit(&b, 0);
    TEST_REQUIRE_OK(ld_bytes_consume(&b, 4));
    TEST_REQUIRE_PTR_OK(ld_bytes_reserve(&b, 2, &room));
    TEST_ASSERT_EQ(room, (size_t)4);                        /* the room is under max_count too */
    ld_bytes_commit(&b, 0);
    TEST_REQUIRE_OK(ld_bytes_append(&b, "abcd", 4));
    holds(&b, "456789abcd", 10);
    ld_bytes_destroy(&b);
}

/* max_bytes, the block: count + n + 1 past it is refused; a growth stops
 * at it; and there the room at the front is given back, whatever its
 * size. */
static void test_bytes_max_bytes(void) {
    ld_bytes b = ld_bytes_create_with(lc_allocator_heap(), (ld_limits){ .max_count = LD_NO_LIMIT, .max_bytes = 100 });
    uint8_t chunk[100];
    for (size_t i = 0; i < sizeof chunk; i++) chunk[i] = (uint8_t)i;
    TEST_ASSERT_EQ(ld_bytes_append(&b, chunk, 100).error, (int32_t)LC_ERR_NOSPC);   /* and its NUL */
    TEST_REQUIRE_OK(ld_bytes_append(&b, chunk, 60));
    TEST_ASSERT_EQ(b.capacity, b.allocator.kind == LC_ALLOCATOR_PAGES ? (size_t)100 : (size_t)64);
    TEST_REQUIRE_OK(ld_bytes_append(&b, chunk + 60, 39));     /* 99 and the NUL: the whole limit */
    TEST_ASSERT_EQ(b.capacity, (size_t)100);
    holds(&b, chunk, 99);
    TEST_ASSERT_EQ(ld_bytes_append(&b, chunk, 1).error, (int32_t)LC_ERR_NOSPC);
    TEST_ASSERT_EQ(ld_bytes_reserve(&b, 1, NULL).error, (int32_t)LC_ERR_NOSPC);
    holds(&b, chunk, 99);

    /* At the limit, a consume of a few bytes, then an append of as many:
     * the readable bytes move to the front of the same block. */
    const uint8_t *block = b.data;
    TEST_REQUIRE_OK(ld_bytes_consume(&b, 5));
    TEST_REQUIRE_OK(ld_bytes_append(&b, chunk, 5));
    TEST_ASSERT(b.data == block);
    TEST_ASSERT_EQ(b.start, (size_t)0);
    TEST_ASSERT(lc_bytes_compare(ld_bytes_data(&b), chunk + 5, 94) == 0);
    TEST_ASSERT(lc_bytes_compare(ld_bytes_data(&b) + 94, chunk, 5) == 0);
    ld_bytes_check(&b);
    ld_bytes_destroy(&b);
}

/* A limit of 0: create_with keeps it, and append and reserve refuse with
 * LC_ERR_INVAL until set_limits gives limits, which refuses a 0 too. */
static void test_bytes_limit_of_zero(void) {
    ld_bytes b = ld_bytes_create_with(lc_allocator_heap(), (ld_limits){ .max_count = 0, .max_bytes = LD_NO_LIMIT });
    ld_bytes_check(&b);
    TEST_ASSERT_EQ(ld_bytes_append(&b, "a", 1).error, (int32_t)LC_ERR_INVAL);
    TEST_ASSERT_EQ(ld_bytes_reserve(&b, 0, NULL).error, (int32_t)LC_ERR_INVAL);
    TEST_ASSERT_OK(ld_bytes_append(&b, "a", 0));
    TEST_ASSERT_EQ(ld_bytes_set_limits(&b, (ld_limits){ .max_count = 5, .max_bytes = 0 }).error, (int32_t)LC_ERR_INVAL);
    TEST_ASSERT_EQ(b.max_count, (size_t)0);
    TEST_REQUIRE_OK(ld_bytes_set_limits(&b, (ld_limits){ .max_count = 5, .max_bytes = LD_NO_LIMIT }));
    TEST_REQUIRE_OK(ld_bytes_append(&b, "abcde", 5));
    holds(&b, "abcde", 5);
    ld_bytes_destroy(&b);
}

/* set_limits refuses limits below what the buffer holds, readable bytes
 * or block, and changes nothing then; a shrink makes room for them. */
static void test_bytes_set_limits(void) {
    ld_bytes b = ld_bytes_create();
    uint8_t chunk[300] = { 0 };
    TEST_REQUIRE_OK(ld_bytes_append(&b, chunk, 300));
    TEST_ASSERT_EQ(ld_bytes_set_limits(&b, (ld_limits){ .max_count = 299, .max_bytes = LD_NO_LIMIT }).error,
                   (int32_t)LC_ERR_NOSPC);
    TEST_ASSERT_EQ(ld_bytes_set_limits(&b, (ld_limits){ .max_count = 300, .max_bytes = 301 }).error,
                   (int32_t)LC_ERR_NOSPC);   /* the block is larger */
    TEST_ASSERT_EQ(b.max_count, LD_NO_LIMIT);
    TEST_REQUIRE_OK(ld_bytes_consume(&b, 200));
    TEST_REQUIRE_OK(ld_bytes_shrink(&b));
    ld_limits limits = { .max_count = 100, .max_bytes = b.capacity };
    TEST_REQUIRE_OK(ld_bytes_set_limits(&b, limits));
    TEST_ASSERT_EQ(ld_bytes_append(&b, chunk, 1).error, (int32_t)LC_ERR_NOSPC);
    TEST_REQUIRE_OK(ld_bytes_set_limits(&b, LD_LIMITS_NONE));
    TEST_REQUIRE_OK(ld_bytes_append(&b, chunk, 1));
    ld_bytes_check(&b);
    ld_bytes_destroy(&b);
}

/* A size that does not fit in a size_t is LC_ERR_NOMEM, past a limit or
 * not; one the allocator cannot give is too; the buffer is as it was. */
static void test_bytes_size_that_does_not_fit_is_nomem(void) {
    ld_bytes b = ld_bytes_create();
    TEST_REQUIRE_OK(ld_bytes_append(&b, "abc", 3));
    const uint8_t *block = b.data;
    TEST_ASSERT_EQ(ld_bytes_reserve(&b, SIZE_MAX - 3, NULL).error, (int32_t)LC_ERR_NOMEM);
    TEST_ASSERT_EQ(ld_bytes_reserve(&b, SIZE_MAX, NULL).error, (int32_t)LC_ERR_NOMEM);
    TEST_ASSERT_EQ(ld_bytes_reserve(&b, SIZE_MAX - 4, NULL).error, (int32_t)LC_ERR_NOMEM);   /* fits, no memory */
    TEST_ASSERT_EQ(ld_bytes_reserve(&b, (size_t)1 << 62, NULL).error, (int32_t)LC_ERR_NOMEM);
    TEST_ASSERT(b.data == block);
    holds(&b, "abc", 3);
    ld_bytes_destroy(&b);

    ld_bytes limited = ld_bytes_create_with(lc_allocator_heap(), (ld_limits){ .max_count = 10, .max_bytes = 10 });
    TEST_REQUIRE_OK(ld_bytes_append(&limited, "abc", 3));
    TEST_ASSERT_EQ(ld_bytes_reserve(&limited, SIZE_MAX - 2, NULL).error, (int32_t)LC_ERR_NOMEM);
    TEST_ASSERT_EQ(ld_bytes_reserve(&limited, SIZE_MAX - 4, NULL).error, (int32_t)LC_ERR_NOSPC);
    holds(&limited, "abc", 3);
    ld_bytes_destroy(&limited);
}

int main(int argc, char **argv, char **envp) {
    (void)envp;
    test_init(argc, argv);

    TEST_RUN(test_bytes_create);
    TEST_RUN(test_bytes_append_and_text);
    TEST_RUN(test_bytes_binary_with_a_nul);
    TEST_RUN(test_bytes_many_small_appends);
    TEST_RUN(test_bytes_append_of_nothing);
    TEST_RUN(test_bytes_append_of_its_own_bytes);
    TEST_RUN(test_bytes_append_of_bytes_not_readable_is_inval);
    TEST_RUN(test_bytes_reserve_and_commit);
    TEST_RUN(test_bytes_reserve_of_nothing);
    TEST_RUN(test_bytes_each_change_ends_a_reserve);
    TEST_RUN(test_bytes_commit_past_the_room_and_text_in_a_reserve_trap);
    TEST_RUN(test_bytes_consume_moves_nothing);
    TEST_RUN(test_bytes_front_given_back_or_grown);
    TEST_RUN(test_bytes_refused_growth_moves_to_the_front);
    TEST_RUN(test_bytes_stream_through_a_small_buffer);
    TEST_RUN(test_bytes_clear_keeps_the_block);
    TEST_RUN(test_bytes_shrink);
    TEST_RUN(test_bytes_after_destroy_is_as_made);
    TEST_RUN(test_bytes_max_count);
    TEST_RUN(test_bytes_max_bytes);
    TEST_RUN(test_bytes_limit_of_zero);
    TEST_RUN(test_bytes_set_limits);
    TEST_RUN(test_bytes_size_that_does_not_fit_is_nomem);

    return test_main();
}
