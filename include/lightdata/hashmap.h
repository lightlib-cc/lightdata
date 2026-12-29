#ifndef LIGHTDATA_HASHMAP_H
#define LIGHTDATA_HASHMAP_H

#include <lightc/allocator.h>
#include <lightc/types.h>
#include <lightdata/limits.h>
#include <lightdata/version.h>

/*
 * Hash map — open addressing with Robin Hood hashing.
 * Cache-friendly: entries stored in a flat array (no pointer chasing).
 * Keys are strings (null-terminated). Values are void* (user-managed).
 *
 *   ld_hashmap map = ld_hashmap_create();
 *   if (lc_is_err(ld_hashmap_set(&map, "name", "lightc"))) { ... }
 *                                       // LC_ERR_NOMEM, or getrandom's
 *   void *val;
 *   if (ld_hashmap_find(&map, "name", &val)) { ... }  // val → "lightc"
 *   ld_hashmap_destroy(&map);
 *
 * A key the map holds keeps its entry: ld_hashmap_set of it replaces the
 * value in place, so it copies nothing, allocates nothing, grows nothing
 * and cannot fail. Only a key the map does not hold is copied, and only it
 * may grow the table. A value may be NULL: ld_hashmap_find and
 * ld_hashmap_remove say whether the map held the key apart from the
 * value, so a key held with a NULL value is never taken for one the map
 * does not hold; ld_hashmap_contains says whether it holds a key, without
 * its value.
 *
 * Memory. The map's table and its copies of the keys come from the
 * allocator it was made with (<lightc/allocator.h>): lightc's heap for
 * ld_hashmap_create and ld_hashmap_create_keyed, the caller's choice for
 * their _with twins, of pages, an arena or a buffer the caller gives. The
 * map keeps that allocator until it is made again, through destroy too,
 * and passes each block's size to its free, as lightc's allocator asks.
 * Each key's copy is a block of its own: over pages, a mapping of a page
 * at least, so pages suit a map of few keys. An arena or a buffer frees
 * nothing until it is reset, so there each growth and each rekey leaves
 * the old table behind, and each removal its key's copy.
 *
 * Limits (<lightdata/limits.h>). The map holds its limits, max_count and
 * max_bytes, from the make functions of _with or ld_hashmap_set_limits, or
 * none, LD_NO_LIMIT, from the others, and keeps them through destroy.
 * max_count bounds its entries, and max_bytes what it holds from its
 * allocator: its table, c slots of 32 bytes, and its copies of the keys,
 * each a key's length and its NUL. A set of a key the map does not hold
 * that would take it past either, with the copy of its key and the larger
 * table it would grow to, when it grows, is refused with LC_ERR_NOSPC,
 * before it allocates, and leaves the map as it was. A set of a key it
 * holds, a removal, a clear, a shrink and a rekey, none of which leaves
 * the map holding more, are never refused. As the table doubles, from 16
 * slots, and holds at most 3/4 of them, max_bytes bounds the entries by
 * the largest table that fits beside the keys' copies: a map of max_bytes
 * of 1 MiB grows to 16,384 slots, 512 KiB, which hold 12,288 entries while
 * their keys' copies fit in the other 512 KiB, and no further, as a table
 * of 1 MiB leaves no room for a key's copy.
 *
 * Hostile input. Each map hashes its keys with SipHash-1-3 under a 16-byte
 * key of its own: one from the kernel's random pool, which a map of
 * ld_hashmap_create takes at its first set that allocates a table, or the
 * caller's, given to ld_hashmap_create_keyed. To whoever does not know
 * that key, the slot each string lands in looks random, whatever strings
 * they choose. So, while the key is secret, a probe reads, and a set or
 * a remove moves, a small number of slots on average, which depends on
 * the map's load, at most 3/4, and not on the keys it is given; and two
 * maps place the same keys differently, so copying one map into another by
 * iterating it costs what inserting its keys in random order does. One
 * who knows the key can choose keys that make an operation cost more, up
 * to the bounds of "The probe bound, and the shift bound", below, until
 * the map takes a new key; and up to the whole table in a map of the
 * caller's key, which it never replaces. For a table of c slots, and a
 * key of L bytes:
 *
 *   find, contains, and    O(L), to hash the key, and the slots of its
 *   set of a key the map   probe. A probe compares a slot's 64-bit hash
 *   holds                  and length with the key's before it compares
 *                          any of its bytes.
 *   set of a new key       That, O(L) to copy the key, and a walk of the
 *                          slots from its own to the next empty one,
 *                          along which it moves entries on a slot, as
 *                          Robin Hood places them: at most 1,152 of them,
 *                          but in the one set that passes the shift
 *                          bound, below, and in a table whose rekey is
 *                          spent. In a map of more than 1,152 entries, a
 *                          walk back from its home slot over the entries
 *                          past their own, of at most 1,152 slots. When
 *                          one more entry would fill more than 3/4 of the
 *                          slots, a growth first, to 2c slots: O(c), as
 *                          every entry moves, with no key hashed again.
 *                          At the probe bound or the shift bound, a
 *                          rekey: O(c), and every key's bytes hashed
 *                          again.
 *   remove                 A probe, the free of the key's copy, and the
 *                          entries after its slot, up to an empty one or
 *                          one in its home slot, which each move back a
 *                          slot: at most 1,152 of them but in a table
 *                          whose rekey is spent.
 *   iterate, remove_if,    O(c), as each reads every slot, and the
 *   clear                  caller's function for each entry; remove_if
 *                          and clear free the copy of each key removed.
 *   next                   The slots from the one after the entry it gave
 *                          last to the next entry: O(c) over a whole pass,
 *                          as iterate's, and O(c) for one call at most.
 *                          The first call also finds the table's first
 *                          empty slot, O(c) at most.
 *   shrink                 O(c) to place every entry in the smaller table
 *                          of c' slots, with no key hashed again, and to
 *                          walk it for the bounds, O(c'). When the new
 *                          table passes a bound, a rekey: O(c'), and every
 *                          key's bytes hashed again.
 *   stop                   O(1).
 *   check                  O(c), and every key's bytes, hashed again.
 *   destroy                O(c), and the free of each key's copy.
 *   create, create_keyed,  O(1).
 *   count, set_limits
 *
 * The probe bound, and the shift bound. Should the key become known to
 * whoever chooses the keys, as through the time the map's operations
 * take, that one could pile keys up in a few slots, or lay them out one
 * to a slot along a long run, each in its home slot or near it. So the
 * map holds two bounds. The probe bound: no entry more than 2 log2(c) + 64
 * slots past its home slot. The shift bound: no stretch of more than
 * 1,152 entries, a stretch being entries in consecutive slots, each past
 * its home slot. When a set of a new key passes either, which keys placed
 * at random do with a chance below 2^-50 a set (src/containers.c gives
 * the reasons), the map takes its key as known: a map of
 * ld_hashmap_create takes a new one from the kernel's random pool, wipes
 * the old, and places every entry anew in a table of c slots; one of
 * ld_hashmap_create_keyed, whose key is its caller's, only notes it. Each
 * table does so once at most, for either bound, from the growth that made
 * it to the next, so that no keys can make the map rehash again and
 * again. A rekey that cannot have its table or its key is skipped, and
 * spends the table's turn all the same; the set succeeds either way.
 *
 * While no entry lies past the probe bound, a probe reads at most the
 * bound and 2 more slots. While no stretch passes the shift bound, a
 * remove moves at most 1,152 entries, as it moves back those of one
 * stretch, and a set of a new key moves on at most as many, into one. So
 * one who knows the map's key can make a probe read up to the probe bound,
 * some 100 slots in a table of 2^20, and a set or a remove move up to
 * 1,152 entries, where keys placed at random make each a few; then the
 * one set that passes a bound costs up to the table, as its rekey does,
 * and the map has a key that one does not know. Should the new key become
 * known too, the table has had its rekey, and an operation may cost up to
 * the whole table until a growth makes a table with a rekey of its own;
 * in a map of ld_hashmap_create_keyed, so may each one, as it never takes
 * a new key.
 *
 * Memory, and limits. The table is c slots of 32 bytes, c a power of two
 * of at least 16, no more than 3/4 full, and more than 3/8 full just after
 * a growth; each key has a copy of its own, its L bytes and its NUL. A
 * growth holds the old table and the new one at once, three times the
 * old's size, and a rekey two tables of c slots; in an arena or a buffer
 * the old ones stay until it is reset. The table shrinks only when
 * ld_hashmap_shrink asks: remove, remove_if and clear keep it, so its size
 * is set by the most entries the map has held at once since it was made,
 * destroyed or shrunk: fewer than 8/3 slots for each, or 16. A shrink
 * gives it back down to the smallest table that holds the entries, or to
 * none, and so the time of each later pass, which reads every slot. It
 * holds the old table and the new at once, at most 3/2 of the old's size,
 * and in an arena or a buffer the old one stays until it is reset, so
 * there a shrink takes more memory, not less. What stops its growth is
 * its limits (Limits, above), max_count on its entries and max_bytes on
 * its table and its keys' copies, a long key's among them, whatever input
 * sets: a program whose input adds keys makes the map with a make
 * function of _with and limits. With none, as ld_hashmap_create and
 * ld_hashmap_create_keyed make it, only its allocator stops it. No limit
 * is on a key's length alone: max_bytes bounds what all the keys' copies
 * take together.
 *
 * Time that tells. SipHash's time depends on a key's length alone, but a
 * probe's does not: it reads slots until it finds the key, or a slot that
 * shows the map does not hold it, and compares the key's bytes with those
 * of an entry of the same hash and length through lc_bytes_compare, which
 * stops at the first byte that differs. So the time of a lookup tells
 * whether the map holds the key, and something of where its hash places
 * it; and the order of a pass, that of the slots, tells where the keys
 * lie. A map's keys should not be secrets that an attacker can time, such
 * as passwords or tokens. Nor should a program let whoever chooses a
 * map's keys time its operations closely, or see the order of its passes,
 * for long: that is how the map's key would become known, which the probe
 * bound is there for.
 *
 * Passes. ld_hashmap_iterate, ld_hashmap_remove_if and ld_hashmap_clear
 * each call a function of the caller's for the map's entries: while one
 * of them runs, a pass is going on over the map. A cursor of
 * ld_hashmap_next makes a pass too, which the caller's own loop runs: from
 * the ld_hashmap_next that gives its first entry to the one that returns
 * false, or the ld_hashmap_stop that ends it sooner. Inside a pass, the
 * caller's function, or the loop of a cursor, may read the map, with
 * ld_hashmap_find, ld_hashmap_contains, ld_hashmap_count,
 * ld_hashmap_check, and a pass of ld_hashmap_iterate or a cursor of its
 * own, and it may make two changes. In a pass of ld_hashmap_iterate,
 * ld_hashmap_remove_if or a cursor, it may give a key the map holds a new
 * value, with ld_hashmap_set, which moves no entry. And
 * ld_hashmap_iterate's function may remove the key it was given, and the
 * loop of a cursor the key ld_hashmap_next gave last, with
 * ld_hashmap_remove, when no other pass over the map is going on. The
 * pass of ld_hashmap_clear allows neither, nor any other change, through
 * every pass its value_free makes inside it: value_free would never be
 * given a new value set for an entry it was given, nor the value replaced
 * for one it was not given yet. Any change a pass does not allow stops
 * the program with lc_panic, which names the call that would make it,
 * before that call changes anything, in every build: ld_hashmap_set of a
 * key the map does not hold, the key iterate's function has just removed
 * among them, and inside clear's pass of any key; ld_hashmap_remove of
 * any other key the map holds; ld_hashmap_remove_if; ld_hashmap_clear;
 * ld_hashmap_shrink; and ld_hashmap_destroy. Only a mistake of the
 * program makes such a
 * change: an insert may grow the table, and a removal moves the entries
 * after it back a slot, so the pass would skip entries or give some
 * twice. A new value moves nothing, so the pass still gives each entry
 * once, with the value it holds when the pass reaches it.
 * ld_hashmap_remove of a key the map does not hold changes nothing, and
 * returns false, in a pass as outside one. Each pass also checks, after
 * each call of the caller's function, and a cursor at each call of
 * ld_hashmap_next and ld_hashmap_stop, that the map's generation, which
 * each entry added or removed and each shrink moves on, but for the
 * removal the pass allows, has not moved, and stops the program with
 * lc_panic, naming the pass's own function, if it has.
 *
 * A pass of a cursor ends when the caller's loop ends it, so passes may
 * overlap other than one inside another: a cursor begun inside another
 * cursor's pass may end after it. But a function of the caller's that a
 * pass calls must end each cursor it begins before it returns, and end
 * none begun outside it: else the pass that called it stops the program
 * with lc_panic, naming its own function, as it returns. So a cursor
 * begun inside remove_if's predicate is over before remove_if removes an
 * entry, which would move the entries under it. A cursor not stopped
 * leaves its pass going on, and every change the passes forbid stops the
 * program until it ends: end with ld_hashmap_stop every cursor whose loop
 * is left early.
 *
 * The fields of both structs are the map's own: a program reads and
 * writes none of them but through these functions, and ld_hashmap_check
 * finds what a stray write into them breaks, as far as it can tell. An
 * entry is 32 bytes
 * on x86_64 and aarch64, as each field is 8: its key's copy and the
 * caller's value, two pointers, then the key's hash and its length, which
 * a probe compares, in that order, before it compares any of the key's
 * bytes. How far an entry lies past its home slot, which Robin Hood
 * hashing compares, is not kept, as its slot and its hash give it. The
 * map is 120 bytes on both: seven fields of 8, its 16-byte key, then four
 * flags and two counts of a byte each in the 8 bytes after it: whether it
 * holds its key, whether ld_hashmap_clear's pass is going on, whether its
 * key is the caller's, whether its table's rekey is spent, and the rekeys
 * it made and skipped; then its allocator, of 16 bytes, its two limits
 * and the bytes of its keys' copies, of 8 each.
 *
 * Misuse, and the answer each function gives it, the same in every build
 * but for what LD_PARANOID adds; README.md's "Misuse" gives the rule. An
 * error is an lc_result's .error; a trap is lc_panic, which names the call
 * and ends the process.
 *
 *   A NULL map, key, func or     Undefined: each is declared nonnull. A
 *   predicate, find's value,     value to set, remove's value,
 *   or a NULL key for            user_data, context and value_free may
 *   create_keyed                 be NULL.
 *   A size that does not fit     set of a key the map does not hold:
 *                                LC_ERR_NOMEM, when a larger table's size
 *                                in bytes would not fit in a size_t, past
 *                                a limit or not; the map is as it was. A
 *                                set of a key it holds never grows the
 *                                table.
 *   Past a limit                 set of a key the map does not hold:
 *                                LC_ERR_NOSPC, when the map would hold
 *                                more entries than max_count, or more
 *                                bytes, its table, grown or not, and its
 *                                keys' copies, the new one's among them,
 *                                than max_bytes; the map is as it was, and
 *                                nothing allocated. A set of a key it
 *                                holds is never refused. set_limits:
 *                                LC_ERR_NOSPC, when the map holds more
 *                                than the new limits allow; the limits are
 *                                as they were.
 *   A limit of 0                 set_limits: LC_ERR_INVAL; the limits are
 *                                as they were. create_with and
 *                                create_keyed_with: a map whose sets of a
 *                                key it does not hold say LC_ERR_INVAL, so
 *                                it stays empty, until set_limits gives it
 *                                limits.
 *   No memory                    set of a key the map does not hold:
 *                                LC_ERR_NOMEM, when the allocator cannot
 *                                give the key's copy or the table; the map
 *                                is as it was, and holds no block more. A
 *                                set of a key it holds allocates nothing.
 *                                shrink: LC_ERR_NOMEM, when the allocator
 *                                cannot give the smaller table; the map
 *                                is as it was. A rekey's table: none; the
 *                                rekey is skipped, and the set or the
 *                                shrink succeeds.
 *   An allocator that is none    create_with and create_keyed_with keep
 *   of lightc's, as a zeroed     it. The first call that allocates or
 *   one                          frees through it stops the program, in
 *                                lightc, by a trap; check traps on it,
 *                                naming it.
 *   No key from the kernel       set, on a map of ld_hashmap_create with no
 *                                table yet: lc_random_bytes's error; the
 *                                map is as it was. A rekey's key: none;
 *                                the rekey is skipped, and the set or the
 *                                shrink succeeds.
 *   A full map                   None: a set of a key the map does not
 *                                hold grows it, or fails as above.
 *   A key the map does not hold  find and remove: false, with *value NULL,
 *                                where a key it holds with a NULL value
 *                                gives true. contains: false.
 *   A change during a pass       A trap, before the call changes anything,
 *                                naming it: set of a key the map does not
 *                                hold, remove of any key but the one
 *                                iterate's function was given, or a
 *                                cursor's loop by next, remove_if, clear,
 *                                shrink and destroy (Passes, above); and
 *                                inside clear's pass, a set of any key. A
 *                                set of a key it holds is no misuse in
 *                                the passes of iterate, remove_if and a
 *                                cursor. A function of a pass that leaves
 *                                a cursor's pass going on, or ends one
 *                                begun outside it: a trap as it returns,
 *                                naming the pass's function.
 *   A cursor misused             next and stop: a trap, naming the call,
 *                                on a cursor whose pass is over another
 *                                map, or over this one made again, and on
 *                                one not all zero before its first next.
 *                                next after the pass ended: false again,
 *                                with no trap. A cursor left going on: no
 *                                trap of its own, but every change the
 *                                passes forbid traps until stop ends it.
 *   A broken map, such as a      check: a trap, which names the
 *   count that is not the        invariant that broke. Each pass: a trap,
 *   number of entries            naming its function, when the generation
 *                                moved during it. The other functions do
 *                                not look for one: undefined. In a build
 *                                with LD_PARANOID each that may change the
 *                                map checks it as it returns, and traps
 *                                so.
 *   Threads                      One thread at a time, or any number that
 *                                only read, with find, contains, count
 *                                and check; iterate, next and stop are no
 *                                read, as they record their pass in the
 *                                map. Calls that
 *                                overlap otherwise are a data race:
 *                                undefined, and not detected.
 *   After destroy                Empty, as ld_hashmap_create makes it: it
 *                                may be used, and destroyed, again.
 *   Never made                   Undefined.
 *
 * Promises, for each function: whether it calls the map's allocator,
 * which system calls it may make, whether a signal handler and the child
 * of a raw clone may call it, and which threads may.
 *
 *                  Allocator     System calls      Handler, clone  Threads
 *   create, and    no            none              yes             any
 *   its _with
 *   create_keyed,  no            none              yes             any
 *   and its _with
 *   destroy        frees         alloc, trap       alloc           one
 *   set            copies,       alloc, getrandom, no              one
 *                  grows, rekeys trap
 *   find           no            none              yes             readers
 *   remove         frees         alloc, trap       alloc           one
 *   contains       no            none              yes             readers
 *   count          no            none              yes             readers
 *   iterate        no            trap              yes, as func    one
 *   remove_if      frees         alloc, trap       alloc           one
 *   clear          frees         alloc, trap       alloc           one
 *   next, stop     no            trap              yes             one
 *   shrink         shrinks,      alloc, getrandom, no              one
 *                  rekeys        trap
 *   set_limits     no            P                 yes             one
 *   check          no            trap              yes             readers
 *
 *   frees      lc_allocator_free: of the table and every key's copy in
 *              destroy, of the key's copy in remove, when the map holds
 *              the key, and of the copies of the keys removed in
 *              remove_if and clear.
 *   copies     a set of a key the map does not hold allocates its copy;
 *              a set of a key it holds makes no call of the allocator.
 *   grows      it allocates a table of twice the slots, or the first, of
 *              16, and frees the old, when one more entry would fill more
 *              than 3/4 of the slots.
 *   rekeys     a map of ld_hashmap_create allocates a second table of its
 *              size, and frees the old, at the probe bound or the shift
 *              bound (Hostile input, above).
 *   shrinks    when a smaller table holds the entries: it allocates that
 *              table, and frees the old; or, with no entries, frees the
 *              table. Else no call of the allocator.
 *   alloc      the allocator's, when the function calls it: the heap's, as
 *              it maps and unmaps memory; mmap and munmap for pages; none
 *              for an arena or a buffer. A signal handler or the child of
 *              a raw clone may call the function only where the
 *              allocator's kind may be used (<lightc/allocator.h>): never
 *              with the heap (<lightc/heap.h>) or pages; with an arena or
 *              a buffer that nothing else uses meanwhile. set may also
 *              call getrandom, which keeps it from them in any case.
 *   getrandom  lc_random_bytes's, in a map of ld_hashmap_create: at the
 *              set that allocates its first table, after create or
 *              destroy, and at a rekey, which any later set of a key the
 *              map does not hold, or shrink, may make (ld_hashmap_create
 *              says what a seccomp filter makes of it).
 *   trap       lc_panic's, to stop the program: on a change a pass does
 *              not allow, on a generation that moved in a pass, on a
 *              cursor misused, on a broken map in check, and, in a build
 *              with LD_PARANOID, in
 *              each function that may change the map, as it checks it on
 *              return. A write to fd 2 and SIGABRT, which a signal handler
 *              and the child of a raw clone may make.
 *   P          a trap, in a build with LD_PARANOID only, where the
 *              function checks the map as it returns. Else none.
 *   as func    when the caller's function may be called there too.
 *   one        the one thread that uses the map, while no other call on it
 *              goes on, but those the caller's function makes inside a
 *              pass (Passes, above). The loop of a cursor is that
 *              thread's, between the cursor's calls too.
 *   readers    any number of threads at once, while no function of one
 *              runs on the map.
 *
 * A signal handler is one more caller, as a thread is: one that
 * interrupts a call on the same map makes a call that overlaps it.
 */

