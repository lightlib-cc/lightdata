/*
 * over_pages.c — lightc's lc_allocator_heap, wrapped so that it gives the
 * allocator of pages, for test_containers_pages, test_bytes_pages,
 * test_bytemap_pages and test_check_pages: tests/test_containers.c,
 * tests/test_bytes.c, tests/test_bytemap.c and tests/test_check.c linked
 * again with
 * -Wl,--wrap=lc_allocator_heap and this object (configure, "The
 * containers over each of lightc's allocators").
 *
 * The plain make functions, ld_array_create, ld_hashmap_create,
 * ld_hashmap_create_keyed, ld_bytemap_create, ld_bytemap_create_keyed,
 * ld_ringbuf_init and ld_bytes_create, are their _with twins of
 * lc_allocator_heap() (src/plain.c). With the wrap, the allocator each
 * container of the suites keeps is that of pages, and every block a
 * container allocates, frees or reallocates is a mapping of its own:
 * each suite runs again with every container over pages, the other
 * allocator of lightc's that frees.
 */
#include <lightc/allocator.h>

lc_allocator __wrap_lc_allocator_heap(void);

lc_allocator __wrap_lc_allocator_heap(void) {
    return lc_allocator_pages();
}
