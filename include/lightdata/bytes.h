#ifndef LIGHTDATA_BYTES_H
#define LIGHTDATA_BYTES_H

#include <lightc/allocator.h>
#include <lightc/types.h>
#include <lightdata/limits.h>
#include <lightdata/version.h>

/*
 * Byte buffer — a growable run of bytes, for input, output and text: bytes
 * are added at the back, by a copy or by a read straight into the buffer,
 * and taken from the front, without moving the rest each time.
 *
 *   ld_bytes in = ld_bytes_create_with(lc_allocator_heap(),
 *                                      (ld_limits){ .max_count = 1 << 16, .max_bytes = 1 << 17 });
 *   size_t room;
 *   lc_result_ptr r = ld_bytes_reserve(&in, 4096, &room);   // room for a read
 *   if (lc_ptr_is_err(r)) { ... }        // LC_ERR_NOSPC past a limit, or LC_ERR_NOMEM
 *   lc_sysret got = lc_kernel_read_bytes(fd, r.value, room);
 *   ld_bytes_commit(&in, got > 0 ? (size_t)got : 0);   // what the read filled, no more
 *   ... parse ld_bytes_data(&in), ld_bytes_count(&in) bytes ...
 *   if (lc_is_err(ld_bytes_consume(&in, parsed))) { ... }   // the front, in O(1)
 *   ld_bytes_destroy(&in);
 *
 * The bytes. The buffer holds count bytes, its readable bytes, from the
 * first one not yet consumed: ld_bytes_data gives them, and ld_bytes_count
 * says how many. They are exactly the bytes that append copied in and
 * commit counted, in that order, less those consume took from the front.
 * No other byte is ever readable: not the room a reserve gave and no
 * commit counted, not a byte consumed, not one cleared. After the last
 * readable byte the buffer keeps a NUL, a byte of 0, which is not counted,
 * so that ld_bytes_text gives the readable bytes as a C string, and a
 * parser that stops at a NUL stops there; but for the time between a
 * reserve and its commit, when that byte is the program's to write.
 *
 * Reserve, then commit. ld_bytes_reserve makes room for at least n bytes
 * after the readable ones, in one run, and gives the program the first
 * byte of it, and in *room how many it may write, n or more: a read from a
 * file or a socket goes there, with no copy between. ld_bytes_commit(n)
 * then makes the first n bytes of that room readable, n being what the
 * read filled. A commit of more than the room is a mistake of the program,
 * which would make bytes readable that nothing wrote: it stops the
 * program, before anything changes. The room is not zeroed: it holds
 * whatever the allocator gave or the buffer held before, as bytes
 * consumed, cleared or moved, and none of it is readable until a commit
 * counts it, so a program that commits only what its read returned never
 * reads it. A reserve is ended by its commit, and by any other call that
 * changes the buffer: append, another reserve, consume or clear of any
 * bytes, shrink, set_limits, destroy. A commit after that may count only
 * 0 bytes, and more stops the program.
 *
 * Consume. ld_bytes_consume takes n bytes from the front in O(1): it moves
 * no byte, and the buffer keeps the room they were in. When it takes the
 * last readable byte, the buffer starts again at its first byte, which
 * moves nothing either, as no byte is left. The room at the front is
 * given back when a later append or reserve needs room the back has not:
 * the readable bytes then move to the front of the buffer, if the room at
 * the front is at least as large as they are, so that each byte moved is
 * paid for by a byte consumed; else the buffer grows, and the readable
 * bytes alone are copied into the new one. So appends and consumes cost
 * O(1) a byte, over a run of them. When the buffer cannot grow, at
 * max_bytes or as its allocator refuses, the readable bytes move to the
 * front whatever their number, when the block then holds what is asked
 * ("Hostile input", below).
 *
 * Pointers into the buffer. What ld_bytes_data, ld_bytes_text and
 * ld_bytes_reserve give stays where it is, and points to the same bytes,
 * until a call that may move them: append, reserve, shrink and destroy,
 * which may move the readable bytes to the front of the buffer or into a
 * new one, whether or not they do. commit, consume, clear and set_limits
 * move no byte: after a consume of n, the bytes of the span past the n
 * consumed are where they were, and after a commit the room's bytes are
 * where the program wrote them. A pointer to a byte that is no longer
 * readable, consumed or cleared, still points into the buffer, but
 * nothing says what that byte then holds.
 *
 * Memory. The buffer is one block, which comes from the allocator it was
 * made with (<lightc/allocator.h>): lightc's heap for ld_bytes_create,
 * the caller's choice for ld_bytes_create_with, of pages, an arena or a
 * buffer the caller gives. It keeps that allocator until it is made
 * again, through destroy too, and passes the block's size to each
 * reallocate and free of it, as lightc's allocator asks. The block is
 * aligned to 16 bytes, so the readable bytes are too while nothing has
 * been consumed. Its capacity, the block's size in bytes, is 64 at the
 * first growth, and at least twice as large at each, doubled until it
 * holds what is asked: the readable bytes, the n more and the NUL. Over
 * pages it is a whole number of pages, as a block of pages takes whole
 * pages anyway. So it is less than four times the most bytes it has been
 * asked to hold at once, the NUL included, or 64, or one page over pages.
 * A growth of a block whose readable bytes begin at its front, nothing
 * consumed, reallocates it, which an arena or a buffer grows in place
 * when it is the block they gave last; any other, of a block with bytes
 * consumed at its front or with no readable byte, allocates a new block,
 * copies the readable bytes into it and frees the old one, so as not to
 * copy what was consumed. While a growth moves the buffer, the
 * allocator holds the old block and the new at once, and an arena or a
 * buffer keeps the old one until it is reset. When the allocator refuses
 * a growth, as a buffer the caller gives does once it is full, the call
 * still succeeds if the block holds what is asked once the readable bytes
 * move to its front: it moves them there, and fails with LC_ERR_NOMEM
 * only when the block cannot hold it either. The buffer shrinks only
 * when ld_bytes_shrink asks: consume and clear keep it, shrink gives it
 * back down to the readable bytes and their NUL, and destroy frees it.
 *
 * Limits (<lightdata/limits.h>). The buffer holds its limits, max_count
 * and max_bytes, from ld_bytes_create_with or ld_bytes_set_limits, or none,
 * LD_NO_LIMIT, from ld_bytes_create, and keeps them through destroy.
 * max_count is the most readable bytes it holds at once: count, which a
 * reserve's room counts in too, as its commit may make that room
 * readable. max_bytes is the most bytes it holds from its allocator, its
 * block, the capacity: the readable bytes, their NUL, the room consumed at
 * the front and the room at the back. So a buffer holds at most
 * max_bytes - 1 readable bytes, as one byte of its block is the NUL. An
 * append of n, or a reserve of n, that would make count + n more than
 * max_count, or count + n + 1 more than max_bytes, is refused with
 * LC_ERR_NOSPC, before it allocates, and leaves the buffer as it was; a
 * growth stops at max_bytes, and there the buffer gives back the room at
 * its front instead, whatever its size. A commit, a consume, a clear
 * and a shrink are never refused. A buffer whose contents come from
 * outside, as a request from a peer, is made with ld_bytes_create_with
 * and limits.
 *
 * The fields of the struct are the buffer's own: a program reads and
 * writes none of them but through these functions, and ld_bytes_check
 * finds what a stray write into them breaks, as far as it can tell.
 *
 * Hostile input. The buffer has no key, compares nothing and reads no
 * byte but to copy it, so no call takes time that depends on what the
 * bytes hold: each takes the time below, for count readable bytes, n
 * asked and a capacity c, whatever they are. Input decides how many bytes
 * come, and so how far the buffer grows: max_count and max_bytes bound it
 * whatever input asks; with none, as ld_bytes_create makes it, only its
 * allocator and a size that does not fit in a size_t stop it.
 *
 *   count, is_empty,      O(1)
 *   data, text, commit,
 *   consume, clear,
 *   set_limits, check
 *   append of n           O(n), the copy; and when the room at the back
 *                         does not hold n + 1 bytes, a move of the count
 *                         readable bytes to the front, when the room
 *                         consumed there is at least count, or a growth,
 *                         in which the count readable bytes are copied, or
 *                         the allocator copies the block, to a block of
 *                         twice the capacity or more: O(count), and O(1)
 *                         a byte over a run of appends and consumes; or,
 *                         when the buffer cannot grow, a move of the count
 *                         readable bytes to the front: O(count)
 *   reserve of n          O(1), and append's move or growth
 *   shrink                O(1), and a reallocate to count + 1 bytes, or a
 *                         copy of the count readable bytes to a new block
 *                         when bytes were consumed: O(count)
 *   create, destroy       O(1), and destroy's free
 *
 * Two cases are not O(1) a byte, both where the buffer cannot grow: at
 * max_bytes, and when its allocator refuses the growth, as a buffer over
 * a fixed block the caller gives, or an arena, does once it is full. There
 * an append or a reserve that needs the room consumed at the front moves
 * the readable bytes there whatever its size, so a buffer kept within a
 * few bytes of full by a consumer that takes a few bytes at a time and a
 * producer that adds a few moves O(capacity) bytes a call; over a refusing
 * allocator, each such call also asks it for the growth first. A limit on
 * the readable bytes, max_count, of at most half of max_bytes keeps room
 * enough for the move to be paid for by what was consumed; over a fixed
 * block, so does a max_bytes of at most the block, which stops the growth
 * before the allocator is asked, with a max_count of at most half of it,
 * or a block with room to spare for the most the buffer holds.
 *
 * ld_bytes_text gives the readable bytes as a C string, up to the first
 * NUL among them: a program that passes it on as a C string sees no byte
 * after a NUL that input put there, where a program that reads count
 * bytes sees them all. A buffer that holds input checks for a NUL among
 * its bytes before it gives them as text to anything that decides on
 * them, as a path or a name.
 *
 * Misuse, and the answer each function gives it, the same in every build
 * but for what LD_PARANOID adds; README.md's "Misuse" gives the rule. An
 * error is an lc_result's .error; a trap is lc_panic, which names the call
 * and ends the process.
 *
 *   A NULL bytes or src      Undefined: each is declared nonnull, src of
 *                            append even when n is 0.
 *   A commit of more than    commit: a trap, before the buffer changes, as
 *   the room                 it would make readable bytes that nothing
 *                            wrote: more than the room the last reserve
 *                            gave, or more than 0 when no reserve is going
 *                            on, as after a call that ended it. So a
 *                            count from a read that failed, as one taken
 *                            from a negative result, traps rather than
 *                            commits.
 *   Text while a reserve     text: a trap, as the byte after the readable
 *   is going on              ones is then the program's, and may be no
 *                            NUL.
 *   A count past the         consume: LC_ERR_INVAL, when n is more than
 *   readable bytes           the count; the buffer is as it was.
 *   A range whose size       append: LC_ERR_INVAL, when the n bytes at src
 *   wraps, or not readable   would run past the end of the address space,
 *                            or lie in the buffer's block but not all in
 *                            its readable bytes, as bytes consumed, or the
 *                            room of a reserve; none of them is read, and
 *                            the buffer is as it was. Bytes that are all
 *                            readable bytes of the buffer are copied as
 *                            they were when the call began, so
 *                            ld_bytes_append(&b, ld_bytes_data(&b),
 *                            ld_bytes_count(&b)) doubles them.
 *   A size that does not     append and reserve: LC_ERR_NOMEM, when count
 *   fit                      + n + 1 would not fit in a size_t; the
 *                            buffer is as it was. So too when it would
 *                            pass a limit as well.
 *   Past a limit             append and reserve: LC_ERR_NOSPC, when count
 *                            + n would be more than max_count, or count +
 *                            n + 1 more than max_bytes; the buffer is as
 *                            it was, and nothing allocated. set_limits:
 *                            LC_ERR_NOSPC, when the buffer holds more
 *                            readable bytes than the new max_count, or a
 *                            block larger than the new max_bytes, which a
 *                            shrink first may give back; the limits are
 *                            as they were.
 *   A limit of 0             set_limits: LC_ERR_INVAL; the limits are as
 *                            they were. create_with: a buffer that append
 *                            of 1 byte or more and reserve refuse, with
 *                            LC_ERR_INVAL, so it stays empty and
 *                            allocates nothing, until set_limits gives it
 *                            limits.
 *   No memory                append and reserve: LC_ERR_NOMEM, when the
 *                            allocator cannot give the larger block and
 *                            the block the buffer has cannot hold what is
 *                            asked either, with the readable bytes moved
 *                            to its front, which they then are when it
 *                            can, and the call succeeds. shrink:
 *                            LC_ERR_NOMEM, when the allocator cannot give
 *                            the smaller block. On the error the buffer is
 *                            as it was, its block and its reserve too.
 *   An allocator that is     create_with keeps it. The first call that
 *   none of lightc's, as a   allocates or frees through it stops the
 *   zeroed one               program, in lightc, by a trap; check traps
 *                            on it, naming it.
 *   An empty buffer          consume of 0: nothing. data: the NUL, or NULL
 *                            with no block. text: "".
 *   A broken struct, such    check: a trap, which names the invariant
 *   as a count past the      that broke. The other functions do not look
 *   capacity, or a stray     for one: undefined. In a build with
 *   write over the NUL       LD_PARANOID each that may change the buffer
 *                            checks it as it returns, and traps so.
 *   A change during a pass   The buffer has no pass of its own. Pointers
 *                            into it stay as "Pointers into the buffer"
 *                            above says.
 *   Threads                  One thread at a time, or any number that
 *                            only read, with data, text, count, is_empty
 *                            and check. Calls that overlap otherwise are a
 *                            data race: undefined, and not detected.
 *   After destroy            Empty, with no block, as create made it: it
 *                            may be used, and destroyed, again.
 *   Never made               Undefined.
 *
 * Promises, for each function: whether it calls the buffer's allocator,
 * which system calls it may make, whether a signal handler and the child
 * of a raw clone may call it, and which threads may.
 *
 *               Allocator  System calls   Handler, clone   Threads
 *   create      no         none           yes              any
 *   create_with no         none           yes              any
 *   destroy     frees      alloc, P       alloc            one
 *   append      grows      alloc, P       alloc            one
 *   reserve     grows      alloc, P       alloc            one
 *   commit      no         trap, P        yes              one
 *   consume     no         P              yes              one
 *   clear       no         P              yes              one
 *   shrink      shrinks    alloc, P       alloc            one
 *   set_limits  no         P              yes              one
 *   data        no         none           yes              readers
 *   text        no         trap           yes              readers
 *   count       no         none           yes              readers
 *   is_empty    no         none           yes              readers
 *   check       no         trap           yes              readers
 *
 *   frees    lc_allocator_free of the block, when there is one.
 *   grows    when the room at the back does not hold what is asked, the
 *            room consumed at the front is smaller than the readable
 *            bytes or does not make it, and the block is below max_bytes:
 *            lc_allocator_allocate of the first block; then
 *            lc_allocator_reallocate of the block when it has readable
 *            bytes and nothing consumed, which may allocate a new one and
 *            free the old; else lc_allocator_allocate of a new block and,
 *            when it is given, lc_allocator_free of the old. A call whose
 *            growth is refused makes that one call, whether it then
 *            succeeds by the move to the front or fails. Else no call of
 *            the allocator.
 *   shrinks  when the block is larger than the readable bytes and their
 *            NUL need: lc_allocator_free of it, when there are no
 *            readable bytes; else lc_allocator_reallocate of it to their
 *            size when nothing was consumed, which may allocate a new one
 *            and free the old, or lc_allocator_allocate of a new block
 *            and lc_allocator_free of the old. Else no call of the
 *            allocator.
 *   alloc    the allocator's, when the function calls it: the heap's, as
 *            it maps and unmaps memory; mmap and munmap for pages; none
 *            for an arena or a buffer. A signal handler or the child of a
 *            raw clone may call the function only where the allocator's
 *            kind may be used (<lightc/allocator.h>): never with the heap
 *            (<lightc/heap.h>) or pages; with an arena or a buffer that
 *            nothing else uses meanwhile.
 *   trap     lc_panic's, to stop the program on a misuse or a broken
 *            buffer: a write to fd 2 and SIGABRT, which a signal handler
 *            and the child of a raw clone may make.
 *   P        a trap, in a build with LD_PARANOID only, where the function
 *            checks the buffer as it returns. Else none.
 *   one      the one thread that uses the buffer, while no other call on
 *            it goes on.
 *   readers  any number of threads at once, while no function of one
 *            runs on the buffer.
 *
 * A signal handler is one more caller, as a thread is: one that
 * interrupts a call on the same buffer makes a call that overlaps it.
 */