typedef struct {
    char    *key;       /* the map's copy of the key, with its NUL, or NULL: an empty slot */
    void    *value;     /* the caller's pointer */
    uint64_t hash;      /* the key's SipHash-1-3 under the map's key: its low bits pick its home slot */
    size_t   length;    /* the key's length in bytes, its NUL not counted */
} ld_hashmap_entry;

typedef struct {
    ld_hashmap_entry *entries;      /* flat array of entries, or NULL */
    size_t            capacity;     /* total slots: 0, or a power of two of at least 16 */
    size_t            count;        /* occupied slots */
    uint64_t          generation;   /* moves on with each entry added or removed, but the
                                       removal a pass allows, and with each shrink; a new
                                       value does not move it */
    size_t            passes;       /* the passes going on over the map, one inside another */
    size_t            pass_slot;    /* the slot of the entry the one pass of ld_hashmap_iterate
                                       gave its function, or of a cursor gave last, or
                                       SIZE_MAX: none, or it was removed */
    size_t            longest;      /* no entry lies more slots past its home slot: the most any
                                       did since the table was filled, by a growth, a shrink
                                       or a rekey, or emptied, by ld_hashmap_clear; 0 with no
                                       table */
    uint8_t           hash_key[16]; /* the SipHash key when keyed, else zeros */
    bool              keyed;        /* hash_key is the map's key; always so with entries */
    bool              clearing;     /* ld_hashmap_clear's pass is going on: no change at all */
    bool              callers_key;  /* hash_key is the caller's, of ld_hashmap_create_keyed,
                                       which the map never replaces */
    bool              rekey_spent;  /* the table passed the probe bound or the shift bound, and
                                       had its one rekey, made or skipped */
    uint8_t           rekeys;       /* rekeys made since the map was made, destroyed or shrunk */
    uint8_t           rekeys_skipped; /* rekeys the bounds called for and the map did not make,
                                       since it was made, destroyed or shrunk: their table or
                                       key could not be had, or the key is the caller's */
    lc_allocator      allocator;    /* where the table and the keys' copies come from: the one
                                       the map was made with */
    size_t            max_count;    /* the limit on the entries, or LD_NO_LIMIT */
    size_t            max_bytes;    /* the limit on the table's bytes and the keys' copies', or
                                       LD_NO_LIMIT */
    size_t            key_bytes;    /* the bytes of the keys' copies: each key's length and its
                                       NUL */
} ld_hashmap;

