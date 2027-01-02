#ifndef LIGHTDATA_BYTEMAP_H
#define LIGHTDATA_BYTEMAP_H

#include <lightc/allocator.h>
#include <lightc/types.h>
#include <lightdata/limits.h>
#include <lightdata/version.h>

/*
 * Byte map — keys of any bytes, with their length, to pointers: open
 * addressing with Robin Hood hashing, keyed per map with SipHash-1-3. It
 * is the one table of lightdata's hash maps: ld_hashmap, of
 * <lightdata/hashmap.h>, is this map, whose functions take keys as C
 * strings.
 *
 *   ld_bytemap names = ld_bytemap_create_with(lc_allocator_heap(),
 *                                             (ld_limits){ .max_count = 4096, .max_bytes = 1 << 20 }, 0);
 *   const uint8_t id[16] = { ... };          // 16 raw bytes, NULs and all
 *   if (lc_is_err(ld_bytemap_reserve(&names, 1000))) { ... }   // no growth for 1,000 keys
 *   bool added;
 *   lc_result_ptr r = ld_bytemap_insert(&names, id, sizeof id, &added);
 *   if (lc_ptr_is_err(r)) { ... }            // LC_ERR_NOSPC, LC_ERR_NOMEM, or getrandom's
 *   void **value = r.value;                   // where the key's value lives
 *   if (added) *value = name;                 // a new key: fill its value in
 *   ld_bytemap_destroy(&names);
 *
 * Keys. A key is the length bytes at a pointer, any bytes: NUL bytes are
 * bytes of it like any other, and a key of 0 bytes is a key. Two keys are
 * the same when they have the same length and the same bytes, so keys
 * that differ only by a trailing NUL, or by their length, are two keys.
 * A key's length is at most LD_BYTEMAP_KEY_MAX, 2^32 - 1 bytes: a set or
 * an insert of a longer key says LC_ERR_INVAL, and reads none of it, and
 * a lookup of one finds nothing. So is a key whose length bytes would run
 * past the end of the address space.
 *
 * Copied keys, or borrowed. A map copies each key it adds, by default: the
 * copy is a block of its own, from the map's allocator, of the key's
 * length bytes and a NUL after them, which is not part of the key, so a
 * key that is text can be read as a C string. The map frees the copy when
 * it removes the key. A map made with the flag LD_KEYS_BORROWED keeps the
 * caller's pointer instead, for keys whose bytes outlive the map, as
 * names in a source text held in an arena do: it then allocates nothing
 * for its keys, and never writes, frees or wipes their bytes. The caller
 * of such a map promises, for each key the map holds, that its bytes stay
 * where they are, readable and unchanged, from the call that adds the key
 * until the key is removed, the map cleared, or destroyed; a promise
 * broken is undefined, as the map reads a key's bytes again whenever a
 * probe meets an entry of the same hash and length, at each rekey, which
 * hashes every key again, and in ld_bytemap_check. Which pointer the map
 * holds, and gives back:
 *
 *   - ld_bytemap_set of a key the map holds keeps the entry, and replaces
 *     its value and, in a map of borrowed keys, its pointer, with the
 *     ones given: the entry then holds the pointer given with its newest
 *     value, so the caller may let the bytes it gave before go, as when
 *     a value holds its own key. ld_bytemap_insert of a key the map holds
 *     keeps the pointer it holds, and keeps nothing of the one given.
 *   - The passes and the cursor give the pointer the map holds: its copy,
 *     or the caller's pointer of a map of borrowed keys.
 *   - ld_bytemap_remove gives back the value alone: a program whose keys'
 *     bytes need freeing keeps them where the value leads to them.
 *   - A key of length 0 is the empty key whatever its pointer, NULL
 *     included, in every function that takes a key. A map of borrowed
 *     keys holds for it a pointer of the library's own, to a static byte
 *     it never writes, not the caller's, so the promise above asks
 *     nothing of an empty key; the passes and the cursor give that
 *     pointer, with length 0. A map of copied keys holds a copy, as for
 *     any key: a block of 1 byte, the NUL.
 *
 * The flag is chosen when the map is made, and kept through destroy, as
 * the allocator and the limits are.
 *
 * Values. Each entry holds one pointer of the caller's, which may be NULL,
 * or an integer of up to a pointer's size cast to one. ld_bytemap_set
 * gives a key a value; ld_bytemap_insert finds a key or adds it, with one
 * hash and one probe, and gives back where its value lives, and whether it
 * added the key, so the caller fills a new key's value in. The place it
 * gives is good until the next call that may add, remove or move an
 * entry: set or insert of a key the map does not hold, remove, remove_if,
 * clear, reserve, shrink and destroy. ld_bytemap_find and
 * ld_bytemap_remove say whether the map held the key apart from the value.
 *
 * Reserve. ld_bytemap_reserve(map, n) grows the table, now, to one that
 * holds the entries the map has and n more: after it succeeds, a set or an
 * insert of a key the map does not hold grows nothing while the map holds
 * no more entries than it did then and n more, removals in between giving
 * room back. Such a set allocates no table, moves no entry to another
 * table and hashes no key again. What it still does:
 *
 *   - In a map of copied keys, it allocates the key's copy, one block of
 *     the key's length and 1 bytes: reserve takes no count of bytes, as
 *     each copy is a block of its own. A map of borrowed keys allocates
 *     nothing at all.
 *   - It moves entries on along the stretch its key joins, a slot each,
 *     as Robin Hood places them, in the table it has.
 *   - It may be refused by the limits, by max_bytes on its key's copy, or
 *     fail with LC_ERR_NOMEM when the copy cannot be had: reserve looked
 *     at the limits for the table alone.
 *   - In the one set that passes the probe bound or the shift bound
 *     (Hostile input, below), a map of ld_bytemap_create rekeys: it
 *     allocates a second table of the same size, places every entry anew
 *     under a new key from the kernel's random pool, hashing every key
 *     again, and frees the old table. Keys chosen by one who does not
 *     know the map's key make that happen with a chance below 2^-50 a set;
 *     one who knows it can make it happen once a table. A rekey whose
 *     table or key cannot be had is skipped: the set succeeds all the
 *     same, and the map stays as reserve left it. So reserve's promise of
 *     no allocation for the table holds but for that rekey, which can
 *     cost the set no failure; a map of ld_bytemap_create_keyed never
 *     rekeys, and so never allocates a table after reserve.
 *
 * Memory. The map's table, and its copies of the keys, come from the
 * allocator it was made with (<lightc/allocator.h>): lightc's heap for
 * ld_bytemap_create and ld_bytemap_create_keyed, the caller's choice for
 * their _with twins, of pages, an arena or a buffer the caller gives. The
 * map keeps that allocator until it is made again, through destroy too,
 * and passes each block's size to its free, as lightc's allocator asks.
 * The table is c slots of 32 bytes, c a power of two of at least 16, no
 * more than 3/4 full, and more than 3/8 full just after a growth that a
 * set made; a reserve may leave it emptier. Each copied key is a block of
 * its length and 1 bytes: over pages, a mapping of a page at least, so a
 * map of copied keys over pages suits few keys, and a map of borrowed
 * keys over pages any number. A growth holds the old table and the new
 * one at once, three times the old's size, and a rekey two tables of c
 * slots. An arena or a buffer frees nothing until it is reset, so there
 * each growth and each rekey leaves the old table behind, and each
 * removal its key's copy: a map in an arena is best reserved up front,
 * with borrowed keys. The table shrinks only when ld_bytemap_shrink asks:
 * remove, remove_if and clear keep it.
 *
 * Limits (<lightdata/limits.h>). The map holds its limits, max_count and
 * max_bytes, from the make functions of _with or ld_bytemap_set_limits, or
 * none, LD_NO_LIMIT, from the others, and keeps them through destroy.
 * max_count bounds its entries. max_bytes bounds what it holds from its
 * allocator: its table, c slots of 32 bytes, and its copies of the keys,
 * each a key's length and 1 bytes, its NUL; a map of borrowed keys holds
 * no copies, so max_bytes bounds its table alone, and nothing bounds the
 * bytes of the keys it borrows, which are the caller's. A set or an
 * insert of a key the map does not hold that would take it past either,
 * with the copy of its key and the larger table it would grow to, when it
 * grows, is refused with LC_ERR_NOSPC, before it allocates, and leaves the
 * map as it was; so is a reserve that would, with the table it would
 * allocate. A set of a key the map holds, an insert that finds its key, a
 * removal, a clear, a shrink and a rekey, none of which leaves the map
 * holding more, are never refused. A program whose input adds keys makes
 * the map with a make function of _with and limits: with none, only its
 * allocator stops it.
 *
 * Hostile input. Each map hashes its keys with SipHash-1-3 under a 16-byte
 * key of its own: one from the kernel's random pool, which a map of
 * ld_bytemap_create takes at its first call that allocates a table, or
 * the caller's, given to ld_bytemap_create_keyed. SipHash reads every byte
 * of a key and its length, at every length, so keys that differ in any
 * byte or in their length hash apart, as random strings would, to
 * whoever does not know the map's key. So, while the key is secret, a
 * probe reads, and a set or a remove moves, a small number of slots on
 * average, which depends on the map's load, at most 3/4, and not on the
 * keys it is given. One who knows the key can choose keys that make an
 * operation cost more, up to the bounds below, until the map takes a new
 * key; and up to the whole table in a map of the caller's key, which it
 * never replaces. For a table of c slots, and a key of L bytes:
 *
 *   find, contains, set    O(L), to hash the key, and the slots of its
 *   of a key the map       probe. A probe compares a slot's 64-bit hash
 *   holds, insert that     and length with the key's before it compares
 *   finds it               any of its bytes.
 *   set or insert of a     That, O(L) to copy the key in a map of copied
 *   new key                keys, and a walk of the slots from its own to
 *                          the next empty one, along which it moves
 *                          entries on a slot: at most 1,152 of them but in
 *                          the one set that passes the shift bound, and in
 *                          a table whose rekey is spent. In a map of more
 *                          than 1,152 entries, a walk back from its home
 *                          slot over the entries past their own, of at
 *                          most 1,152 slots. When one more entry would fill
 *                          more than 3/4 of the slots, a growth first, to
 *                          2c slots: O(c), with no key hashed again. At the
 *                          probe bound or the shift bound, a rekey: O(c),
 *                          and every key's bytes hashed again.
 *   remove                 A probe, the free of a copied key, and the
 *                          entries after its slot, up to an empty one or
 *                          one in its home slot, which each move back a
 *                          slot: at most 1,152 of them but in a table
 *                          whose rekey is spent.
 *   iterate, remove_if,    O(c), as each reads every slot, and the
 *   clear                  caller's function for each entry; remove_if
 *                          and clear free each copied key they remove.
 *   next                   The slots up to the next entry: O(c) over a
 *                          whole pass, as iterate's, and O(c) for one call
 *                          at most; the first also finds the table's first
 *                          empty slot, O(c) at most.
 *   reserve                O(1) when the table holds the n more already;
 *                          else O(c + c'), to place every entry in the new
 *                          table of c' slots, with no key hashed again; a
 *                          rekey, rarely, as a set's.
 *   shrink                 O(c + c'), as reserve, to the smaller table of
 *                          c' slots; a rekey, rarely, as a set's.
 *   check                  O(c), and every key's bytes, hashed again.
 *   destroy                O(c), and the free of each copied key.
 *   create, create_keyed,  O(1).
 *   count, set_limits,
 *   stop
 *
 * The probe bound, and the shift bound, are those of <lightdata/hashmap.h>,
 * whose maps are these: no entry more than 2 log2(c) + 64 slots past its
 * home slot, and no stretch, of entries in consecutive slots each past
 * its home slot, of more than 1,152 entries. When a set or an insert of a
 * new key passes either, or a growth, a reserve or a shrink makes a table
 * that does, which keys placed at random do with a chance below 2^-50 a
 * set, the map takes its key as known: a map of ld_bytemap_create rekeys,
 * and one of ld_bytemap_create_keyed only notes it. Each table does so
 * once at most, from the growth that made it to the next, so no keys can
 * make the map rehash again and again; a rekey that cannot have its table
 * or its key is skipped, and spends the table's turn all the same. So one
 * who knows the map's key can make a probe read up to the probe bound,
 * some 100 slots in a table of 2^20, and a set or a remove move up to
 * 1,152 entries, where random keys make each a few; then the one set that
 * passes a bound costs up to the table, and the map has a key that one
 * does not know. Should that key become known too, an operation may cost
 * up to the whole table until a growth makes a table with a rekey of its
 * own; in a map of ld_bytemap_create_keyed, so may each one.
 *
 * Time that tells. SipHash's time depends on a key's length alone, but a
 * probe's does not: it reads slots until it finds the key, or a slot that
 * shows the map does not hold it, and compares the key's bytes with those
 * of an entry of the same hash and length with a comparison that stops at
 * the first byte that differs. So the time of a lookup tells whether the
 * map holds the key, and something of where its hash places it; and the
 * order of a pass, that of the slots, tells where the keys lie. A map's
 * keys should not be secrets that an attacker can time, such as tokens;
 * nor should a program let whoever chooses a map's keys time its
 * operations closely, or see the order of its passes, for long: that is
 * how the map's key would become known, which the bounds are there for.
 * A key's length is input too: a lookup hashes all of it, so a program
 * bounds the keys it takes from outside, as it bounds any input.
 *
 * Passes. ld_bytemap_iterate, ld_bytemap_remove_if and ld_bytemap_clear
 * each call a function of the caller's for the map's entries, and a
 * cursor of ld_bytemap_next makes a pass that the caller's own loop runs,
 * from the ld_bytemap_next that gives its first entry to the one that
 * returns false, or the ld_bytemap_stop that ends it sooner. The rules
 * are those of <lightdata/hashmap.h>'s "Passes", with ld_bytemap_ for
 * ld_hashmap_: inside a pass, the caller may read the map, with find,
 * contains, count, check, and a pass of iterate or a cursor of its own;
 * in a pass of iterate, remove_if or a cursor, it may give a key the map
 * holds a new value, with set, or have insert find a key the map holds,
 * neither of which moves an entry; and iterate's function may remove the
 * key it was given, and a cursor's loop the key next gave last, when no
 * other pass over the map is going on. Clear's pass allows no change at
 * all, through every pass its value_free makes, nor an insert that finds
 * its key, which gives a place to write a new value through. Any change a
 * pass does not allow, a set or an insert of a key the map does not hold,
 * a remove of any other key, remove_if, clear, reserve, shrink and
 * destroy, stops the program with lc_panic, naming the call, before it
 * changes anything, in every build; a function of a pass that leaves a
 * cursor's pass going on, or ends one begun outside it, stops it as the
 * function returns; and each pass checks, after each call of the caller's
 * function, and a cursor at each call, that the map's generation, which
 * each entry added or removed and each move of the table moves on, but
 * for the removal the pass allows, has not moved. End with ld_bytemap_stop
 * every cursor whose loop is left early.
 *
 * The fields of these structs are the map's own: a program reads and
 * writes none of them but through these functions, and ld_bytemap_check
 * finds what a stray write into them breaks, as far as it can tell. An
 * entry is 32 bytes on x86_64 and aarch64: its key's pointer and the
 * caller's value, then the key's hash and its length, which a probe
 * compares, in that order, before it compares any of the key's bytes. The
 * map is 120 bytes on both, as ld_hashmap was before it became this map:
 * seven fields of 8, its 16-byte key, then five flags and two counts of a
 * byte each in the 8 bytes after it, then its allocator, of 16 bytes, its
 * two limits and the bytes of its keys' copies, of 8 each.
 *
 * Misuse, and the answer each function gives it, the same in every build
 * but for what LD_PARANOID adds; README.md's "Misuse" gives the rule. An
 * error is an lc_result's .error; a trap is lc_panic, which names the call
 * and ends the process.
 *
 *   A NULL map, func,          Undefined: each is declared nonnull. A
 *   predicate, added, find's   value to set, remove's value, next's value,
 *   value, next's key or       user_data, context and value_free may be
 *   length, or a NULL key for  NULL.
 *   create_keyed
 *   A NULL key of length 0     Defined: the empty key, as any pointer with
 *                              length 0 is, in every function that takes
 *                              a key; key is not declared nonnull.
 *   A NULL key of a length     set, insert: LC_ERR_INVAL, with no byte
 *   above 0                    read; the map is as it was. find, contains,
 *                              remove: false, with *value NULL, reading
 *                              nothing.
 *   Flags the map does not     The make functions: a trap, naming the call.
 *   know, any but
 *   LD_KEYS_BORROWED
 *   A key longer than          set, insert: LC_ERR_INVAL, with none of its
 *   LD_BYTEMAP_KEY_MAX, or     bytes read; the map is as it was. find,
 *   whose bytes would run      contains, remove: false, as the map holds
 *   past the end of the        no such key.
 *   address space
 *   A size that does not fit   set, insert of a key the map does not hold,
 *                              reserve: LC_ERR_NOMEM, when the table it
 *                              would need, in slots or in bytes, does not
 *                              fit in a size_t, past a limit or not; the
 *                              map is as it was.
 *   Past a limit               set, insert of a key the map does not hold:
 *                              LC_ERR_NOSPC, when the map would hold more
 *                              entries than max_count, or more bytes, its
 *                              table, grown or not, and its keys' copies,
 *                              the new one's among them, than max_bytes.
 *                              reserve: LC_ERR_NOSPC, when the entries it
 *                              would make room for are more than
 *                              max_count, or its table and the keys'
 *                              copies more bytes than max_bytes. The map
 *                              is as it was, and nothing allocated.
 *                              set_limits: LC_ERR_NOSPC, when the map holds
 *                              more than the new limits allow.
 *   A limit of 0               set_limits: LC_ERR_INVAL. The make functions
 *                              of _with: a map whose sets and inserts of a
 *                              key it does not hold, and reserves of more
 *                              than 0, say LC_ERR_INVAL, until set_limits
 *                              gives it limits.
 *   No memory                  set, insert of a key the map does not hold,
 *                              reserve: LC_ERR_NOMEM, when the allocator
 *                              cannot give the key's copy or the table; the
 *                              map is as it was, and holds no block more.
 *                              shrink: LC_ERR_NOMEM, when it cannot give
 *                              the smaller table. A rekey's table: none;
 *                              the rekey is skipped, and the call succeeds.
 *   An allocator that is none  The make functions of _with keep it. The
 *   of lightc's, as a zeroed   first call that allocates or frees through
 *   one                        it stops the program, in lightc, by a trap;
 *                              check traps on it, naming it.
 *   No key from the kernel     set, insert, reserve, on a map of
 *                              ld_bytemap_create with no table yet:
 *                              lc_random_bytes's error; the map is as it
 *                              was. A rekey's key: none; the rekey is
 *                              skipped, and the call succeeds.
 *   A key the map does not     find and remove: false, with *value NULL.
 *   hold                       contains: false.
 *   Borrowed bytes freed or    Undefined, as the promise above says;
 *   changed while the map      ld_bytemap_check traps on a key whose bytes
 *   holds their key            changed, as their hash is then not the
 *                              entry's, and reads them to see it.
 *   A change during a pass,    A trap, as "Passes" above says.
 *   a cursor misused
 *   A broken map, such as a    check: a trap, which names the invariant
 *   count that is not the      that broke. Each pass: a trap, naming its
 *   number of entries          function, when the generation moved during
 *                              it. The other functions do not look for
 *                              one: undefined. In a build with LD_PARANOID
 *                              each that may change the map checks it as
 *                              it returns, and traps so.
 *   Threads                    One thread at a time, or any number that
 *                              only read, with find, contains, count and
 *                              check; iterate, next and stop are no read,
 *                              as they record their pass in the map. Calls
 *                              that overlap otherwise are a data race:
 *                              undefined, and not detected.
 *   After destroy              Empty, as ld_bytemap_create_with makes it,
 *                              with the same allocator, limits and flags:
 *                              it may be used, and destroyed, again.
 *   Never made                 Undefined.
 *
 * Promises, for each function: whether it calls the map's allocator,
 * which system calls it may make, whether a signal handler and the child
 * of a raw clone may call it, and which threads may.
 *
 *                  Allocator     System calls      Handler, clone  Threads
 *   create, and    no            trap              yes             any
 *   its _with
 *   create_keyed,  no            trap              yes             any
 *   and its _with
 *   destroy        frees         alloc, trap       alloc           one
 *   set, insert    copies,       alloc, getrandom, no              one
 *                  grows, rekeys trap
 *   reserve        grows, rekeys alloc, getrandom, no              one
 *                                trap
 *   find           no            none              yes             readers
 *   contains       no            none              yes             readers
 *   count          no            none              yes             readers
 *   remove         frees         alloc, trap       alloc           one
 *   iterate        no            trap              yes, as func    one
 *   remove_if      frees         alloc, trap       alloc           one
 *   clear          frees         alloc, trap       alloc           one
 *   next, stop     no            trap              yes             one
 *   shrink         shrinks,      alloc, getrandom, no              one
 *                  rekeys        trap
 *   set_limits     no            P                 yes             one
 *   check          no            trap              yes             readers
 *
 *   frees      lc_allocator_free, in a map of copied keys: of the key's
 *              copy in remove, when the map holds the key, of those of
 *              the keys removed in remove_if and clear, and of every
 *              key's copy in destroy; and of the table in destroy. A map
 *              of borrowed keys frees only its table.
 *   copies     a set or an insert of a key the map does not hold allocates
 *              its copy, in a map of copied keys; else no call of the
 *              allocator for the key.
 *   grows      a set or an insert of a key the map does not hold allocates
 *              a table of twice the slots, or the first, of 16, and frees
 *              the old, when one more entry would fill more than 3/4 of
 *              the slots; a reserve, the table that holds the n more, when
 *              the one it has does not.
 *   rekeys     a map of ld_bytemap_create allocates a second table of its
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
 *              a buffer that nothing else uses meanwhile.
 *   getrandom  lc_random_bytes's, in a map of ld_bytemap_create: at the
 *              call that allocates its first table, after create or
 *              destroy, and at a rekey. A program that installs a seccomp
 *              filter after making such maps must let them call it: where
 *              the filter refuses it with an error, a call that needs the
 *              map's first key fails with that error, and a rekey is
 *              skipped; where the filter kills the process for it, such a
 *              call kills it. A map of ld_bytemap_create_keyed never
 *              calls it, until destroy makes it one of ld_bytemap_create.
 *   trap       lc_panic's, to stop the program: on flags a make function
 *              does not know, on a change a pass does not allow, on a
 *              generation that moved in a pass, on a cursor misused, on a
 *              broken map in check, and, in a build with LD_PARANOID, in
 *              each function that may change the map, as it checks it on
 *              return. A write to fd 2 and SIGABRT, which a signal handler
 *              and the child of a raw clone may make.
 *   P          a trap, in a build with LD_PARANOID only. Else none.
 *   as func    when the caller's function may be called there too.
 *   one        the one thread that uses the map, while no other call on it
 *              goes on, but those the caller's function makes inside a
 *              pass. The loop of a cursor is that thread's, between the
 *              cursor's calls too.
 *   readers    any number of threads at once, while no function of one
 *              runs on the map.
 *
 * A signal handler is one more caller, as a thread is: one that
 * interrupts a call on the same map makes a call that overlaps it.
 */