typedef struct {
    uint8_t     *data;          /* the block, of allocator, or NULL */
    size_t       start;         /* the offset of the first readable byte */
    size_t       end;           /* the offset past the last readable byte, where the NUL is */
    size_t       capacity;      /* the block's size in bytes; 0 with none */
    size_t       reserved;      /* the room the last reserve gave, from end, while it goes on; else 0 */
    lc_allocator allocator;     /* where the block comes from: the one the buffer was made with */
    size_t       max_count;     /* the limit on the readable bytes and a reserve's room, or LD_NO_LIMIT */
    size_t       max_bytes;     /* the limit on the block's size in bytes, or LD_NO_LIMIT */
} ld_bytes;

/* An empty buffer, whose block will come from lightc's heap, with no
 * limits: ld_bytes_create_with of lc_allocator_heap() and LD_LIMITS_NONE,
 * so a program that calls it links the heap. It allocates nothing yet,
 * and cannot fail. */
ld_bytes ld_bytes_create(void);

/* An empty buffer, whose block will come from allocator, one of lightc's
 * (<lightc/allocator.h>), which the buffer keeps: an arena or a buffer
 * must outlive it. It holds limits, max_count and max_bytes, each
 * LD_NO_LIMIT for none (Limits, above). It allocates nothing yet, and
 * cannot fail: a limit of 0 gives a buffer that append and reserve refuse
 * with LC_ERR_INVAL, and an allocator that is none of lightc's one whose
 * first allocation traps. */
