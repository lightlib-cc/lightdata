#ifndef LIGHTDATA_ARRAY_H
#define LIGHTDATA_ARRAY_H

#include <lightc/allocator.h>
#include <lightc/types.h>
#include <lightdata/limits.h>
#include <lightdata/version.h>

/*
 * Dynamic array — contiguous growable buffer.
 * Cache-friendly: elements stored contiguously for sequential access.
 * Geometric growth (2x) for amortized O(1) push.
 *
 *   ld_array arr = ld_array_create(sizeof(int32_t));
 *   int32_t val = 42;
 *   lc_result_ptr pushed = ld_array_push(&arr, &val);
 *   if (lc_ptr_is_err(pushed)) { ... }  // LC_ERR_NOMEM: arr is as it was
 *   int32_t *p = ld_array_get(&arr, 0);  // → 42, the element at pushed.value
 *   ld_array_destroy(&arr);
 *
 * Memory. The array keeps its elements in one buffer, which comes from
 * the allocator it was made with (<lightc/allocator.h>): lightc's heap for
 * ld_array_create, the caller's choice for ld_array_create_with, of pages,
 * an arena or a buffer the caller gives. The array keeps that allocator
 * until it is made again, through destroy too, and passes the buffer's
 * size to each reallocate and free of it, as lightc's allocator asks. The
 * buffer is aligned to 16 bytes, whatever the allocator. An arena or a
 * buffer frees nothing until it is reset, so there each growth that moves
 * the buffer leaves the old one behind: reserve the capacity first, or
 * grow the buffer that was allocated last, which they grow in place.
 *
 * Limits (<lightdata/limits.h>). The array holds its limits, max_count
 * and max_bytes, from ld_array_create_with or ld_array_set_limits, or
 * none, LD_NO_LIMIT, from ld_array_create, and keeps them through
 * destroy. They bound its buffer, which is all it holds from its
 * allocator: the capacity is never above max_count, nor the capacity
 * times the element size, the buffer's size in bytes, above max_bytes; so
 * nor is the count, which is at most the capacity. A growth that doubles
 * the capacity past them stops at them, at the most elements both allow,
 * and a call that needs more than that, a push or an insert onto an
 * array that holds that many, or an append, an insert_range or a reserve
 * of more, is refused with LC_ERR_NOSPC, before it allocates, and leaves
 * the array as it was. A removal, a clear and a shrink are never refused.
 *
 * The element that push and insert copy may be in the array's own buffer:
 * one of its elements, or one in the capacity past them, such as an
 * element just popped or removed, or one that clear left there. They copy
 * the bytes it holds when they are called. So may the n elements that
 * append and insert_range copy, all of them, as ld_array_append(&arr,
 * ld_array_data(&arr), ld_array_count(&arr)) doubles the array. pop's out
 * may be in the buffer too, as an element to overwrite with the last one.
 *
 * The fields of the struct are the array's own: a program reads and writes
 * none of them but through these functions, and ld_array_check finds what
 * a stray write into them breaks, as far as it can tell.
 *
 * Hostile input. The array has no key and compares no elements: no
 * function reads an element's bytes but to copy them whole, so none takes
 * time that depends on what the elements hold, and none has a worst case
 * that their contents bring about. Each takes the time below, for n
 * elements of s bytes and an index i, whatever they hold. An insert or a
 * remove at an index that input chooses may so cost the whole array, each
 * time: n inserts at the front cost O(n^2 s) together.
 *
 *   get, count, is_empty,  O(1)
 *   data, clear, check
 *   pop                    O(s)
 *   push                   O(s), and when the array is full, a growth
 *                          first, in which the allocator may copy the n
 *                          elements to a buffer of twice the capacity:
 *                          O(n s), and O(s) a push over a run of pushes
 *   insert at i            O((n - i) s), as the n - i elements from i on
 *                          move up a slot, about three times as many
 *                          bytes when the element copied lies in the
 *                          buffer across the slots that move; and push's
 *                          growth, when full. At i = 0, the whole array
 *   remove at i            O((n - i) s), as the elements after i move
 *                          down a slot. At i = 0, the whole array
 *   reserve                O(n s) when it grows, as push's growth; O(1)
 *                          when the capacity holds what it asks
 *   append of k            O(k s), and a growth when the capacity does
 *                          not hold n + k, as reserve's: O((n + k) s),
 *                          and O(s) an element over a run of appends
 *   insert_range of k      O((n - i + k) s), as the elements from i on
 *   at i                   move up k slots, and append's growth; about
 *                          three times as many bytes when the k elements
 *                          lie in the array's own buffer
 *   remove_range of k      O((n - i - k) s), as the elements after the
 *   at i                   range move down k slots
 *   swap_remove at i       O(s), as the last element moves into the gap
 *   shrink                 O(1) and a reallocate to n s bytes, in which
 *                          the allocator may copy the n elements: O(n s)
 *   create, destroy        O(1), and destroy's free
 *   set_limits             O(1)
 *
 * The buffer holds the capacity: 8 elements at the first growth, then
 * twice as many at each, and reserve doubles it, from 8 when there is
 * none, until it holds what it asks; so it is at most twice the most
 * elements the array has held or been asked to hold, or 8. While a
 * growth moves the buffer, the allocator holds the old one and the new at
 * once, and an arena or a buffer keeps the old one until it is reset. The
 * buffer shrinks only when ld_array_shrink asks: pop, remove, the rest of
 * the removals and clear keep it, shrink gives it back down to the count,
 * and destroy frees it. What stops its growth is its limits, max_count
 * and max_bytes (Limits, above), which bound the buffer, and so the count,
 * whatever input asks: a program whose input adds elements makes the
 * array with ld_array_create_with and limits. With none, as
 * ld_array_create makes it, only its allocator and a size in bytes that
 * does not fit in a size_t stop it.
 *
 * Misuse, and the answer each function gives it, the same in every build
 * but for what LD_PARANOID adds; README.md's "Misuse" gives the rule. An
 * error is an lc_result's .error; a trap is lc_panic, which names the call
 * and ends the process.
 *
 *   A NULL arr, element,     Undefined: each is declared nonnull, the
 *   elements or out          elements of append and insert_range even
 *                            when n is 0.
 *   An index out of range    get: NULL. insert and insert_range, past the
 *                            count, remove and swap_remove, at the count
 *                            or past it, and remove_range, of a range
 *                            that does not end at or before the count:
 *                            LC_ERR_INVAL; the array is as it was.
 *   A range whose size       append and insert_range: LC_ERR_INVAL, when
 *   wraps                    n times the element size does not fit in a
 *                            size_t, or the bytes at elements run past
 *                            the end of the address space, or lie partly
 *                            in the array's buffer and partly out of it;
 *                            none of them is read, and the array is as it
 *                            was.
 *   An element size of 0     create: an array that push, insert, reserve,
 *                            append and insert_range refuse, with
 *                            LC_ERR_INVAL, so it stays empty and allocates
 *                            nothing.
 *   A size that does not     push, insert, reserve, append and
 *   fit                      insert_range: LC_ERR_NOMEM, when the
 *                            buffer's size in bytes, or count + n, would
 *                            not fit in a size_t; the array is as it was.
 *                            So too when it would pass a limit as well.
 *   Past a limit             push, insert, reserve, append and
 *                            insert_range: LC_ERR_NOSPC, when the array
 *                            would hold more elements than max_count, or
 *                            a buffer of more bytes than max_bytes allows,
 *                            however its growth is cut down to them; the
 *                            array is as it was, and nothing allocated.
 *                            set_limits: LC_ERR_NOSPC, when the buffer
 *                            has room for more than the new limits allow,
 *                            which a shrink first may give back; the
 *                            limits are as they were.
 *   A limit of 0             set_limits: LC_ERR_INVAL; the limits are as
 *                            they were. create_with: an array that push,
 *                            insert, reserve, append and insert_range
 *                            refuse, with LC_ERR_INVAL, whenever they
 *                            would grow it, so it stays empty and
 *                            allocates nothing, until set_limits gives it
 *                            limits.
 *   No memory                push, insert, reserve, append, insert_range
 *                            and shrink: LC_ERR_NOMEM, when the allocator
 *                            cannot give the buffer, or the smaller one;
 *                            the array is as it was, its buffer too.
 *   An allocator that is     create_with keeps it. The first call that
 *   none of lightc's, as a   allocates or frees through it stops the
 *   zeroed one               program, in lightc, by a trap;
 *                            check traps on it, naming it.
 *   A full array             None: it grows, or fails as above.
 *   An empty array           pop: false.
 *   A broken struct, such    check: a trap, which names the invariant
 *   as a count above the     that broke. The other functions do not
 *   capacity, or a buffer    look for one: undefined. In a build with
 *   past a limit
 *                            LD_PARANOID each that may change the array
 *                            checks it as it returns, and traps so.
 *   A change during a pass   The array has no pass of its own.
 *   Threads                  One thread at a time, or any number that
 *                            only read, with get, count, is_empty, data
 *                            and check. Calls that overlap otherwise are a
 *                            data race: undefined, and not detected.
 *   After destroy            Empty, with no buffer, as create made it: it
 *                            may be used, and destroyed, again.
 *   Never made               Undefined.
 *
 * Promises, for each function: whether it calls the array's allocator,
 * which system calls it may make, whether a signal handler and the child
 * of a raw clone may call it, and which threads may.
 *
 *               Allocator  System calls   Handler, clone   Threads
 *   create      no         none           yes              any
 *   create_with no         none           yes              any
 *   destroy     frees      alloc, P       alloc            one
 *   push        grows      alloc, P       alloc            one
 *   pop         no         P              yes              one
 *   get         no         none           yes              readers
 *   count       no         none           yes              readers
 *   is_empty    no         none           yes              readers
 *   clear       no         P              yes              one
 *   reserve     grows      alloc, P       alloc            one
 *   insert      grows      alloc, P       alloc            one
 *   remove      no         P              yes              one
 *   data        no         none           yes              readers
 *   append      grows      alloc, P       alloc            one
 *   insert_     grows      alloc, P       alloc            one
 *   range
 *   remove_     no         P              yes              one
 *   range
 *   swap_       no         P              yes              one
 *   remove
 *   shrink      shrinks    alloc, P       alloc            one
 *   set_limits  no         P              yes              one
 *   check       no         trap           yes              readers
 *
 *   frees    lc_allocator_free of the buffer, when there is one.
 *   grows    when the array is full, or when reserve, append or
 *            insert_range asks for more than the capacity:
 *            lc_allocator_reallocate of the buffer, which may allocate a
 *            new one and free the old, or allocates the first. Else no
 *            call of the allocator.
 *   shrinks  when the count is below the capacity: lc_allocator_free of
 *            the buffer, when the count is 0, or else
 *            lc_allocator_reallocate of it to the count's size, which may
 *            allocate a new one and free the old. Else no call of the
 *            allocator.
 *   alloc    the allocator's, when the function calls it: the heap's, as
 *            it maps and unmaps memory; mmap and munmap for pages; none
 *            for an arena or a buffer. A signal handler or the child of a
 *            raw clone may call the function only where the allocator's
 *            kind may be used (<lightc/allocator.h>): never with the heap
 *            (<lightc/heap.h>) or pages; with an arena or a buffer that
 *            nothing else uses meanwhile.
 *   trap     lc_panic's, to stop the program when the array is broken: a
 *            write to fd 2 and SIGABRT, which a signal handler and the
 *            child of a raw clone may make.
 *   P        a trap, in a build with LD_PARANOID only, where the function
 *            checks the array as it returns. Else none.
 *   one      the one thread that uses the array, while no other call on
 *            it goes on.
 *   readers  any number of threads at once, while no function of one
 *            runs on the array.
 *
 * A signal handler is one more caller, as a thread is: one that
 * interrupts a call on the same array makes a call that overlaps it.
 */