/* The most bytes a key may have: 2^32 - 1. A set or an insert of a longer
 * key says LC_ERR_INVAL, and a lookup of one finds nothing. */
#define LD_BYTEMAP_KEY_MAX ((size_t)0xffffffffu)

/* A flag of the make functions: the map copies each key it adds, as it
 * does with no flag. */
#define LD_KEYS_COPIED   0u

/* A flag of the make functions: the map keeps the caller's pointer to each
 * key's bytes, and copies none (Copied keys, or borrowed, above). */
#define LD_KEYS_BORROWED 1u

typedef struct {
    char    *key;       /* the key's bytes: the map's copy, with a NUL after them, or the caller's
                           pointer in a map of borrowed keys; NULL: an empty slot */
    void    *value;     /* the caller's pointer */
    uint64_t hash;      /* SipHash-1-3 of the key's bytes under the map's key: its low bits pick its
                           home slot */
    size_t   length;    /* the key's length in bytes, at most LD_BYTEMAP_KEY_MAX */
} ld_bytemap_entry;

typedef struct {
    ld_bytemap_entry *entries;      /* flat array of entries, or NULL */
    size_t            capacity;     /* total slots: 0, or a power of two of at least 16 */
    size_t            count;        /* occupied slots */
    uint64_t          generation;   /* moves on with each entry added or removed, but the
                                       removal a pass allows, and with each move of the table
                                       by a reserve or a shrink; a new value does not move it */
    size_t            passes;       /* the passes going on over the map, one inside another */
    size_t            pass_slot;    /* the slot of the entry the one pass of iterate gave its
                                       function, or of a cursor gave last, or SIZE_MAX: none,
                                       or it was removed */
    size_t            longest;      /* no entry lies more slots past its home slot: the most any
                                       did since the table was filled, by a growth, a reserve,
                                       a shrink or a rekey, or emptied, by clear; 0 with no
                                       table */
    uint8_t           hash_key[16]; /* the SipHash key when keyed, else zeros */
    bool              keyed;        /* hash_key is the map's key; always so with entries */
    bool              clearing;     /* clear's pass is going on: no change at all */
    bool              callers_key;  /* hash_key is the caller's, of create_keyed, which the map
                                       never replaces */
    bool              rekey_spent;  /* the table passed the probe bound or the shift bound, and
                                       had its one rekey, made or skipped */
    uint8_t           rekeys;       /* rekeys made since the map was made, destroyed or shrunk */
    uint8_t           rekeys_skipped; /* rekeys the bounds called for and the map did not make,
                                       since it was made, destroyed or shrunk */
    bool              borrowed;     /* made with LD_KEYS_BORROWED: the keys are the caller's */
    lc_allocator      allocator;    /* where the table and the keys' copies come from: the one
                                       the map was made with */
    size_t            max_count;    /* the limit on the entries, or LD_NO_LIMIT */
    size_t            max_bytes;    /* the limit on the table's bytes and the keys' copies', or
                                       LD_NO_LIMIT */
    size_t            key_bytes;    /* the bytes of the keys' copies: each key's length and its
                                       NUL; 0 in a map of borrowed keys */
} ld_bytemap;