ld_bytes ld_bytes_create_with(lc_allocator allocator, ld_limits limits);

/* Free the buffer's block, to its allocator, which the buffer keeps with
 * its limits: it is then empty, with no block, as create made it. A NULL
 * bytes is undefined. */
[[gnu::nonnull(1)]]
void ld_bytes_destroy(ld_bytes *bytes);

/*
 * Add a copy of the n bytes at src after the readable bytes, which they
 * then end. It moves the readable bytes to the front of the buffer, or
 * grows it, when the room at the back does not hold n + 1 bytes, as the
 * comment at the top says. src may be readable bytes of the buffer, any of
 * them or all, which are copied as they were when the call began.
 *
 * error = LC_ERR_INVAL when the range does not fit: the n bytes at src
 * would run past the end of the address space, or lie in the buffer's
 * block but not all in its readable bytes; and when a limit is 0;
 * LC_ERR_NOMEM when count + n + 1 does not fit in a size_t, or when the
 * block cannot grow and does not hold count + n + 1 bytes either: a
 * growth the allocator refuses, when the block holds them, moves the
 * readable bytes to its front and succeeds; LC_ERR_NOSPC when count + n
 * is more than max_count, or count + n + 1 more than max_bytes. On an
 * error the buffer is as it was, its reserve too, and no byte at src was
 * read. n of 0 adds nothing,
 * changes nothing, and returns error 0. Otherwise it ends a reserve.
 *
 * It takes time in proportion to n, and to the count when it moves or
 * grows the buffer (Hostile input, above). A NULL bytes or src is
 * undefined, even when n is 0.
 */
