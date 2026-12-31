/*
 * plain.c — the make functions that use lightc's heap: ld_array_create,
 * ld_hashmap_create, ld_hashmap_create_keyed, ld_ringbuf_init and
 * ld_bytes_create.
 *
 * Each is its _with twin of src/containers.c, given lc_allocator_heap()
 * and no limits, LD_LIMITS_NONE.
 * They are in an object of their own because lc_allocator_heap is in
 * lightc's heap.o: a program that calls one of them links the heap, and
 * one that makes every container with an allocator of pages, an arena or
 * a buffer links no heap.o, as lightc's allocator reaches the heap only
 * through weak references. In containers.o they would link the heap into
 * every program that uses a container.
 */

#include <lightc/allocator.h>
#include <lightdata/array.h>
#include <lightdata/hashmap.h>
#include <lightdata/ringbuf.h>
#include <lightdata/bytes.h>

ld_array ld_array_create(size_t element_size) {
    return ld_array_create_with(element_size, lc_allocator_heap(), LD_LIMITS_NONE);
}

ld_hashmap ld_hashmap_create(void) {
    return ld_hashmap_create_with(lc_allocator_heap(), LD_LIMITS_NONE);
}

ld_hashmap ld_hashmap_create_keyed(const uint8_t key[16]) {
    return ld_hashmap_create_keyed_with(key, lc_allocator_heap(), LD_LIMITS_NONE);
}

lc_result ld_ringbuf_init(ld_ringbuf *ring, size_t element_size, size_t min_capacity) {
    return ld_ringbuf_init_with(ring, element_size, min_capacity, lc_allocator_heap(), LD_LIMITS_NONE);
}

ld_bytes ld_bytes_create(void) {
    return ld_bytes_create_with(lc_allocator_heap(), LD_LIMITS_NONE);
}