/* A pass of ld_hashmap_next over a map, which the caller's loop runs. A
 * cursor all zero, as `ld_hashmap_cursor cursor = {};` makes it, has begun
 * none. Its fields are the map's to write, as the map's own are: a
 * program writes them only by zeroing the cursor before its first
 * ld_hashmap_next. It is 40 bytes on x86_64 and aarch64, and holds no
 * memory: it needs no destroy, only ld_hashmap_stop when its loop ends
 * before ld_hashmap_next says false. */
typedef struct {
    const ld_hashmap *map;        /* the map of its pass, from the ld_hashmap_next that began it */
    size_t            start;      /* the empty slot the pass began after, and ends at */
    size_t            slot;       /* the slot of the entry ld_hashmap_next gave last */
    uint64_t          generation; /* the map's when the pass began, which it checks at each call */
    uint32_t          phase;      /* none begun, going on alone or inside another pass, or over */
} ld_hashmap_cursor;

/*
 * An empty map, which takes its key from the kernel's random pool, with
 * lc_random_bytes, when its first ld_hashmap_set allocates its table.
 * Its table and keys' copies will come from lightc's heap, with no
 * limits: it is ld_hashmap_create_with of lc_allocator_heap() and
 * LD_LIMITS_NONE, so a program that calls it links the heap. It allocates
 * nothing and makes no system call, and it cannot fail.
 *
 * Its sets call getrandom, through lc_random_bytes: the set that allocates
 * its first table, for its key, and, at any time after, the set of a key
 * it does not hold that takes it past the probe bound or the shift bound,
 * for a new key (Hostile input, above). So a program that installs a
 * seccomp filter after making such maps must let them call getrandom.
 * Where the filter refuses it with an error, a set that needs the map's
 * first key fails with that error, and a rekey is skipped: the map goes on
 * under its old key, and its sets succeed. Where the filter kills the
 * process for it, such a set kills it. ld_hashmap_create_keyed makes a map
 * whose sets never call getrandom, until ld_hashmap_destroy makes it one
 * of ld_hashmap_create.
 */