[[nodiscard, gnu::nonnull(1, 2)]]
lc_result ld_bytes_append(ld_bytes *bytes, const void *src, size_t n);

/*
 * Make room for at least n bytes after the readable bytes, in one run,
 * for the program to write in place, as a read does: value = the first
 * byte of that room, and *room, when room is not NULL, = how many bytes
 * of it the program may write, n or more: as many as the block holds
 * after the readable bytes and the one the NUL needs, under max_count.
 * It moves the readable bytes to the front, or grows the buffer, when the
 * room at the back does not hold n + 1 bytes, as append does. Nothing
 * becomes readable until ld_bytes_commit counts it; the room is not
 * zeroed. A reserve of 0 gives what room there is, and the first block
 * when there is none. It ends the reserve before it, whose room it gives
 * again, at least as large, when nothing moved.
 *
 * error = LC_ERR_INVAL when a limit is 0; LC_ERR_NOMEM when count + n + 1
 * does not fit in a size_t, or the block cannot grow and does not hold
 * count + n + 1 bytes either, as append says; LC_ERR_NOSPC when
 * count + n is more than max_count, or count + n + 1 more than max_bytes.
 * On an error the buffer is as it was, the reserve before it too.
 *
 * It takes O(1) time, and the move or the growth append would make. A
 * NULL bytes is undefined.
 */