typedef struct {
    uint8_t     *data;          /* the buffer, of allocator, or NULL */
    size_t       element_size;  /* size of each element */
    size_t       count;         /* number of elements */
    size_t       capacity;      /* allocated capacity (elements) */
    lc_allocator allocator;     /* where the buffer comes from: the one the array was made with */
    size_t       max_count;     /* the limit on the capacity, and so on the count, or LD_NO_LIMIT */
    size_t       max_bytes;     /* the limit on the buffer's size in bytes, or LD_NO_LIMIT */
} ld_array;

/* An empty array of elements of `element_size` bytes, whose buffer will
 * come from lightc's heap, with no limits: ld_array_create_with of
 * lc_allocator_heap() and LD_LIMITS_NONE, so a program that calls it
 * links the heap. It allocates nothing yet, and cannot fail: an
 * element_size of 0 gives an array that push, insert and reserve refuse
 * with LC_ERR_INVAL. */
ld_array ld_array_create(size_t element_size);

/* An empty array of elements of `element_size` bytes, whose buffer will
 * come from allocator, one of lightc's (<lightc/allocator.h>), which the
 * array keeps: an arena or a buffer must outlive the array. It holds
 * limits, max_count and max_bytes, each LD_NO_LIMIT for none (Limits,
 * above). It allocates nothing yet, and cannot fail: an element_size of 0,
 * or a limit of 0, gives an array that push, insert and reserve refuse
 * with LC_ERR_INVAL, and an allocator that is none of lightc's one whose
 * first allocation traps. */
