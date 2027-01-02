/*
 * test_pages_only.c — every container that allocates, made over lightc's
 * pages alone, in a program that links no heap.o.
 *
 * ld_array_create_with, ld_hashmap_create_with,
 * ld_hashmap_create_keyed_with, ld_bytemap_create_with,
 * ld_bytemap_create_keyed_with, ld_ringbuf_init_with and
 * ld_bytes_create_with take the
 * allocator of pages, lc_allocator_pages(), which is inline in
 * <lightc/allocator.h>; the plain make functions, which use the heap, are
 * in src/plain.c, which this program does not call, and lightc's
 * allocator reaches the heap only through weak references. So nothing
 * here names a function of lightc's heap.o, and the program links none of
 * it: lc_allocator_heap and three functions of heap.o, declared below as
 * weak references of this program's own, are 0. A weak reference takes
 * no object out of liblightc.a, so they change nothing it links.
 * tests/heap_free.sh checks the same with nm, from outside.
 *
 * Each container is used through its life over pages: made, filled past
 * a few growths, checked, emptied and destroyed, and made again; the byte
 * map of borrowed keys holds the names of a source text, reserved for
 * them first, so its only block is its table. The byte
 * buffer is used as a growing buffer of pages written by hand is, by a
 * program that builds an archive's records: a list of names, each with
 * its NUL, written in place; records of a size known only once written,
 * in room reserved first; a body of a size given ahead, read straight
 * into the buffer; and the buffer reset for the next, its pages kept.
 */

#include "test.h"
#include <lightc/allocator.h>
#include <lightc/format.h>
#include <lightc/memory.h>
#include <lightc/string.h>
#include <lightdata/array.h>
#include <lightdata/bytes.h>
#include <lightdata/bytemap.h>
#include <lightdata/hashmap.h>
#include <lightdata/ringbuf.h>

#pragma weak lc_allocator_heap
[[gnu::weak]] lc_result_ptr lc_heap_allocate(size_t size);
[[gnu::weak]] void lc_heap_free(void *ptr);
[[gnu::weak]] void lc_heap_check_block(const void *ptr, size_t size);

static const uint8_t map_key[16] = {
    0x00, 0x01, 0x02, 0x03, 0x04, 0x05, 0x06, 0x07, 0x08, 0x09, 0x0a, 0x0b, 0x0c, 0x0d, 0x0e, 0x0f,
};

/* The program links no heap.o: each of its functions is 0 here. */
static void test_no_heap_is_linked(void) {
    TEST_ASSERT(lc_allocator_heap == NULL);
    TEST_ASSERT(lc_heap_allocate == NULL);
    TEST_ASSERT(lc_heap_free == NULL);
    TEST_ASSERT(lc_heap_check_block == NULL);
}

static void test_array_over_pages(void) {
    ld_array arr = ld_array_create_with(sizeof(uint64_t), lc_allocator_pages(), LD_LIMITS_NONE);
    for (int round = 0; round < 2; round++) {
        for (uint64_t i = 0; i < 5000; i++) TEST_REQUIRE_PTR_OK(ld_array_push(&arr, &i));
        ld_array_check(&arr);
        TEST_ASSERT_EQ(ld_array_count(&arr), (size_t)5000);
        for (uint64_t i = 0; i < 5000; i++) TEST_ASSERT_EQ(*(uint64_t *)ld_array_get(&arr, i), i);
        uint64_t front = 77;
        TEST_REQUIRE_PTR_OK(ld_array_insert(&arr, 0, &front));
        TEST_ASSERT_EQ(*(uint64_t *)ld_array_get(&arr, 0), (uint64_t)77);
        TEST_ASSERT_OK(ld_array_remove(&arr, 0));
        TEST_ASSERT_OK(ld_array_reserve(&arr, 20000));
        TEST_ASSERT_EQ(*(uint64_t *)ld_array_get(&arr, 4999), (uint64_t)4999);
        ld_array_destroy(&arr);
        ld_array_check(&arr);
        TEST_ASSERT_EQ(arr.allocator.kind, (uint32_t)LC_ALLOCATOR_PAGES);   /* kept through destroy */
    }
}

