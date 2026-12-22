/*
 * test_allocator.h — the test allocator: lightc's heap, wrapped with the
 * linker's --wrap, so that a test sees each block a container allocates
 * and can have any allocation fail.
 *
 * A program that includes it, in one source, is linked with
 *
 *   -Wl,--wrap=lc_heap_allocate -Wl,--wrap=lc_heap_allocate_zeroed
 *   -Wl,--wrap=lc_heap_reallocate -Wl,--wrap=lc_heap_free
 *   -Wl,--wrap=lc_heap_check_block
 *
 * (configure's TEST_ALLOCATOR_WRAP), so that the calls lightc's allocator
 * makes of the heap, which it makes by those public names, come to the
 * __wrap_ functions below. A container made with the plain make
 * functions, or with lc_allocator_heap(), allocates through them. They
 * pass each call on to lightc's heap, so each block is a real block of
 * the heap, whose header lc_heap_check_block reads; and they keep a
 * record of their own:
 *
 *   - Each live block, with the size it was allocated or last reallocated
 *     with, so that a test knows how many blocks a container holds, and
 *     sees that it leaks none once destroyed.
 *   - Each free and reallocate checked against that record: lightc's
 *     allocator calls lc_heap_check_block with the size the container
 *     gave, before each, and here that size must be the block's, and the
 *     block a live one. A difference is counted in `mismatches`, and the
 *     real lc_heap_check_block then traps, as it does on such a size.
 *   - Every allocation counted, an allocation being a call of
 *     lc_heap_allocate or lc_heap_allocate_zeroed, or lc_heap_reallocate
 *     of a block to another size, and the nth since test_allocator_reset
 *     refused when fail_at is n: it fails as the heap with no memory does,
 *     with LC_ERR_NOMEM, and a block it was asked to resize stays as it
 *     was. So a test that runs a sequence once to count its allocations
 *     can run it again with each one failing in turn.
 *
 * It needs nothing of lightc's but the heap's public functions and
 * lc_heap_check_block, which heap.o defines and no header declares.
 * Blocks that lightc's own code allocates count as the containers' do:
 * the containers make all the heap calls in the tests that use it.
 */
#ifndef LIGHTDATA_TEST_ALLOCATOR_H
#define LIGHTDATA_TEST_ALLOCATOR_H

#include <lightc/heap.h>
#include <stdbool.h>
#include <stddef.h>

/* The most blocks live at once that it records; past it, a test fails
 * through `overflowed`. */
#ifndef TEST_ALLOCATOR_BLOCKS
#define TEST_ALLOCATOR_BLOCKS 8192
#endif

lc_result_ptr __real_lc_heap_allocate(size_t size);
lc_result_ptr __real_lc_heap_allocate_zeroed(size_t size);
lc_result_ptr __real_lc_heap_reallocate(void *ptr, size_t new_size);
void          __real_lc_heap_free(void *ptr);
void          __real_lc_heap_check_block(const void *ptr, size_t size);
lc_result_ptr __wrap_lc_heap_allocate(size_t size);
lc_result_ptr __wrap_lc_heap_allocate_zeroed(size_t size);
lc_result_ptr __wrap_lc_heap_reallocate(void *ptr, size_t new_size);
void          __wrap_lc_heap_free(void *ptr);
void          __wrap_lc_heap_check_block(const void *ptr, size_t size);

static struct {
    size_t allocations;  /* allocations since test_allocator_reset, the refused among them */
    size_t fail_at;      /* refuse the allocation of this number, from 1; 0: none */
    size_t refused;      /* allocations refused */
    size_t live;         /* blocks allocated and not freed */
    size_t frees;        /* blocks freed since test_allocator_reset */
    size_t mismatches;   /* frees and reallocates of a block not live, or with another size */
    bool   overflowed;   /* more live blocks than TEST_ALLOCATOR_BLOCKS */
} test_allocator;

/* The live blocks, at the first `test_allocator.live` places. */
static struct {
    void  *block;
    size_t size;
} test_allocator_blocks[TEST_ALLOCATOR_BLOCKS];