/* A pass of ld_bytemap_next over a map, which the caller's loop runs. A
 * cursor all zero, as `ld_bytemap_cursor cursor = {};` makes it, has begun
 * none. Its fields are the map's to write: a program writes them only by
 * zeroing the cursor before its first ld_bytemap_next. It is 40 bytes on
 * x86_64 and aarch64, and holds no memory: it needs no destroy, only
 * ld_bytemap_stop when its loop ends before ld_bytemap_next says false. */
typedef struct {
    const ld_bytemap *map;        /* the map of its pass, from the ld_bytemap_next that began it */
    size_t            start;      /* the empty slot the pass began after, and ends at */
    size_t            slot;       /* the slot of the entry ld_bytemap_next gave last */
    uint64_t          generation; /* the map's when the pass began, which it checks at each call */
    uint32_t          phase;      /* none begun, going on alone or inside another pass, or over */
} ld_bytemap_cursor;

/*
 * An empty map, which takes its key from the kernel's random pool, with
 * lc_random_bytes, at its first call that allocates a table, and copies
 * its keys, or borrows them with LD_KEYS_BORROWED in flags. Its table and
 * keys' copies will come from lightc's heap, with no limits: it is
 * ld_bytemap_create_with of lc_allocator_heap(), LD_LIMITS_NONE and flags,
 * so a program that calls it links the heap. It allocates nothing and
 * makes no system call, and it cannot fail; flags it does not know stop
 * the program with lc_panic.
 */