/* n keys "k000000" on, each with the value n + 1, then each found. */
static void map_life(ld_hashmap *map) {
    char key[16];
    for (int round = 0; round < 2; round++) {
        for (uintptr_t i = 0; i < 300; i++) {
            lc_format fmt = lc_format_start(key, sizeof key);
            lc_format_add_text(&fmt, "k");
            lc_format_add_unsigned_padded(&fmt, i, 6, '0');
            lc_format_finish(&fmt);
            TEST_REQUIRE_OK(ld_hashmap_set(map, key, (void *)(i + 1)));
        }
        ld_hashmap_check(map);
        TEST_ASSERT_EQ(ld_hashmap_count(map), (size_t)300);
        void *value;
        TEST_ASSERT(ld_hashmap_find(map, "k000123", &value));
        TEST_ASSERT(value == (void *)124);
        TEST_ASSERT(ld_hashmap_remove(map, "k000123", NULL));
        ld_hashmap_clear(map, NULL);
        ld_hashmap_check(map);
        TEST_REQUIRE_OK(ld_hashmap_set(map, "again", NULL));
        ld_hashmap_destroy(map);
        ld_hashmap_check(map);
    }
}

static void test_hashmap_over_pages(void) {
    ld_hashmap keyed = ld_hashmap_create_keyed_with(map_key, lc_allocator_pages(), LD_LIMITS_NONE);
    map_life(&keyed);
    ld_hashmap map = ld_hashmap_create_with(lc_allocator_pages(), LD_LIMITS_NONE);
    map_life(&map);
    TEST_ASSERT_EQ(map.allocator.kind, (uint32_t)LC_ALLOCATOR_PAGES);   /* kept through destroy */
}

/* The words of a text, borrowed, in a map reserved for them: one table of
 * pages, and nothing else allocated, through a reserve, inserts that find
 * or add, removals and a clear. And copied keys, NULs among them. */
static void test_bytemap_over_pages(void) {
    static const char text[] = "let a = b in let b = a in a b c a\0b";
    ld_bytemap names = ld_bytemap_create_keyed_with(map_key, lc_allocator_pages(), LD_LIMITS_NONE, LD_KEYS_BORROWED);
    TEST_REQUIRE_OK(ld_bytemap_reserve(&names, 20));
    const ld_bytemap_entry *table = names.entries;
    size_t words = 0, start = 0;
    for (size_t i = 0; i <= sizeof text - 1; i++) {
        if (i < sizeof text - 1 && text[i] != ' ') continue;
        if (i > start) {
            bool added;
            lc_result_ptr place = ld_bytemap_insert(&names, text + start, i - start, &added);
            TEST_REQUIRE_PTR_OK(place);
            *(uintptr_t *)place.value += 1;   /* how many times each word comes */
            words++;
        }
        start = i + 1;
    }
    TEST_ASSERT_EQ(words, (size_t)14);
    TEST_ASSERT_EQ(ld_bytemap_count(&names), (size_t)7);   /* let a = b in c a\0b */
    void *seen;
    TEST_ASSERT(ld_bytemap_find(&names, "a", 1, &seen));
    TEST_ASSERT_EQ((uintptr_t)seen, (uintptr_t)3);
    TEST_ASSERT(ld_bytemap_find(&names, "a\0b", 3, &seen));
    TEST_ASSERT_EQ((uintptr_t)seen, (uintptr_t)1);
    TEST_ASSERT(names.entries == table);
    TEST_ASSERT_EQ(names.key_bytes, (size_t)0);
    ld_bytemap_check(&names);
    TEST_ASSERT(ld_bytemap_remove(&names, "in", 2, NULL));
    ld_bytemap_clear(&names, NULL);
    ld_bytemap_destroy(&names);
    TEST_ASSERT_EQ(names.allocator.kind, (uint32_t)LC_ALLOCATOR_PAGES);

    ld_bytemap copied = ld_bytemap_create_with(lc_allocator_pages(), LD_LIMITS_NONE, LD_KEYS_COPIED);
    for (uint32_t i = 0; i < 300; i++) {
        uint8_t key[4] = { (uint8_t)i, 0, (uint8_t)(i >> 8), 0 };
        TEST_REQUIRE_OK(ld_bytemap_set(&copied, key, sizeof key, (void *)(uintptr_t)(i + 1)));
    }
    ld_bytemap_check(&copied);
    TEST_ASSERT_EQ(ld_bytemap_count(&copied), (size_t)300);
    TEST_ASSERT_EQ(copied.key_bytes, (size_t)300 * 5);
    ld_bytemap_destroy(&copied);
}