/* Count from here: no allocation counted or refused, none to refuse. The
 * record of live blocks stays, as they are still live. */
static inline void test_allocator_reset(size_t fail_at) {
    test_allocator.allocations = 0;
    test_allocator.fail_at = fail_at;
    test_allocator.refused = 0;
    test_allocator.frees = 0;
}

/* The place of block among the live ones, or test_allocator.live. */
static inline size_t test_allocator_find(const void *block) {
    size_t i = 0;
    while (i < test_allocator.live && test_allocator_blocks[i].block != block) i++;
    return i;
}

static inline void test_allocator_record(void *block, size_t size) {
    if (test_allocator.live == TEST_ALLOCATOR_BLOCKS) {
        test_allocator.overflowed = true;
        return;
    }
    test_allocator_blocks[test_allocator.live].block = block;
    test_allocator_blocks[test_allocator.live].size = size;
    test_allocator.live++;
}

static inline void test_allocator_forget(size_t at) {
    test_allocator.live--;
    test_allocator_blocks[at] = test_allocator_blocks[test_allocator.live];
}

/* Whether the next allocation is refused, counting it. */
static inline bool test_allocator_refuses(void) {
    test_allocator.allocations++;
    if (test_allocator.allocations == test_allocator.fail_at) {
        test_allocator.refused++;
        return true;
    }
    return false;
}

/* The size the record holds for block, or 0 when it is not live. */
static inline size_t test_allocator_size_of(const void *block) {
    size_t at = test_allocator_find(block);
    return at < test_allocator.live ? test_allocator_blocks[at].size : 0;
}

lc_result_ptr __wrap_lc_heap_allocate(size_t size) {
    if (test_allocator_refuses()) return lc_err_ptr(LC_ERR_NOMEM);
    lc_result_ptr block = __real_lc_heap_allocate(size);
    if (!lc_ptr_is_err(block) && block.value != NULL) test_allocator_record(block.value, size);
    return block;
}

lc_result_ptr __wrap_lc_heap_allocate_zeroed(size_t size) {
    if (test_allocator_refuses()) return lc_err_ptr(LC_ERR_NOMEM);
    lc_result_ptr block = __real_lc_heap_allocate_zeroed(size);
    if (!lc_ptr_is_err(block) && block.value != NULL) test_allocator_record(block.value, size);
    return block;
}

lc_result_ptr __wrap_lc_heap_reallocate(void *ptr, size_t new_size) {
    if (ptr == NULL) return __wrap_lc_heap_allocate(new_size);
    size_t at = test_allocator_find(ptr);
    if (at == test_allocator.live) test_allocator.mismatches++;
    if (new_size == 0) {   /* lightc's heap takes it as a free */
        if (at < test_allocator.live) test_allocator_forget(at);
        test_allocator.frees++;
        return __real_lc_heap_reallocate(ptr, 0);
    }
    if (test_allocator_refuses()) return lc_err_ptr(LC_ERR_NOMEM);
    lc_result_ptr block = __real_lc_heap_reallocate(ptr, new_size);
    if (!lc_ptr_is_err(block) && at < test_allocator.live) {
        test_allocator_blocks[at].block = block.value;
        test_allocator_blocks[at].size = new_size;
    }
    return block;
}

void __wrap_lc_heap_free(void *ptr) {
    if (ptr == NULL) return;
    size_t at = test_allocator_find(ptr);
    if (at == test_allocator.live) test_allocator.mismatches++;
    else test_allocator_forget(at);
    test_allocator.frees++;
    __real_lc_heap_free(ptr);
}

void __wrap_lc_heap_check_block(const void *ptr, size_t size) {
    if (size == 0) size = 1;   /* as lightc's heap takes a size of 0 */
    if (test_allocator_size_of(ptr) != size) test_allocator.mismatches++;
    __real_lc_heap_check_block(ptr, size);
}

#endif /* LIGHTDATA_TEST_ALLOCATOR_H */