ld_bytemap ld_bytemap_create(unsigned flags);

/* An empty map as ld_bytemap_create makes it, whose table and keys'
 * copies will come from allocator, one of lightc's
 * (<lightc/allocator.h>), which the map keeps: an arena or a buffer must
 * outlive the map. It holds limits, max_count and max_bytes, each
 * LD_NO_LIMIT for none (Limits, above). It allocates nothing and makes no
 * system call, and it cannot fail: an allocator that is none of lightc's
 * gives a map whose first allocation traps, and a limit of 0 one whose
 * sets of a new key say LC_ERR_INVAL. Flags it does not know stop the
 * program with lc_panic. */
ld_bytemap ld_bytemap_create_with(lc_allocator allocator, ld_limits limits, unsigned flags);

/*
 * An empty map that hashes with the caller's 16-byte key, which it copies:
 * for tests that must place keys the same way on every run, and for
 * programs that cannot make the getrandom system call, as under a seccomp
 * filter. The map never replaces the key: where a map of
 * ld_bytemap_create would rekey, it only notes that it passed a bound, so
 * one who knows the key can make each of its operations cost up to the
 * whole table. Give each map a key of its own, as secret and as random as
 * one of lc_random_bytes: two maps of the same key place the same keys
 * alike, so copying one into the other by iterating it fills the second's
 * table from one end. Once ld_bytemap_destroy has made it empty, it is a
 * map of ld_bytemap_create.
 *
 * Its table and keys' copies come from lightc's heap, with no limits: it
 * is ld_bytemap_create_keyed_with of lc_allocator_heap(), LD_LIMITS_NONE
 * and flags. It allocates nothing and makes no system call, and it cannot
 * fail; flags it does not know stop the program with lc_panic. A NULL key
 * is undefined.
 */