[[nodiscard, gnu::nonnull(1)]]
lc_result_ptr ld_bytes_reserve(ld_bytes *bytes, size_t n, size_t *room);

/*
 * Make the first n bytes of the room the last reserve gave readable,
 * after the readable bytes: what the program wrote there, with no copy.
 * It ends the reserve; the room past the n stays the buffer's, not
 * readable. n may be fewer than the room, and 0, which makes nothing
 * readable.
 *
 * n must be within the room the last reserve gave, and 0 when no reserve
 * is going on, as after a call that ended it: more stops the program,
 * with lc_panic, before the buffer changes, as it would make readable
 * bytes that nothing wrote. It takes O(1) time and makes no system call
 * but lc_panic's. A NULL bytes is undefined.
 */
[[gnu::nonnull(1)]]
void ld_bytes_commit(ld_bytes *bytes, size_t n);

/*
 * Take the first n readable bytes: the readable bytes then begin n bytes
 * later. It moves no byte, and the bytes after the n stay where they
 * were; when it takes the last one, the buffer starts again at the front
 * of its block, with no byte to move. n of 0 changes nothing. Otherwise
 * it ends a reserve.
 *
 * error = LC_ERR_INVAL when n is more than the count; the buffer is then
 * as it was. It takes O(1) time, allocates nothing and makes no system
 * call. A NULL bytes is undefined.
 */