ld_hashmap ld_hashmap_create(void);

/* An empty map as ld_hashmap_create makes it, whose table and keys'
 * copies will come from allocator, one of lightc's
 * (<lightc/allocator.h>), which the map keeps: an arena or a buffer must
 * outlive the map. It holds limits, max_count and max_bytes, each
 * LD_NO_LIMIT for none (Limits, above). It allocates nothing and makes no
 * system call, and it cannot fail: an allocator that is none of lightc's
 * gives a map whose first allocation traps, and a limit of 0 one whose
 * sets of a new key say LC_ERR_INVAL. */
ld_hashmap ld_hashmap_create_with(lc_allocator allocator, ld_limits limits);

/*
 * An empty map that hashes with the caller's 16-byte key, which it copies:
 * for tests that must place keys the same way on every run, and for
 * programs that cannot make the getrandom system call, as under a seccomp
 * filter. It allocates nothing and makes no system call, and it cannot
 * fail. A NULL key is undefined.
 *
 * The map never replaces the key: where a map of ld_hashmap_create would
 * take a new one, when an entry or a stretch passes its bound (see "The
 * probe bound" above), it only notes that it passed, so its keys stay
 * where the caller's key places them, and its sets never call getrandom.
 * So one who knows the key can make each of its operations cost up to the
 * whole table. Once ld_hashmap_destroy has made it empty, it is a map of
 * ld_hashmap_create, whose next set takes a key from the kernel's random
 * pool: make it again with ld_hashmap_create_keyed to use it again with a
 * key of the caller's.
 *
 * Its table and keys' copies come from lightc's heap, with no limits: it
 * is ld_hashmap_create_keyed_with of lc_allocator_heap() and
 * LD_LIMITS_NONE.
 *
 * Give each map a key of its own, as secret and as random as one of
 * lc_random_bytes. The cost of the map's operations stays near its
 * expected value only while no one who chooses its keys knows the key.
 * And two maps of the same key place the same keys alike: iterating one
 * gives its keys in the order of their slots in the other, so copying the
 * one into the other by iterating it fills the second's table from one
 * end, and its inserts cost many times what inserting the keys in random
 * order does, at a load of the table near 0.6.
 */