[[gnu::nonnull(1)]]
ld_bytemap ld_bytemap_create_keyed(const uint8_t key[16], unsigned flags);

/* An empty map as ld_bytemap_create_keyed makes it, with the caller's
 * 16-byte key, whose table and keys' copies will come from allocator, and
 * which holds limits, as ld_bytemap_create_with says. It allocates nothing
 * and makes no system call, and it cannot fail; flags it does not know
 * stop the program with lc_panic. A NULL key is undefined. */
[[gnu::nonnull(1)]]
ld_bytemap ld_bytemap_create_keyed_with(const uint8_t key[16], lc_allocator allocator, ld_limits limits,
                                        unsigned flags);

/*
 * Free the map's table and its keys' copies, to its allocator, and wipe
 * its key, with stores that the compiler keeps. A map of borrowed keys
 * frees, writes and wipes none of its keys' bytes. The map is then empty,
 * as ld_bytemap_create_with makes it, with the same allocator, limits and
 * flags: its next call that allocates a table takes a new key from the
 * kernel's random pool, even when ld_bytemap_create_keyed made it. It
 * makes no system call but the allocator's and lc_panic's. Inside a pass
 * over the map it stops the program with lc_panic, and frees nothing. A
 * NULL map is undefined.
 */
[[gnu::nonnull(1)]]
void ld_bytemap_destroy(ld_bytemap *map);

