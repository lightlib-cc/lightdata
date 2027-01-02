/*
 * plain.c — the make functions that use lightc's heap: ld_array_create,
 * ld_hashmap_create, ld_hashmap_create_keyed, ld_bytemap_create,
 * ld_bytemap_create_keyed, ld_ringbuf_init and ld_bytes_create.
 *
 * Each is its _with twin of src/containers.c, src/bytemap.c or
 * src/bytes.c, given lc_allocator_heap() and no limits, LD_LIMITS_NONE.
 * They are in an object of their own because lc_allocator_heap is in
 * lightc's heap.o: a program that calls one of them links the heap, and
 * one that makes every container with an allocator of pages, an arena or
 * a buffer links no heap.o, as lightc's allocator reaches the heap only
 * through weak references. In containers.o they would link the heap into
 * every program that uses a container.
 *
 * The byte map's two look at their flags first, as their _with twins do,
 * so that flags they do not know stop the program naming the function the
 * program called.
 */

#include <lightc/allocator.h>
#include <lightdata/array.h>
#include <lightdata/hashmap.h>
#include <lightdata/ringbuf.h>
#include <lightdata/bytes.h>
#include <lightdata/bytemap.h>

#include "internal.h"

#define PLAIN_FLAGS_UNKNOWN "flags it does not know: LD_KEYS_BORROWED is its only flag"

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

ld_bytemap ld_bytemap_create(unsigned flags) {
    if (!ld_bytemap_flags_known(flags)) ld_trap("ld_bytemap_create", PLAIN_FLAGS_UNKNOWN);
    return ld_bytemap_create_with(lc_allocator_heap(), LD_LIMITS_NONE, flags);
}

ld_bytemap ld_bytemap_create_keyed(const uint8_t key[16], unsigned flags) {
    if (!ld_bytemap_flags_known(flags)) ld_trap("ld_bytemap_create_keyed", PLAIN_FLAGS_UNKNOWN);
    return ld_bytemap_create_keyed_with(key, lc_allocator_heap(), LD_LIMITS_NONE, flags);
}