[[gnu::nonnull(1)]]
ld_hashmap ld_hashmap_create_keyed(const uint8_t key[16]);

/* An empty map as ld_hashmap_create_keyed makes it, with the caller's
 * 16-byte key, whose table and keys' copies will come from allocator, and
 * which holds limits, as ld_hashmap_create_with says. It allocates nothing
 * and makes no system call, and it cannot fail. A NULL key is undefined. */
[[gnu::nonnull(1)]]
ld_hashmap ld_hashmap_create_keyed_with(const uint8_t key[16], lc_allocator allocator, ld_limits limits);

/*
 * Free the map's entries and its keys' copies, to its allocator, and wipe
 * its key, with stores that the compiler keeps. The map is then empty, as
 * ld_hashmap_create_with makes it, with the same allocator and limits: its next
 * ld_hashmap_set takes a new key from the kernel's random pool, even when
 * ld_hashmap_create_keyed made it. It makes no system call but the
 * allocator's and lc_panic's. Inside a pass over the map it
 * stops the program with lc_panic, and frees nothing (see Passes above).
 * A NULL map is undefined.
 */
[[gnu::nonnull(1)]]
void ld_hashmap_destroy(ld_hashmap *map);

/*
 * Map key to value: give a key the map holds a new value, or add a key it
 * does not hold.
 *
 * A key the map holds keeps its entry, its copy of the key and its place:
 * set replaces the value in place. It copies nothing, allocates nothing,
 * grows nothing, makes no system call but to stop the program, and moves
 * no entry, so it cannot fail, and the passes of ld_hashmap_iterate and
 * ld_hashmap_remove_if allow it (see Passes above).
 *
 * A key the map does not hold is copied, and may first make the map
 * allocate a larger table, which it does when one more entry would fill
 * more than 3/4 of the slots, both from the map's allocator, when the map
 * would then hold no more than its limits allow (Limits, above). A map of
 * ld_hashmap_create with no table yet also takes its key from the
 * kernel's random pool, with lc_random_bytes.
 *
 * When the new entry, or one it moves on, then lies further past its home
 * slot than the probe bound, or in a stretch longer than the shift bound,
 * for the first time since the table was made, a map of
 * ld_hashmap_create rekeys, after the key is added (see "The probe bound"
 * above): it allocates a second table of the same size, takes a new key
 * with lc_random_bytes, so a set may call getrandom at any time, and takes
 * time in proportion to the capacity and to the keys' lengths.
 * Keys chosen by one who does not know the map's key make a set do so with
 * a chance below 2^-50. A rekey that cannot be done is skipped, and
 * changes nothing; the set returns error 0 all the same. A program that a
 * filter would kill for calling getrandom makes its maps with
 * ld_hashmap_create_keyed, whose sets never call it, as
 * ld_hashmap_create says.
 *
 * Returns error 0, or:
 *
 *   LC_ERR_INVAL  a limit of the map is 0, as a make function of _with
 *                 may leave it
 *   LC_ERR_NOSPC  the map would hold more entries than max_count, or more
 *                 bytes, its table and its keys' copies, than max_bytes
 *   LC_ERR_NOMEM  the map's allocator could not give the key's copy or the
 *                 larger table, or the size of a larger table does not
 *                 fit in a size_t
 *   lc_random_bytes's error, as LC_ERR_PERM or LC_ERR_NOSYS when a
 *                 seccomp filter refuses getrandom
 *
 * On an error the map is as it was: the same table, keys and values, no
 * key taken, and each block it allocated for the set freed. Inside a pass over the map, a set of a key the map does
 * not hold stops the program with lc_panic, and changes nothing, and so
 * does a set of any key inside the pass of ld_hashmap_clear (see Passes
 * above). A NULL map or key is undefined; value may be NULL.
 */