/*
 * Map the length bytes at key to value: give a key the map holds a new
 * value, or add a key it does not hold.
 *
 * A key the map holds keeps its entry and its place: set replaces the
 * value, and, in a map of borrowed keys, the pointer to the key's bytes,
 * with key. It copies nothing, allocates nothing, grows nothing and moves
 * no entry, so it cannot fail, and the passes of iterate, remove_if and a
 * cursor allow it.
 *
 * A key the map does not hold is copied, in a map of copied keys, and may
 * first make the map allocate a larger table, when one more entry would
 * fill more than 3/4 of the slots, both from the map's allocator, when the
 * map would then hold no more than its limits allow. A map of
 * ld_bytemap_create with no table yet also takes its key, with
 * lc_random_bytes. When the new entry passes the probe bound or the shift
 * bound, a map of ld_bytemap_create rekeys, as "Hostile input" above says;
 * a rekey that cannot be done is skipped, and the set succeeds all the
 * same.
 *
 * Returns error 0, or:
 *
 *   LC_ERR_INVAL  length is more than LD_BYTEMAP_KEY_MAX, or the bytes would
 *                 run past the end of the address space; or a limit of the
 *                 map is 0
 *   LC_ERR_NOSPC  the map would hold more entries than max_count, or more
 *                 bytes, its table and its keys' copies, than max_bytes
 *   LC_ERR_NOMEM  the allocator could not give the key's copy or the larger
 *                 table, or the larger table's size does not fit in a size_t
 *   lc_random_bytes's error, as LC_ERR_PERM or LC_ERR_NOSYS when a seccomp
 *                 filter refuses getrandom
 *
 * On an error the map is as it was: the same table, keys and values, no
 * key taken, and each block it allocated for the set freed. Inside a pass,
 * a set of a key the map does not hold stops the program with lc_panic,
 * and changes nothing, and so does a set of any key inside clear's pass.
 * A key of length 0 is the empty key, whatever its pointer, NULL included;
 * a NULL key of a length above 0 gets LC_ERR_INVAL, with nothing read and
 * the map as it was. A NULL map is undefined; value may be NULL.
 */
[[nodiscard, gnu::nonnull(1)]]
lc_result ld_bytemap_set(ld_bytemap *map, const void *key, size_t length, void *value);

/*
 * Find the length bytes at key in the map, or add them: value = where the
 * key's value lives, a void ** in the map's table, and *added = whether it
 * added the key, with one hash and one probe. A key it adds has the value
 * NULL, which the caller fills in through the place given; a key it finds
 * keeps its entry, its value and, in a map of borrowed keys, the pointer
 * it holds, and the call changes nothing. The place is good until the next
 * call that may add, remove or move an entry (Values, above).
 *
 * A key the map does not hold is added as ld_bytemap_set adds it, with
 * the same allocations, limits, rekey and errors; on an error the map is
 * as it was, value is NULL and *added false. An insert that finds its key
 * cannot fail, and the passes of iterate, remove_if and a cursor allow it;
 * one that would add its key inside a pass, and any inside clear's pass,
 * stops the program with lc_panic, and changes nothing. A key of length 0
 * is the empty key, whatever its pointer, NULL included; a NULL key of a
 * length above 0 gets LC_ERR_INVAL, with *added false, nothing read and
 * the map as it was. A NULL map or added is undefined.
 */
[[nodiscard, gnu::nonnull(1, 4)]]
lc_result_ptr ld_bytemap_insert(ld_bytemap *map, const void *key, size_t length, bool *added);