[[nodiscard, gnu::nonnull(1)]]
lc_result ld_bytes_consume(ld_bytes *bytes, size_t n);

/* Take every readable byte, keeping the block, which ld_bytes_shrink gives
 * back: the buffer is then empty, and starts again at the front of its
 * block. It ends a reserve. A NULL bytes is undefined. */
[[gnu::nonnull(1)]]
void ld_bytes_clear(ld_bytes *bytes);

/*
 * Give the block back down to what the readable bytes and their NUL need,
 * count + 1 bytes, a whole number of pages over pages: free it when the
 * buffer is empty, which then has no block, as create made it; else move
 * the readable bytes to the front of a block of that size, by a
 * reallocate of the block when nothing was consumed, or by a copy into a
 * new one; and do nothing when the block is no larger. Pointers into the
 * buffer are then stale. It ends a reserve.
 *
 * error = LC_ERR_NOMEM when the allocator cannot give the smaller block,
 * as the heap may need a new one for it; the buffer is then as it was,
 * its block and its reserve too. It takes O(1) time, and the reallocate's
 * or the copy's, of the count readable bytes. An arena or a buffer, which
 * frees nothing until it is reset, shrinks in place only the block it
 * gave last. A NULL bytes is undefined.
 */
[[nodiscard, gnu::nonnull(1)]]
lc_result ld_bytes_shrink(ld_bytes *bytes);

