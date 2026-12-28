/*
 * heap_shim.c — the two functions of lightc's heap.o that lightc's
 * tests/fuzz/shim.c does not give, for the hosted lane (see "The hosted
 * lane" in configure).
 *
 * The lane compiles lightc's src/allocator.c, through which each
 * container allocates, and the shim makes lightc's heap glibc's malloc,
 * calloc, realloc and free. allocator.c also calls lc_heap_check_block
 * before it frees or reallocates a block of the heap, to check the size
 * it is given, and a program makes an allocator of the heap with
 * lc_allocator_heap: both are in lightc's heap.o, which the lane does not
 * build, and allocator.c, which reaches the heap through weak references,
 * would stop the program at the first use of a heap allocator without
 * them. Here lc_heap_check_block asks the sanitizer's allocator, which
 * serves malloc under ASan and under ThreadSanitizer, for the size of the
 * block it gave: the size malloc was asked for, which the shim asks it as
 * lightc's heap is asked. So a free or a reallocate whose size is not the
 * block's fails the target, as lightc's heap traps on it.
 */
#include <sanitizer/allocator_interface.h>
#include <stdio.h>
#include <stdlib.h>

#include <lightc/allocator.h>

lc_allocator lc_allocator_heap(void) {
    return (lc_allocator){ .kind = LC_ALLOCATOR_HEAP, .context = NULL };
}

/* Declared by no header of lightc's, as in heap.o. */
void lc_heap_check_block(const void *ptr, size_t size);

void lc_heap_check_block(const void *ptr, size_t size) {
    if (size == 0) size = 1;   /* as lightc's heap takes a size of 0 */
    if (__sanitizer_get_ownership(ptr) == 0) {
        fprintf(stderr, "lc_heap_check_block: %p is no block of the heap\n", ptr);
        abort();
    }
    size_t held = __sanitizer_get_allocated_size(ptr);
    if (held != size) {
        fprintf(stderr, "lc_heap_check_block: the block at %p is %zu bytes, and was freed or resized as %zu\n",
                ptr, held, size);
        abort();
    }
}