[[nodiscard, gnu::nonnull(1, 2)]]
lc_result ld_hashmap_set(ld_hashmap *map, const char *key, void *value);

/*
 * Look key up: true, with the value the map holds for it, NULL or not, in
 * *value, when the map holds key; false, with NULL in *value, when it does
 * not. So the return, not the value, says whether the map holds key, as a
 * value may be NULL. It allocates nothing and makes no system call. A NULL
 * map, key or value is undefined.
 */
[[nodiscard, gnu::nonnull(1, 2, 3)]]
bool ld_hashmap_find(const ld_hashmap *map, const char *key, void **value);

/*
 * Remove key, and free the map's copy of it: true, with the value the map
 * held for it in *value, when the map held key; false, with NULL in
 * *value, when it did not, and then it changes nothing. value may be NULL,
 * when the caller needs no value: then it writes none.
 *
 * Inside a pass over the map, the function of ld_hashmap_iterate may
 * remove the key it was given, when that pass is the only one going on
 * over the map; the pass then goes on as ld_hashmap_iterate says. Removing
 * any other key the map holds inside a pass stops the program with
 * lc_panic, and removes nothing (see Passes above). It allocates nothing,
 * and makes no system call but the allocator's and lc_panic's. A NULL map or
 * key is undefined. value is checked for NULL, so it is not declared
 * nonnull: that would let the compiler drop the check.
 */
[[gnu::nonnull(1, 2)]]
bool ld_hashmap_remove(ld_hashmap *map, const char *key, void **value);

/* Whether the map holds key, whatever its value. It allocates nothing and
 * makes no system call. A NULL map or key is undefined. */
[[gnu::nonnull(1, 2)]]
bool ld_hashmap_contains(const ld_hashmap *map, const char *key);

/* Get number of entries. A NULL map is undefined. */
[[gnu::nonnull(1)]]
size_t ld_hashmap_count(const ld_hashmap *map);

/*
 * Call func(key, value, user_data) for each entry the map holds when the
 * pass starts, once each, until func returns false. key is the map's own
 * copy of the entry's key. The order is that of the slots, from the one
 * after the table's first empty slot.
 *
 * func may remove the key it was given, with ld_hashmap_remove, which
 * frees the map's copy, so func must not use key after it: the pass then
 * still gives every other entry it started with once, and none twice.
 * func may also give any key the map holds a new value, with
 * ld_hashmap_set: an entry the pass has not reached yet is then given with
 * its new value. Those are the changes it allows; any other stops the
 * program (see Passes above).
 *
 * A pass inside another over the same map, as func may make, gives the
 * entries in the same way, and its own function may change no more than
 * the values of keys the map holds; inside ld_hashmap_clear's pass, as its
 * value_free may make, nothing at all. An empty map has no entry to give,
 * and the pass returns at once. It
 * allocates nothing and makes no system call but lc_panic's, and takes
 * time in proportion to the table's capacity. A NULL map or func is
 * undefined; user_data may be NULL.
 */
[[gnu::nonnull(1, 2)]]
void ld_hashmap_iterate(ld_hashmap *map,
                        bool (*func)(const char *key, void *value, void *user_data),
                        void *user_data);

