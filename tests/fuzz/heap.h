/*
 * heap.h — lightc's heap as the model targets see it: each call counted,
 * and refused when the model says, through the linker's --wrap.
 *
 * A target that includes it is linked with
 *
 *   -Wl,--wrap=lc_heap_allocate -Wl,--wrap=lc_heap_allocate_zeroed
 *   -Wl,--wrap=lc_heap_reallocate -Wl,--wrap=lc_heap_free
 *
 * on its hosted_target line in configure, so that the library's calls of
 * the four come to the __wrap_ functions below, which pass them on to the
 * shim's, lightc's tests/fuzz/shim.c, which makes them glibc's malloc,
 * calloc, realloc and free, under ASan. The shim never fails but as
 * glibc does, so the heap's "no memory" comes from here. It refuses an
 * allocation, as lightc's heap does when it has no memory, with
 * LC_ERR_NOMEM and the block it was asked to grow as it was:
 *
 *   - of more than HEAP_BUDGET bytes, which a target may define before it
 *     includes this, so that no size the fuzzing makes reaches ASan's
 *     allocator, which stops the process above its own limit, and so that
 *     a model knows from the size alone whether the heap gives it;
 *   - the first one after heap_fail_next(), once: the model arms it, and
 *     sees whether the call it makes spends it; or the one after the
 *     first skip of them, with heap_fail_after(skip).
 *
 * An allocation is a call of lc_heap_allocate, lc_heap_allocate_zeroed,
 * or lc_heap_reallocate to a size above 0; a reallocation to 0 bytes is a
 * free, in lightc's rules, and is never refused. The counts in `heap` are
 * of the calls since heap_count_from(), each with what it was asked, so
 * that a model checks what each header's Promises say of each call:
 * whether it calls the heap, and with what.
 */
#ifndef LIGHTDATA_FUZZ_HEAP_H
#define LIGHTDATA_FUZZ_HEAP_H

#include <stdbool.h>
#include <stddef.h>

#include <lightc/heap.h>

#ifndef HEAP_BUDGET
#define HEAP_BUDGET ((size_t)64 * 1024)
#endif

lc_result_ptr __real_lc_heap_allocate(size_t size);
lc_result_ptr __real_lc_heap_allocate_zeroed(size_t size);
lc_result_ptr __real_lc_heap_reallocate(void *ptr, size_t new_size);
void          __real_lc_heap_free(void *ptr);
lc_result_ptr __wrap_lc_heap_allocate(size_t size);
lc_result_ptr __wrap_lc_heap_allocate_zeroed(size_t size);
lc_result_ptr __wrap_lc_heap_reallocate(void *ptr, size_t new_size);
void          __wrap_lc_heap_free(void *ptr);

static struct {
    size_t allocates;      /* lc_heap_allocate and lc_heap_allocate_zeroed */
    size_t reallocates;
    size_t frees;          /* lc_heap_free, and lc_heap_reallocate to 0 bytes */
    size_t refused;        /* allocations refused */
    size_t last_size;      /* what the last allocation asked for */
    void  *last_block;     /* the block the last reallocate or free was given */
    bool   fail_armed;     /* refuse the next allocation, once fail_skip are let through */
    size_t fail_skip;      /* the allocations to let through before the one refused */
} heap;

/* Count the heap's calls from here. */
static inline void heap_count_from(void) {
    heap.allocates = heap.reallocates = heap.frees = heap.refused = 0;
    heap.last_size = 0;
    heap.last_block = NULL;
}

/* The heap's calls since heap_count_from(). */
static inline size_t heap_calls(void) {
    return heap.allocates + heap.reallocates + heap.frees;
}

/* Refuse the next allocation. */
static inline void heap_fail_next(void) {
    heap.fail_armed = true;
    heap.fail_skip = 0;
}

/* Refuse the allocation after the next skip of them. */
static inline void heap_fail_after(size_t skip) {
    heap.fail_armed = true;
    heap.fail_skip = skip;
}

/* Whether an allocation of size bytes is refused, spending the armed
 * failure if it is that one. */
static inline bool heap_refuses(size_t size) {
    heap.last_size = size;
    if (heap.fail_armed && heap.fail_skip > 0) {
        heap.fail_skip--;
    } else if (heap.fail_armed) {
        heap.fail_armed = false;
        heap.refused++;
        return true;
    }
    if (size > HEAP_BUDGET) {
        heap.refused++;
        return true;
    }
    return false;
}

lc_result_ptr __wrap_lc_heap_allocate(size_t size) {
    heap.allocates++;
    if (heap_refuses(size)) return lc_err_ptr(LC_ERR_NOMEM);
    return __real_lc_heap_allocate(size);
}

lc_result_ptr __wrap_lc_heap_allocate_zeroed(size_t size) {
    heap.allocates++;
    if (heap_refuses(size)) return lc_err_ptr(LC_ERR_NOMEM);
    return __real_lc_heap_allocate_zeroed(size);
}

lc_result_ptr __wrap_lc_heap_reallocate(void *ptr, size_t new_size) {
    heap.last_block = ptr;
    if (new_size == 0) {
        heap.frees++;
        return __real_lc_heap_reallocate(ptr, 0);
    }
    heap.reallocates++;
    if (heap_refuses(new_size)) return lc_err_ptr(LC_ERR_NOMEM);
    return __real_lc_heap_reallocate(ptr, new_size);
}

void __wrap_lc_heap_free(void *ptr) {
    heap.frees++;
    heap.last_block = ptr;
    __real_lc_heap_free(ptr);
}

#endif /* LIGHTDATA_FUZZ_HEAP_H */