/*
 * Look the length bytes at key up: true, with the value the map holds for
 * them, NULL or not, in *value, when the map holds the key; false, with
 * NULL in *value, when it does not, as for a key longer than
 * LD_BYTEMAP_KEY_MAX, or a NULL key of a length above 0, whose bytes it
 * does not read. A key of length 0 is the empty key, whatever its
 * pointer, NULL included. It allocates nothing and makes no system call.
 * A NULL map or value is undefined.
 */
[[nodiscard, gnu::nonnull(1, 4)]]
bool ld_bytemap_find(const ld_bytemap *map, const void *key, size_t length, void **value);

/* Whether the map holds the length bytes at key, whatever its value:
 * false for a NULL key of a length above 0, with nothing read; a key of
 * length 0 is the empty key, whatever its pointer, NULL included. It
 * allocates nothing and makes no system call. A NULL map is undefined. */
[[gnu::nonnull(1)]]
bool ld_bytemap_contains(const ld_bytemap *map, const void *key, size_t length);

/*
 * Remove the length bytes at key, and free the map's copy of them, in a
 * map of copied keys: true, with the value the map held for them in
 * *value, when the map held the key; false, with NULL in *value, when it
 * did not, and then it changes nothing. value may be NULL, when the
 * caller needs no value: then it writes none.
 *
 * Inside a pass, iterate's function may remove the key it was given, and
 * a cursor's loop the key next gave last, when that pass is the only one
 * going on; removing any other key the map holds inside a pass stops the
 * program with lc_panic, and removes nothing. It allocates nothing, and
 * makes no system call but the allocator's and lc_panic's. A key of
 * length 0 is the empty key, whatever its pointer, NULL included; a NULL
 * key of a length above 0 is no key the map holds: false, with nothing
 * read. A NULL map is undefined. value is checked for NULL, so it is not
 * declared nonnull.
 */
[[gnu::nonnull(1)]]
bool ld_bytemap_remove(ld_bytemap *map, const void *key, size_t length, void **value);

/* Get number of entries. A NULL map is undefined. */
[[gnu::nonnull(1)]]
size_t ld_bytemap_count(const ld_bytemap *map);

/*
 * Make room for n entries more than the map holds: grow the table, now,
 * to the smallest one, a power of two of at least 16 slots, that holds
 * them no more than 3/4 full, when the one it has does not. A set or an
 * insert of a key the map does not hold then grows nothing until the map
 * holds more than that, as "Reserve" above says, with what it still does.
 * n of 0, and a table that holds the n more already, change nothing.
 *
 * Each entry moves to the new table by the hash it holds, with no key
 * hashed again, and the new table has a rekey of its own, not spent, as a
 * growth's does. A map of ld_bytemap_create with no table yet takes its
 * key, with lc_random_bytes.
 *
 * Returns error 0, or LC_ERR_INVAL when a limit of the map is 0;
 * LC_ERR_NOSPC when the count and n are more than max_count, or the new
 * table and the keys' copies more bytes than max_bytes; LC_ERR_NOMEM when
 * the count and n, or the new table's size, do not fit in a size_t, or the
 * allocator cannot give the table; or lc_random_bytes's error. The map is
 * then as it was. Inside a pass over the map it stops the program with
 * lc_panic, and changes nothing, as it moves every entry. It holds the old
 * table and the new at once, and takes time in proportion to both. A NULL
 * map is undefined.
 */
[[nodiscard, gnu::nonnull(1)]]
lc_result ld_bytemap_reserve(ld_bytemap *map, size_t n);

/*
 * Call func(key, length, value, user_data) for each entry the map holds
 * when the pass starts, once each, until func returns false. key is the
 * pointer the map holds: its copy, or the caller's of a map of borrowed
 * keys. The order is that of the slots, from the one after the table's
 * first empty slot.
 *
 * func may remove the key it was given, with ld_bytemap_remove, which
 * frees the map's copy, so func must not use key after it: the pass then
 * still gives every other entry it started with once, and none twice. It
 * may give any key the map holds a new value, with ld_bytemap_set, or have
 * ld_bytemap_insert find one: an entry the pass has not reached yet is
 * then given with its new value. Any other change stops the program
 * (Passes, above). It allocates nothing and makes no system call but
 * lc_panic's, and takes time in proportion to the table's capacity. A NULL
 * map or func is undefined; user_data may be NULL.
 */
[[gnu::nonnull(1, 2)]]
void ld_bytemap_iterate(ld_bytemap *map,
                        bool (*func)(const void *key, size_t length, void *value, void *user_data),
                        void *user_data);

/*
 * Remove each entry for which predicate(key, length, value, context)
 * returns true, and return how many it removed. predicate is given each
 * entry the map holds when the call starts, once each, in the order
 * ld_bytemap_iterate would give them. key is the pointer the map holds,
 * whose copy the map frees once predicate returns true, so predicate must
 * not keep it; value is the caller's, which predicate may free before it
 * returns true, as the map then forgets it. predicate may give a key the
 * map holds a new value, with ld_bytemap_set; any other change stops the
 * program with lc_panic, as does a call inside another pass over the map.
 * The map keeps its table and its key. It allocates nothing, makes no
 * system call but the allocator's and lc_panic's, and takes time in
 * proportion to the table's capacity. A NULL map or predicate is
 * undefined; context may be NULL.
 */
[[gnu::nonnull(1, 2)]]
size_t ld_bytemap_remove_if(ld_bytemap *map,
                            bool (*predicate)(const void *key, size_t length, void *value, void *context),
                            void *context);

/*
 * Remove every entry: call value_free(value) once for each entry, NULL
 * values too, when value_free is not NULL, before any entry is removed,
 * then free each copied key. The map keeps its table, its slots all
 * empty, and its key, so the sets that follow allocate no table until it
 * fills again and take no new key; the table keeps its rekey, spent or
 * not. The call is a pass that allows no change, not even a new value, as
 * value_free would then never be given it; a change stops the program
 * with lc_panic, as does a call inside another pass over the map. It
 * allocates nothing, makes no system call but the allocator's and
 * lc_panic's, and takes time in proportion to the table's capacity. A
 * NULL map is undefined; value_free may be NULL, which it checks, so it is
 * not declared nonnull.
 */