ld_array ld_array_create_with(size_t element_size, lc_allocator allocator, ld_limits limits);

/* Free the array's buffer, to its allocator, which the array keeps: it is
 * then empty, as create made it. A NULL arr is undefined. */
[[gnu::nonnull(1)]]
void ld_array_destroy(ld_array *arr);

/* Add a copy of the element at `element` to the end. value = pointer to
 * the new element. error = LC_ERR_INVAL when the element size is 0, or a
 * limit is 0 and the array is full; LC_ERR_NOSPC when it holds as many
 * elements as its limits allow; or LC_ERR_NOMEM when the buffer cannot
 * grow; the array is then as it was. element may be in the array's own
 * buffer, as the comment at the top says. A NULL arr or element is
 * undefined. */
[[nodiscard, gnu::nonnull(1, 2)]]
lc_result_ptr ld_array_push(ld_array *arr, const void *element);

/* Remove the last element and copy it to out. Returns false, and leaves
 * out as it was, if the array is empty. out may be in the array's own
 * buffer. A NULL arr or out is undefined. */
[[gnu::nonnull(1, 2)]]
bool ld_array_pop(ld_array *arr, void *out);

/* Get a pointer to the element at index, or NULL when index is out of
 * range, not below the count. A NULL arr is undefined. */
