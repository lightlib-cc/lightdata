#ifndef LIGHTDATA_LIMITS_H
#define LIGHTDATA_LIMITS_H

#include <stddef.h>
#include <stdint.h>
#include <lightdata/version.h>

/*
 * Limits: how much a container may hold.
 *
 * A container that input can grow takes two limits: max_count, the most
 * elements, or entries, it holds at once, and max_bytes, the most bytes it
 * holds from its allocator at once, its buffer, its table and its copies
 * of keys, as its header's "Memory" says. The array, the hash map and the
 * ring buffer take them, from their make functions of _with, and the
 * array and the map from their set_limits too, which may lower or raise
 * them later. The list takes none: it holds no memory of an allocator's,
 * and each node it links is memory the program has already taken
 * (<lightdata/list.h>).
 *
 *   ld_limits limits = { .max_count = 10000, .max_bytes = 1 << 20 };
 *   ld_hashmap map = ld_hashmap_create_with(lc_allocator_heap(), limits);
 *   lc_result r = ld_hashmap_set(&map, key, value);
 *   if (r.error == LC_ERR_NOSPC) { ... }   // past a limit: map as it was
 *
 * A call that would take a container past either limit, a push, an
 * insert, an append, a reserve or a set of a new key, is refused with
 * LC_ERR_NOSPC, before it allocates anything, and leaves the container as
 * it was, as a refusal of its allocator does: README.md's "Misuse" makes
 * going past a limit an error, as input brings it about. What makes a
 * container smaller, a removal, a clear or a shrink, is never refused by a
 * limit, nor is anything that leaves it holding no more than before, as a
 * new value for a key a map holds, or a map's rekey. A limit bounds what
 * the container holds between its calls: while a call moves a buffer or a
 * table to a new one, the allocator holds the old one and the new at
 * once, as each header's "Memory" says.
 *
 * max_bytes counts the bytes a container asks its allocator for, as it
 * asks for them, not what the allocator spends to give them: a block of
 * lightc's heap has a header of its own and its size class's rounding,
 * and a block of pages takes whole pages. Nor does it count the
 * container's own struct, which is the program's memory.
 *
 * No limit is LD_NO_LIMIT, by name, and a limit of 0 is an error, never
 * "no limit": set_limits and ld_ringbuf_init_with refuse it with
 * LC_ERR_INVAL, and an array or a map made with one, by a make function
 * that cannot fail, refuses with LC_ERR_INVAL each call that would grow
 * it, as it does an element size of 0, until set_limits gives it limits.
 * A field left 0, as by an initializer that names only the other, is a
 * mistake of the program: read as no limit, it would leave a container
 * with none at all; read as a limit of 0, a container that refuses
 * everything as if full. LD_LIMITS_NONE limits nothing, as the make
 * functions without _with do.
 *
 * Arithmetic on a limit does not wrap: a count or a size that would go
 * past SIZE_MAX is past every limit but LD_NO_LIMIT, and with LD_NO_LIMIT
 * the call says LC_ERR_NOMEM, as before, as no memory holds it. A call
 * that would pass a limit with a size that does not fit in a size_t says
 * LC_ERR_NOMEM too.
 */

/* The two limits of a container, each from 1, or LD_NO_LIMIT for none. */
typedef struct {
    size_t max_count;   /* the most elements, or entries, the container holds at once */
    size_t max_bytes;   /* the most bytes it holds from its allocator at once */
} ld_limits;

/* No limit, as a max_count or a max_bytes: SIZE_MAX, which no container
 * can hold, in elements or in bytes. */
#define LD_NO_LIMIT SIZE_MAX

/* Limits that limit nothing: each LD_NO_LIMIT. */
#define LD_LIMITS_NONE ((ld_limits){ .max_count = LD_NO_LIMIT, .max_bytes = LD_NO_LIMIT })

#endif
