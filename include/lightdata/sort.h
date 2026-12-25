#ifndef LIGHTDATA_SORT_H
#define LIGHTDATA_SORT_H

#include <lightc/types.h>
#include <lightdata/version.h>

/*
 * Sorting in place.
 *
 * ld_sort puts an array of elements of one size, any size, in the order
 * that a comparison of the caller's gives. It is a heapsort: it makes at
 * most 2 n log2 n + 2 n comparisons for n elements, whatever their order,
 * moves elements only by swapping them where they lie, allocates nothing,
 * uses no recursion, and makes no system call. It keeps no state, so a
 * signal handler and the child of a raw clone may call it, as may two
 * threads at once on two arrays, whenever the comparison may be called
 * there; and it cannot fail, so it returns nothing.
 *
 * Hostile input. The bound holds for every input: no order of the
 * elements, and no compare, however it answers, makes ld_sort call compare
 * more than 2 n log2 n + 2 n times, or swap more than n log2 n + 2 n
 * pairs of elements, so an order chosen to defeat a quicksort costs it no
 * more than any other. It uses a fixed amount of stack, whatever n is,
 * and no heap. It has no key, and needs none, and no limit, as it takes
 * no memory but the array's. It is not constant-time: which elements it
 * compares and swaps depends on compare's answers, so its time, and the
 * addresses it touches, tell something of the elements' order, as
 * compare's own time may tell of their bytes, lc_bytes_compare's among
 * them, which stops at the first byte that differs. A program that sorts
 * secrets where an attacker can time it gives the attacker their order.
 *
 * Misuse, and the answer ld_sort gives it, the same in every build;
 * README.md's "Misuse" gives the rule. As ld_sort makes no system call,
 * its trap is __builtin_trap(): it ends the process at once, by SIGILL on
 * x86_64 and SIGTRAP on aarch64, before ld_sort reads or writes anything,
 * and prints nothing.
 *
 *   A NULL compare             Undefined: compare is declared nonnull.
 *   A NULL base                Allowed when there is nothing to order:
 *                              count 0 or 1, or size 0. Else a trap.
 *   A count and a size whose   A trap: they describe no array in memory.
 *   product does not fit in a
 *   size_t
 *   A compare of no one order  The bound on its calls holds, and the
 *                              array holds the same elements, in an order
 *                              that is not defined.
 *   A change during the sort   Undefined: compare writing to the array,
 *                              or another thread changing it.
 *   Threads                    Any, on an array of its own: ld_sort keeps
 *                              no state. Two calls that overlap on one
 *                              array are a data race: undefined, and not
 *                              detected.
 *
 * It allocates nothing, keeps nothing and takes no index, so no memory, a
 * full container, an index out of range, a broken link and a container
 * used after destroy do not arise.
 *
 * Promises: whether it calls lightc's heap, which system calls it may
 * make, whether a signal handler and the child of a raw clone may call
 * it, and which threads may.
 *
 *              Heap   System calls   Handler, clone    Threads
 *   ld_sort    no     none           yes, as compare   any, on an array
 *                                                      of its own
 *
 *   none       none in any build: its trap is __builtin_trap(), which
 *              makes none (Misuse, above).
 *   as compare when compare may be called there too.
 */

/*
 * Compare two elements for ld_sort: return a negative number when a goes
 * before b, a positive one when a goes after b, and 0 when either order
 * will do.
 *
 * context is the one given to ld_sort, passed through untouched, for what
 * the comparison needs: the text that elements holding offsets point into,
 * a direction, or a count of calls. a and b point to two elements of size
 * bytes, which the comparison must only read.
 *
 * The answers must be of one order, a strict weak ordering: no element
 * goes before itself, a before b means b after a, a before b and b
 * before c means a before c, and elements that compare equal to one
 * another compare the same way with every other. lc_string_compare and
 * lc_bytes_compare of <lightc/string.h> give such answers, and only the
 * sign of the result counts.
 */
typedef int32_t (*ld_sort_compare)(const void *a, const void *b, void *context);

/*
 * Sort the count elements of size bytes at base in place, into the order
 * that compare gives.
 *
 * It is a heapsort, bottom-up: compare is called at most 2 n log2 n + 2 n
 * times for count n, whatever the order of the elements, and about
 * n log2 n times for most, with context as its third argument.
 *
 * It is not stable: elements that compare equal may come out in another
 * order than the one they had. For a stable order, make no two elements
 * equal: give each its index in the array before the sort, or sort an
 * array of indexes, and have compare return the order of the indexes
 * when the keys are equal.
 *
 * Elements are moved only by swapping their bytes, eight bytes at a time
 * and then one at a time for the rest, so size may be any number, and
 * ld_sort needs no alignment of base, though compare may: an element of
 * 24 bytes is three swaps of eight, one of 4096 bytes 512. Nothing is
 * allocated, and no element is copied out of the array.
 *
 * With count 0 or 1, or size 0, there is nothing to order: ld_sort reads
 * and writes nothing and does not call compare, and base may then be
 * NULL. Otherwise base points to count * size bytes that it reads and
 * writes. That product is the size of the array, which must fit in a
 * size_t, as it does for any array in memory: when it does not, or when
 * base is NULL, the call is the caller's error, and ld_sort stops the
 * program with __builtin_trap(), reading and writing nothing and calling
 * compare never (Misuse, above). It computes no product that could
 * overflow.
 *
 * With a compare whose answers are of no one order, ld_sort still makes
 * no more calls than the bound above, reads and writes only the array,
 * and leaves it holding the same elements, in an order that is not
 * defined. compare must not be NULL: a NULL compare is undefined.
 */
[[gnu::nonnull(4)]]
void ld_sort(void *base, size_t count, size_t size, ld_sort_compare compare, void *context);

#endif /* LIGHTDATA_SORT_H */