[[gnu::nonnull(1)]]
void *ld_array_get(const ld_array *arr, size_t index);

/* Get number of elements. A NULL arr is undefined. */
[[gnu::nonnull(1)]]
size_t ld_array_count(const ld_array *arr);

/* Is the array empty? A NULL arr is undefined. */
[[gnu::nonnull(1)]]
bool ld_array_is_empty(const ld_array *arr);

/* Remove all elements (keeps allocated memory, which ld_array_shrink
 * gives back). A NULL arr is undefined. */
[[gnu::nonnull(1)]]
void ld_array_clear(ld_array *arr);

/* Ensure capacity for at least `min_capacity` elements: when that is
 * more than the capacity, grow the buffer, doubling the capacity until it
 * holds min_capacity, or up to the most the limits allow. error =
 * LC_ERR_INVAL when the element size is 0, whatever min_capacity is, or a
 * limit is 0 and it would grow; LC_ERR_NOSPC when min_capacity is more
 * than max_count, or than max_bytes holds; or LC_ERR_NOMEM when the
 * buffer cannot grow to it; the array is then as it was. A NULL arr is
 * undefined. */
[[nodiscard, gnu::nonnull(1)]]
lc_result ld_array_reserve(ld_array *arr, size_t min_capacity);

/* Insert a copy of the element at `element` at index, shifting those
 * from index on right. value = pointer to the inserted element. error =
 * LC_ERR_INVAL when index is past the count or the element size is 0, or
 * as for push; LC_ERR_NOSPC or LC_ERR_NOMEM as for push; the array is
 * then as it was.
 * element may be in the array's own buffer, as the comment at the top
 * says. It takes time in proportion to the bytes of the elements from
 * index on, which it moves, the whole array at index 0, and a growth's
 * when the array is full (Hostile input, above). A NULL arr or element is
 * undefined. */