[[gnu::nonnull(1)]]
void ld_bytemap_clear(ld_bytemap *map, void (*value_free)(void *value));

/*
 * The next entry of the cursor's pass over the map: true, with the
 * pointer the map holds for its key in *key (for the empty key in a map
 * of borrowed keys, the library's, as "Copied keys, or borrowed" says), its length in *length and
 * its value in *value, or false, with NULL, 0 and NULL, once every entry
 * the map held when the pass began has been given, once each, in the
 * order ld_bytemap_iterate would give them:
 *
 *   ld_bytemap_cursor cursor = {};
 *   const void *key;
 *   size_t length;
 *   void *value;
 *   while (ld_bytemap_next(&map, &cursor, &key, &length, &value)) {
 *       if (done(key, length, value)) { ld_bytemap_stop(&map, &cursor); break; }
 *   }
 *
 * The cursor's first call begins its pass, and the call that says false
 * ends it, as does ld_bytemap_stop; meanwhile the loop may do what
 * ld_bytemap_iterate's function may, the removal of the key next gave
 * last among it, when no other pass is going on. Over an empty map the
 * first call says false and begins no pass; a cursor whose pass is over
 * says false again at each call, with no trap. Each call checks that the
 * cursor's pass is over this map, that the map was not made again during
 * it, and that its generation has not moved, and stops the program with
 * lc_panic, naming ld_bytemap_next, when one does not hold. It allocates
 * nothing and makes no system call but lc_panic's; over a whole pass it
 * reads each slot once. A NULL map, cursor, key or length is undefined;
 * value may be NULL.
 */
[[nodiscard, gnu::nonnull(1, 2, 3, 4)]]
bool ld_bytemap_next(ld_bytemap *map, ld_bytemap_cursor *cursor, const void **key, size_t *length, void **value);

/*
 * End the cursor's pass before ld_bytemap_next has said false, as a loop
 * left early must. On a cursor that has begun no pass, or whose pass is
 * over, it only marks the cursor over. It checks the cursor as
 * ld_bytemap_next does, and stops the program with lc_panic, naming
 * ld_bytemap_stop, as that would. O(1); it allocates nothing and makes no
 * system call but lc_panic's. A NULL map or cursor is undefined.
 */
[[gnu::nonnull(1, 2)]]
void ld_bytemap_stop(ld_bytemap *map, ld_bytemap_cursor *cursor);

/*
 * Give the table back down to the smallest one that holds the map's
 * entries, no more than 3/4 full, a power of two of at least 16 slots, or
 * none when the map holds no entry; nothing when no smaller table would
 * do. Each entry moves by the hash it holds, under the map's key, which it
 * keeps. The new table has its own rekey, which it spends at once when it
 * passes a bound, as a set would. The rekeys made and skipped are counted
 * anew from the shrink. Pointers to the map's copies of its keys stay
 * good; the order of a pass changes.
 *
 * Returns error 0, or LC_ERR_NOMEM when the allocator cannot give the
 * smaller table; the map is then as it was. Inside a pass over the map it
 * stops the program with lc_panic, and changes nothing. Over an arena or a
 * buffer the old table stays until it is reset, so there a shrink takes
 * more memory, not less. A NULL map is undefined.
 */
[[nodiscard, gnu::nonnull(1)]]
lc_result ld_bytemap_shrink(ld_bytemap *map);

/*
 * Give the map new limits, max_count and max_bytes, each LD_NO_LIMIT for
 * none (Limits, above). The map changes nothing else, so any pass allows
 * it. error = LC_ERR_INVAL when either limit is 0; LC_ERR_NOSPC when the
 * map holds more than they allow, more entries than max_count, or more
 * bytes, its table and its keys' copies, than max_bytes, as a table left
 * large by removals or a reserve may: ld_bytemap_shrink first gives it
 * back. The limits are then as they were. O(1); it allocates nothing and
 * makes no system call. A NULL map is undefined.
 */
[[nodiscard, gnu::nonnull(1)]]
lc_result ld_bytemap_set_limits(ld_bytemap *map, ld_limits limits);

/*
 * Check the map's invariants: return when each holds, and stop the
 * program with lc_panic, naming ld_bytemap_check and the invariant that
 * does not, when one does not. They are those of ld_hashmap_check, in the
 * same order (<lightdata/hashmap.h>), with ld_bytemap_ for ld_hashmap_,
 * but for what each says of a key's bytes:
 *
 *   - Each entry's length is at most LD_BYTEMAP_KEY_MAX. In a map of
 *     copied keys, the lengths and their NULs sum to the bytes of the
 *     keys' copies before any key's bytes are read, so a length broken
 *     alone is caught without a read past its copy, and each copy has its
 *     NUL after its length bytes. A map of borrowed keys counts no bytes
 *     of copies, and its keys are the caller's bytes, which need no NUL.
 *   - Each entry's hash is SipHash-1-3 of its key's bytes, under the map's
 *     key: in a map of borrowed keys too, whose bytes it reads, as a rekey
 *     does, so it traps on a key whose bytes the caller changed, and reads
 *     them, which it may not do, if the caller freed them.
 *
 * It does not look for two entries of one key, nor at the generation. It
 * takes time in proportion to the capacity and to the keys' lengths,
 * allocates nothing, changes nothing and makes no system call but
 * lc_panic's. It may be called whenever ld_bytemap_count may, and inside
 * a pass by the caller's function. A build with LD_PARANOID defined calls
 * it as each function that may change the map returns, inside a pass too.
 * A NULL map is undefined.
 */
[[gnu::nonnull(1)]]
void ld_bytemap_check(const ld_bytemap *map);

#endif