/*
 * Remove each entry for which predicate(key, value, context) returns
 * true, and return how many it removed. predicate is given each entry the
 * map holds when the call starts, once each, in the order
 * ld_hashmap_iterate would give them. key is the map's own copy, which
 * the map frees once predicate returns true, so predicate must not keep
 * it; value is the caller's, and predicate may free what it points to
 * before it returns true, as the map then forgets it.
 *
 * The call is a pass over the map (see Passes above), and predicate may
 * make one change: give a key the map holds a new value, with
 * ld_hashmap_set. A new value for the key it was given goes with the
 * entry when predicate returns true. Any other change, even the removal
 * of the key it was given, stops the program with lc_panic. Called inside
 * another pass over the map, it stops the program too, and removes
 * nothing.
 *
 * The map keeps its table, which does not shrink until ld_hashmap_shrink
 * asks, and its key. It
 * allocates nothing, and makes no system call but the allocator's, as it
 * frees the keys' copies, and lc_panic's. It takes time in proportion to the
 * table's capacity. It returns the count, and not an error, because it
 * cannot fail: the count tells the caller how many values it gave up,
 * without counting them in predicate. A NULL map or predicate is
 * undefined; context may be NULL.
 */
[[gnu::nonnull(1, 2)]]
size_t ld_hashmap_remove_if(ld_hashmap *map,
                            bool (*predicate)(const char *key, void *value, void *context),
                            void *context);

/*
 * Remove every entry: call value_free(value) once for each entry, NULL
 * values too, when value_free is not NULL, then free each key's copy.
 * lc_heap_free is such a value_free, for values of the heap, which need
 * not be where the map's own blocks come from.
 *
 * The map keeps its table, its slots all empty, and its key, so the sets
 * that follow allocate no table until it fills again and take no new key;
 * ld_hashmap_shrink frees the table and keeps the key, and
 * ld_hashmap_destroy frees the one and wipes the other. The table keeps
 * its rekey too, spent or not: only a growth gives a new one (see "The
 * probe bound" above). value_free is called before any entry is removed,
 * so the map it may read holds every entry still. The call is a pass over
 * the map (see Passes above), which allows no change: value_free, and the
 * function of any pass of ld_hashmap_iterate it makes, may not even give
 * a key the map holds a new value, as value_free would then never be
 * given the new value of an entry it was given, nor the old value of one
 * it was not given yet. So value_free is given each value the map holds
 * when the call starts. A change, a set of any key among them, stops the
 * program with lc_panic. Called inside another pass over the map, it
 * stops the program too, and removes nothing.
 *
 * It allocates nothing, and makes no system call but the allocator's, as
 * it frees the keys' copies, and lc_panic's. It takes time in proportion
 * to the table's capacity. It returns nothing, as it cannot fail and
 * ld_hashmap_count before it tells how many entries it removed. A NULL map
 * is undefined. value_free may be NULL, which it checks, so it is not
 * declared nonnull: that would let the compiler drop the check.
 */
[[gnu::nonnull(1)]]
void ld_hashmap_clear(ld_hashmap *map, void (*value_free)(void *value));

/*
 * The next entry of the cursor's pass over the map: true, with its key in
 * *key and its value in *value, or false, with NULL in both, once every
 * entry the map held when the pass began has been given, once each. A
 * loop of it gives the entries ld_hashmap_iterate would, in its order,
 * with no function to call:
 *
 *   ld_hashmap_cursor cursor = {};
 *   const char *key;
 *   void *value;
 *   while (ld_hashmap_next(&map, &cursor, &key, &value)) {
 *       if (done(key, value)) { ld_hashmap_stop(&map, &cursor); break; }
 *   }
 *
 * The cursor's first call begins its pass over the map, under the rules
 * of ld_hashmap_iterate's (see Passes above), and the call that says false
 * ends it, as does ld_hashmap_stop. While it goes on, the loop may read the
 * map, give a key the map holds a new value, with ld_hashmap_set, and
 * remove the key ld_hashmap_next gave last, with ld_hashmap_remove, when
 * no other pass over the map is going on; key is the map's own copy, which
 * that removal frees, so the loop must not use key after it. The pass then
 * still gives every other entry once, and none twice. Any other change,
 * or the removal of any other key, stops the program with lc_panic, in
 * the call that would make it, before it changes anything. A cursor that
 * is not stopped when its loop is left early keeps its pass going on, and
 * so every such change refused: end it with ld_hashmap_stop. A cursor
 * begun inside a pass of ld_hashmap_iterate, ld_hashmap_remove_if or
 * ld_hashmap_clear, by their function, must end before the function
 * returns, else the pass stops the program as it returns.
 *
 * Over an empty map the first call says false and begins no pass. A
 * cursor whose pass is over says false again at each call, with no trap:
 * a new pass takes a cursor set to zero again. Each call checks that the
 * cursor's pass is over this map, that the map was not made again during
 * it, and that the map's generation has not moved since the pass began,
 * and stops the program with lc_panic, naming ld_hashmap_next, when one
 * does not hold: a cursor of another map, one never set to zero, or a
 * change made by a path that did not check the passes.
 *
 * It allocates nothing and makes no system call but lc_panic's. Over a
 * whole pass it reads each slot once, so the pass takes time in
 * proportion to the table's capacity, as ld_hashmap_iterate does, and one
 * call reads the slots up to the next entry, all of them at most; the
 * first also looks for the table's first empty slot. A NULL map, cursor or
 * key is undefined; value may be NULL, when the loop needs no value.
 */
[[nodiscard, gnu::nonnull(1, 2, 3)]]
bool ld_hashmap_next(ld_hashmap *map, ld_hashmap_cursor *cursor, const char **key, void **value);

/*
 * End the cursor's pass before ld_hashmap_next has said false, as a loop
 * left early must, so that the map allows the changes a pass forbids
 * again. On a cursor that has begun no pass, or whose pass is over, it
 * does nothing but mark the cursor over, so it may be called after any
 * loop. It checks the cursor as ld_hashmap_next does, and stops the
 * program with lc_panic, naming ld_hashmap_stop, as that would. It takes
 * O(1) time, allocates nothing and makes no system call but lc_panic's. A
 * NULL map or cursor is undefined.
 */