[[nodiscard, gnu::nonnull(1, 3)]]
lc_result_ptr ld_array_insert(ld_array *arr, size_t index, const void *element);

/* Remove the element at index, shifting those after it left. error =
 * LC_ERR_INVAL when index is out of range, not below the count; the array
 * is then as it was. It takes time in proportion to the bytes of the
 * elements after index, which it moves, the whole array at index 0. A
 * NULL arr is undefined. */
[[nodiscard, gnu::nonnull(1)]]
lc_result ld_array_remove(ld_array *arr, size_t index);

/* Get pointer to underlying data. A NULL arr is undefined. */
[[gnu::nonnull(1)]]
void *ld_array_data(const ld_array *arr);

/*
 * Add copies of the n elements at `elements`, n * element_size bytes, to
 * the end, in their order: one growth at most, to hold count + n, where n
 * pushes might make several. The elements may be the array's own, any of
 * them or all, or lie in its capacity past the count, as the comment at
 * the top says: each is copied as it was when the call began.
 *
 * error = LC_ERR_INVAL when the element size is 0, or when the range does
 * not fit: n * element_size does not fit in a size_t, the bytes at
 * elements would run past the end of the address space, or they lie
 * partly in the array's buffer and partly out of it, as no object does;
 * and when a limit is 0 and the call would grow the array; LC_ERR_NOMEM
 * when count + n does not fit in a size_t, or the buffer cannot grow to
 * it; LC_ERR_NOSPC when count + n is more than the limits allow. On an
 * error the array is as it was, and no byte at elements was read. n of 0
 * adds nothing, and returns error 0.
 *
 * It takes time in proportion to n * element_size, and a growth's when
 * the capacity does not hold count + n (Hostile input, above). A NULL arr
 * or elements is undefined, even when n is 0.
 */
[[nodiscard, gnu::nonnull(1, 2)]]
lc_result ld_array_append(ld_array *arr, const void *elements, size_t n);

/*
 * Insert copies of the n elements at `elements` at index, in their order,
 * shifting those from index on right by n. The elements may be the
 * array's own, as for ld_array_append: each is copied as it was when the
 * call began, even those the shift moves.
 *
 * error = LC_ERR_INVAL when index is past the count, or as for
 * ld_array_append; LC_ERR_NOMEM and LC_ERR_NOSPC as for ld_array_append.
 * On an error the array is as it was. n of 0 inserts nothing, and returns error 0 at any
 * index up to the count.
 *
 * It takes time in proportion to the bytes of the n elements and of those
 * from index on, which it moves, the whole array at index 0, and a
 * growth's when the capacity does not hold count + n; about three times
 * as many bytes are moved when the elements lie in the array's own
 * buffer. A NULL arr or elements is undefined, even when n is 0.
 */
[[nodiscard, gnu::nonnull(1, 3)]]
lc_result ld_array_insert_range(ld_array *arr, size_t index, const void *elements, size_t n);

/*
 * Remove the n elements from index on, shifting those after them left by
 * n. error = LC_ERR_INVAL when the range does not end at or before the
 * count: index past the count, or n more than the elements from index on,
 * which it finds with no sum that could wrap; the array is then as it
 * was. n of 0 removes nothing, and returns error 0 at any index up to the
 * count. The buffer stays. It takes time in proportion to the bytes of the
 * elements after the range, which it moves. A NULL arr is undefined.
 */