/*
 * Give the buffer new limits, max_count and max_bytes, each LD_NO_LIMIT for
 * none (Limits, above), lower or higher than those it has. It changes
 * nothing else but to end a reserve: its readable bytes and its block
 * stay.
 *
 * error = LC_ERR_INVAL when either limit is 0; LC_ERR_NOSPC when the
 * buffer holds more readable bytes than max_count, or a block larger than
 * max_bytes, as after a growth and many consumes: ld_bytes_shrink first
 * gives that room back. The limits, and the reserve, are then as they
 * were. It takes O(1) time, allocates nothing and makes no system call. A
 * NULL bytes is undefined.
 */
[[nodiscard, gnu::nonnull(1)]]
lc_result ld_bytes_set_limits(ld_bytes *bytes, ld_limits limits);

/* Get a pointer to the first readable byte, the count of them in a row:
 * the program may read them, and write over them in place. With no
 * readable bytes it points to the NUL, and it is NULL when the buffer has
 * no block, so a copy of the bytes it gives is made only when the count
 * is above 0. A NULL bytes is undefined. */
[[gnu::nonnull(1)]]
uint8_t *ld_bytes_data(const ld_bytes *bytes);

/* Get the readable bytes as a C string: the first of them, with the NUL
 * after the last; "" when the buffer has no block. It ends at the first
 * NUL among them, when input put one there (Hostile input, above). Between
 * a reserve and its commit it stops the program with lc_panic, as the byte
 * after the readable ones is then the program's to write. A NULL bytes is
 * undefined. */
[[gnu::nonnull(1)]]
const char *ld_bytes_text(const ld_bytes *bytes);

/* Get the number of readable bytes. A NULL bytes is undefined. */
[[gnu::nonnull(1)]]
size_t ld_bytes_count(const ld_bytes *bytes);

/* Are there no readable bytes? A NULL bytes is undefined. */
[[gnu::nonnull(1)]]
bool ld_bytes_is_empty(const ld_bytes *bytes);

/*
 * Check the buffer's invariants: return when each holds, and stop the
 * program with lc_panic, naming ld_bytes_check and the invariant that
 * does not, when one does not, as a stray write into the struct or past
 * the readable bytes can make. They are, in the order it checks them:
 *
 *   - Its allocator is one of lightc's: a kind lightc has, with a context
 *     for an arena or a buffer and none for the heap or pages.
 *   - A buffer with no block has a capacity of 0, no readable byte, its
 *     start and end at 0, and no reserve; one with a block has a capacity
 *     above 0.
 *   - The first readable byte is not past the end of them, start <= end,
 *     and the end leaves room in the block for the NUL, end < capacity.
 *   - A reserve's room lies in the block, before its last byte, which the
 *     NUL of a commit of all of it needs.
 *   - The capacity is at most max_bytes, the count at most max_count, and
 *     the count and a reserve's room together at most max_count: the
 *     limits (Limits, above).
 *   - An empty buffer starts at the front of its block, start == 0, as
 *     the consume of its last byte and a clear leave it.
 *   - With a block and no reserve going on, the byte after the readable
 *     bytes is the NUL.
 *
 * It cannot see whether the block is as large as the capacity, as
 * lightc's allocator does not say how large a block is, nor whether the
 * allocator is the one that gave the block, nor anything of the readable
 * bytes, which are the program's.
 *
 * It takes constant time, reads the struct and the one byte of the NUL,
 * allocates nothing, changes nothing and makes no system call but
 * lc_panic's. It may be called whenever ld_bytes_count may: from the one
 * thread that uses the buffer, or from any of the threads that only read
 * it. A build with LD_PARANOID defined calls it as each function that may
 * change the buffer returns, as README.md says. A NULL bytes is
 * undefined.
 */
[[gnu::nonnull(1)]]
void ld_bytes_check(const ld_bytes *bytes);

#endif