[[gnu::nonnull(1, 2)]]
void ld_hashmap_stop(ld_hashmap *map, ld_hashmap_cursor *cursor);

/*
 * Give the table back down to the smallest one that holds the map's
 * entries, no more than 3/4 full: a power of two of at least 16 slots, or
 * none, when the map holds no entry. Removals never make the table
 * smaller, so after many keys are removed the map keeps the table of the
 * most it held, and each pass reads all of its slots; a shrink gives that
 * memory, and that time, back. It does nothing when no smaller table
 * would do.
 *
 * Each entry moves to the new table by the hash it holds, under the map's
 * key, which it keeps, so no key is hashed again. The new table has its
 * own rekey, not spent, as a growth's does, and is held to the probe bound
 * and the shift bound as a set of a new key is (see "The probe bound"
 * above): when an entry of it lies past the probe bound, or a stretch
 * passes the shift bound, as keys placed at random make with a chance
 * below 2^-50, a map of ld_hashmap_create rekeys, with lc_random_bytes,
 * and one of ld_hashmap_create_keyed counts its rekey skipped. A rekey
 * that cannot be done is skipped, and the shrink still succeeds. The
 * rekeys made and skipped are counted anew from the shrink, as from
 * destroy. With no entries, the table is freed and the key kept, so the
 * next set allocates a table of 16 slots and takes no new key.
 *
 * Returns error 0, or LC_ERR_NOMEM when the allocator cannot give the
 * smaller table; the map is then as it was, with no block more. Inside a
 * pass over the map it stops the program with lc_panic, and changes
 * nothing, as it moves every entry (see Passes above). Pointers to the
 * map's copies of its keys stay good; the order of a pass changes.
 *
 * It holds the old table and the new at once, and takes time in
 * proportion to the old table's capacity, and the new's, and a rekey's
 * when there is one. Over an arena or a buffer, which free nothing until
 * they are reset, the old table stays, so there a shrink takes more
 * memory, not less. A NULL map is undefined.
 */
[[nodiscard, gnu::nonnull(1)]]
lc_result ld_hashmap_shrink(ld_hashmap *map);

/*
 * Give the map new limits, max_count and max_bytes, each LD_NO_LIMIT for
 * none (Limits, above), lower or higher than those it has. The map changes
 * nothing else: its table, its entries and its key stay, so any pass
 * allows it, ld_hashmap_clear's too.
 *
 * error = LC_ERR_INVAL when either limit is 0; LC_ERR_NOSPC when the map
 * holds more than they allow, more entries than max_count, or more bytes,
 * its table and its keys' copies, than max_bytes, as a table left large by
 * removals may: ld_hashmap_shrink first gives it back. The limits are then
 * as they were. It takes O(1) time, allocates nothing and makes no system
 * call. A NULL map is undefined.
 */
[[nodiscard, gnu::nonnull(1)]]
lc_result ld_hashmap_set_limits(ld_hashmap *map, ld_limits limits);

/*
 * Check the map's invariants: return when each holds, and stop the
 * program with lc_panic, naming ld_hashmap_check and the invariant that
 * does not, when one does not, as a stray write into the map or its table
 * can make. They are, in the order it checks them:
 *
 *   - Its allocator is one of lightc's: a kind lightc has, with a context
 *     for an arena or a buffer and none for the heap or pages.
 *   - A map of capacity 0 has no table, no entries and no pass going on
 *     over it, a longest distance of 0, and no rekey spent or counted. One
 *     of a capacity above 0 has a table and its key; the capacity is a
 *     power of two of at least 16, whose table's size in bytes fits in a
 *     size_t; the count is at most 3/4 of it; and the longest distance is
 *     below it.
 *   - The probe bound (see above): a longest distance past it only once
 *     the table's rekey is spent; and the rekeys made and skipped, for it
 *     or for the shift bound, count one for each table that spent its
 *     rekey, so at least 1 when this one has, and at most one for each
 *     table the map has had since it was made, destroyed or shrunk, each
 *     larger than the one before, so no more than one for each size from
 *     16 slots up to its capacity.
 *   - A map with no key has 16 zeros for one, as made and as destroy
 *     wipes it. A map with the caller's key has a key, and made no rekey.
 *   - The passes' marks (see Passes above): the slot of the entry
 *     ld_hashmap_iterate gave its function, and the mark of
 *     ld_hashmap_clear's pass, are set only while a pass goes on, never
 *     both, and that slot is one of the table that holds an entry.
 *   - Each slot of the table, in turn. An empty one is all zero. An
 *     entry's length is that of its key's copy, and its hash that key's
 *     SipHash-1-3 under the map's key. It lies no further from its home
 *     slot, which its hash picks, than the map's longest distance, nor
 *     than one past the entry before it, nor past its home slot after an
 *     empty slot: Robin Hood's order, by which a probe for a key stops
 *     early.
 *   - The count is the number of entries, and the bytes of the keys'
 *     copies the sum of their lengths and their NULs.
 *   - The limits (Limits, above): no more entries than max_count, and no
 *     more bytes, the table's and the keys' copies', than max_bytes.
 *   - The shift bound (see above): no stretch longer than it, of entries
 *     in consecutive slots each past its home slot, but once the table's
 *     rekey is spent.
 *
 * It does not look for two entries of one key, which takes more than time
 * in proportion to the table in the worst case, with no memory of its
 * own; nor at the generation, which only moves on, and which a check has
 * no earlier value of to compare with, where each pass has.
 *
 * It takes time in proportion to the capacity and to the keys' lengths,
 * as it hashes each key once, allocates nothing, changes nothing and makes
 * no system call but lc_panic's. It may be called whenever
 * ld_hashmap_count may: from the one thread that uses the map, or from any
 * of the threads that only read it, and inside a pass over the map, by
 * the caller's function, as it only reads. A build with LD_PARANOID
 * defined calls it as each function that may change the map returns,
 * inside a pass too, as README.md says. A NULL map is undefined.
 */
[[gnu::nonnull(1)]]
void ld_hashmap_check(const ld_hashmap *map);

#endif