[[nodiscard, gnu::nonnull(1)]]
lc_result ld_array_remove_range(ld_array *arr, size_t index, size_t n);

/*
 * Remove the element at index by moving the last element into its slot,
 * in O(element_size), whatever the index: the order of the elements is
 * not kept, where ld_array_remove keeps it at the cost of moving every
 * element after index. error = LC_ERR_INVAL when index is out of range,
 * not below the count; the array is then as it was. The buffer stays. A
 * NULL arr is undefined.
 */
[[nodiscard, gnu::nonnull(1)]]
lc_result ld_array_swap_remove(ld_array *arr, size_t index);

/*
 * Give the buffer back down to the count: free it when the array is
 * empty, which then has no buffer, as create made it; reallocate it to
 * count * element_size bytes, through the array's allocator, when the
 * count is below the capacity; and do nothing when they are equal. The
 * capacity is then the count, so the next push grows the buffer again.
 * Pointers into the buffer, from get, push or data, are then stale.
 *
 * error = LC_ERR_NOMEM when the allocator cannot give the smaller buffer,
 * as the heap may need a new block for it; the array is then as it was,
 * its buffer too. It takes O(1) time, and the reallocate's, which may copy
 * the elements. Pages unmap the buffer's tail. An arena or a buffer, which
 * frees nothing until it is reset, shrinks in place only the block it gave
 * last, and copies any other to a new block, which takes more of its
 * memory, not less: there shrink only the array allocated last. A NULL arr
 * is undefined.
 */
[[nodiscard, gnu::nonnull(1)]]
lc_result ld_array_shrink(ld_array *arr);

/*
 * Give the array new limits, max_count and max_bytes, each LD_NO_LIMIT for
 * none (Limits, above), lower or higher than those it has. The array
 * changes nothing else: its elements, its buffer and its capacity stay.
 *
 * error = LC_ERR_INVAL when either limit is 0; LC_ERR_NOSPC when its
 * buffer has room for more than they allow, a capacity above max_count or
 * a size in bytes above max_bytes, as after many removals: ld_array_shrink
 * first gives that room back. The limits are then as they were. It takes
 * O(1) time, allocates nothing and makes no system call. A NULL arr is
 * undefined.
 */
[[nodiscard, gnu::nonnull(1)]]
lc_result ld_array_set_limits(ld_array *arr, ld_limits limits);

/*
 * Check the array's invariants: return when each holds, and stop the
 * program with lc_panic, naming ld_array_check and the invariant that does
 * not, when one does not, as a stray write into the struct can make. They
 * are, in the order it checks them:
 *
 *   - Its allocator is one of lightc's: a kind lightc has, with a context
 *     for an arena or a buffer and none for the heap or pages.
 *   - An array with no buffer has a capacity of 0; one with a buffer has
 *     a capacity above 0, and an element size above 0, as push, insert
 *     and reserve give no buffer to elements of size 0.
 *   - The capacity times the element size, the buffer's size in bytes,
 *     fits in a size_t.
 *   - The capacity is at most max_count, and the buffer's size in bytes
 *     at most max_bytes: the limits (Limits, above).
 *   - The count is at most the capacity.
 *
 * It cannot see whether the buffer is as large as that product, as
 * lightc's allocator does not say how large a block is, nor whether the
 * allocator is the one that gave the buffer, nor anything of the
 * elements, which are the caller's bytes.
 *
 * It takes constant time, reads only the struct, allocates nothing,
 * changes nothing and makes no system call but lc_panic's. It may be
 * called whenever ld_array_count may: from the one thread that uses the
 * array, or from any of the threads that only read it. A build with
 * LD_PARANOID defined calls it as each function that may change the array
 * returns, as README.md says. A NULL arr is undefined.
 */
[[gnu::nonnull(1)]]
void ld_array_check(const ld_array *arr);

#endif