static void test_ringbuf_over_pages(void) {
    ld_ringbuf ring;
    for (int round = 0; round < 2; round++) {
        TEST_REQUIRE_OK(ld_ringbuf_init_with(&ring, sizeof(uint32_t), 1000, lc_allocator_pages(), LD_LIMITS_NONE));
        TEST_ASSERT_EQ(ring.capacity, (size_t)1024);
        for (uint32_t i = 0; i < 1024; i++) TEST_REQUIRE_OK(ld_ringbuf_push(&ring, &i));
        TEST_ASSERT(ld_ringbuf_is_full(&ring));
        ld_ringbuf_check(&ring);
        for (uint32_t i = 0; i < 1024; i++) {
            uint32_t out = 0;
            TEST_REQUIRE(ld_ringbuf_pop(&ring, &out));
            TEST_ASSERT_EQ(out, i);
        }
        ld_ringbuf_destroy(&ring);
        ld_ringbuf_check(&ring);
    }
}

/* The byte buffer over pages: each block a whole number of pages, and
 * each use of a growing buffer of pages written by hand. */
static void test_bytes_over_pages(void) {
    ld_bytes b = ld_bytes_create_with(lc_allocator_pages(), LD_LIMITS_NONE);
    char name[32];
    for (int round = 0; round < 2; round++) {
        /* Names, each with its NUL, written in place: the bytes in a row,
         * through growths of whole pages. */
        size_t total = 0;
        for (uintptr_t i = 0; i < 3000; i++) {
            lc_format fmt = lc_format_start(name, sizeof name);
            lc_format_add_text(&fmt, "dir/file");
            lc_format_add_unsigned(&fmt, i);
            size_t length = lc_format_finish(&fmt);
            lc_result_ptr room = ld_bytes_reserve(&b, length + 1, NULL);
            TEST_REQUIRE_PTR_OK(room);
            lc_bytes_copy(room.value, name, length + 1);
            ld_bytes_commit(&b, length + 1);
            total += length + 1;
            TEST_REQUIRE_EQ(b.capacity % LC_PAGE_SIZE, (size_t)0);
        }
        ld_bytes_check(&b);
        TEST_ASSERT_EQ(ld_bytes_count(&b), total);
        const char *names = (const char *)ld_bytes_data(&b);
        TEST_ASSERT_EQ(lc_string_length(names), (size_t)9);            /* "dir/file0" */
        TEST_ASSERT_EQ(lc_string_length(names + 10), (size_t)9);       /* "dir/file1" */
        ld_bytes_clear(&b);                                             /* reset, the pages kept */
        TEST_ASSERT_NOT_NULL(b.data);

        /* A record whose size is known once it is written: room for the
         * most it may take, then a commit of what it took. */
        size_t room = 0;
        lc_result_ptr record = ld_bytes_reserve(&b, 512, &room);
        TEST_REQUIRE_PTR_OK(record);
        TEST_ASSERT(room >= 512);
        lc_format fmt = lc_format_start(record.value, room);
        lc_format_add_text(&fmt, "30 path=a/long/name/of/a/file\n");
        size_t written = lc_format_finish(&fmt);
        ld_bytes_commit(&b, written);
        TEST_ASSERT_EQ(ld_bytes_count(&b), written);
        TEST_ASSERT_EQ(ld_bytes_text(&b)[0], '3');
        ld_bytes_clear(&b);

        /* A body of a size given ahead, read straight in, with its NUL
         * after it for the parser that reads it as text. */
        size_t size = 3 * LC_PAGE_SIZE + 100;
        lc_result_ptr body = ld_bytes_reserve(&b, size, NULL);
        TEST_REQUIRE_PTR_OK(body);
        lc_bytes_fill(body.value, 'x', size);   /* the read */
        ld_bytes_commit(&b, size);
        TEST_ASSERT_EQ(lc_string_length(ld_bytes_text(&b)), size);
        TEST_ASSERT_EQ(b.capacity % LC_PAGE_SIZE, (size_t)0);
        TEST_ASSERT_OK(ld_bytes_consume(&b, size - 10));
        TEST_ASSERT_OK(ld_bytes_shrink(&b));
        TEST_ASSERT_EQ(b.capacity, (size_t)LC_PAGE_SIZE);
        ld_bytes_check(&b);
        ld_bytes_destroy(&b);
        ld_bytes_check(&b);
        TEST_ASSERT_EQ(b.allocator.kind, (uint32_t)LC_ALLOCATOR_PAGES);   /* kept through destroy */
    }
}

int main(int argc, char **argv, char **envp) {
    (void)envp;
    test_init(argc, argv);

    TEST_RUN(test_no_heap_is_linked);
    TEST_RUN(test_array_over_pages);
    TEST_RUN(test_hashmap_over_pages);
    TEST_RUN(test_bytemap_over_pages);
    TEST_RUN(test_ringbuf_over_pages);
    TEST_RUN(test_bytes_over_pages);

    return test_main();
}
