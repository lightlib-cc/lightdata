#ifndef LIGHTDATA_LIST_H
#define LIGHTDATA_LIST_H

#include <lightc/types.h>
#include <lightdata/version.h>

/*
 * Intrusive doubly-linked list — zero allocation for list operations.
 * The list node is embedded directly in the user's struct.
 * No heap allocation for push/remove — just pointer manipulation.
 *
 *   typedef struct {
 *       int value;
 *       ld_list_node node;  // embed this in your struct
 *   } my_item;
 *
 *   ld_list list;
 *   ld_list_init(&list);
 *   my_item item = { .value = 42 };  // node zeroed: not linked
 *   ld_list_push_back(&list, &item.node);
 *
 *   // Iterate:
 *   ld_list_node *n;
 *   ld_list_for_each(n, &list) {
 *       my_item *it = ld_list_entry(n, my_item, node);
 *       // use it->value
 *   }
 *
 * Nodes. A node is linked while it is in a list, and not linked when both
 * its links are NULL: as ld_list_node_init sets them, as a zeroed node has
 * them, and as a remove or a pop leaves them. A node is set up by
 * ld_list_node_init, or zeroed, before its first push, and a push, or an
 * insert before or after a node of the list, takes only a node that is
 * not linked. Once a remove or a pop has taken it out, it may be pushed
 * again, into this list or another. A splice moves every node of one list
 * into another, which they are then linked in.
 *
 * Checks. The links live in the caller's memory, where a stray write can
 * reach them, so each call that writes through a link checks it first. A
 * push checks that the node is not linked, and that the node it links
 * next to links back to the list's head; a remove and a pop, that the
 * node's previous node and next node both link back to it; and a remove,
 * where it can tell, that the node is in the list it was given. An insert
 * checks the node as a push does, and its position as a remove checks the
 * node it removes; a splice checks that the first and last nodes of the
 * list it moves link back to that list's head, and its position as an
 * insert does. When a check fails, the call stops the program with
 * lc_panic, which names the call, before it writes anything.
 *
 * Copies. A list must not be copied or moved once initialized: its head
 * links to itself, or to its first and last nodes, which link back to it,
 * so a copy's head links to the original's head, or to its nodes, none of
 * which links back to the copy. A push on a copy traps, as the node it
 * would link next to does not link back to the copy's head, and so does a
 * pop on a copy that has nodes; a remove from a copy traps where one from
 * a list the node is not in does. Anything else on a copy is undefined: a
 * pass over one takes the original's head for a node. To move a list,
 * make one at the new place with ld_list_init, and pop each node from the
 * old one and push it onto the new.
 *
 * The fields of both structs are the list's own: a program writes them
 * only by zeroing a node before its first push, and reads them only
 * through these functions and macros. ld_list_check finds what a stray
 * write into them breaks, as far as a walk of the list can tell.
 *
 * Hostile input. The list allocates nothing, has no key and compares no
 * nodes: each function takes O(1) time, whatever the nodes hold, a
 * splice of any number of nodes among them, but
 * check, which takes O(count) and walks no further, whatever the links
 * say; a pass of ld_list_for_each or ld_list_for_each_safe takes O(count)
 * steps and its body's. Nothing in the list is a limit: it holds every
 * node the program links, in memory the program owns, so a program that
 * links a node for each thing input brings bounds their number itself.
 * It takes no limits, as the array, the map and the ring buffer do
 * (<lightdata/limits.h>): it holds nothing of an allocator's, so it has
 * no bytes to bound, and the memory of each node it links is taken
 * already, so a limit on the count at the link would refuse a node only
 * once its memory is spent. The bound belongs where the program allocates
 * a node, which may look at ld_list_count first; and no push, insert or
 * splice can fail.
 * Input reaches the links only through a mistake of the program, such as
 * a write past the end of a buffer beside a node: each push, insert,
 * splice, remove and pop checks the links it writes through (Checks,
 * above), and stops the
 * program at one that does not point back, rather than write where it
 * leads. The two macros of a pass check nothing: they follow the links as
 * they are, and ld_list_check is the walk that checks them.
 *
 * Misuse, and the answer each function gives it, the same in every build
 * but for what LD_PARANOID adds; README.md's "Misuse" gives the rule. No
 * function allocates, so none fails, and none makes a system call but to
 * trap: a trap is lc_panic's, which names the call and ends the process,
 * before the call writes anything.
 *
 *   A NULL list or node        Undefined: each is declared nonnull.
 *   An empty list              pop_front, pop_back, front and back: NULL.
 *   A node pushed or inserted  A trap.
 *   while it is linked, in
 *   this list or another
 *   A node pushed before it    A trap, as for a node linked, unless both
 *   was ever initialized       its links happen to be NULL.
 *   A node removed that is     Nothing happens, when both its links are
 *   not linked                 NULL; a trap, when only one is. A node
 *                              never initialized: undefined, as the
 *                              remove reads where its links lead before
 *                              it finds that they do not point back.
 *   A node removed from a      A trap, where the list can tell: when the
 *   list it is not in          node is neither the list's first nor its
 *                              last, and the list, or the node's own
 *                              list, has fewer than 3 nodes; and the
 *                              list's own head. Else undefined: when both
 *                              lists have 3 nodes or more, the list cannot
 *                              tell without a walk.
 *   A position of insert or    A trap, when it is not linked, when it is
 *   splice not in the list     the list's own head, and, where the list
 *                              can tell, when it is not in the list, as
 *                              for a node removed from a list it is not
 *                              in; and for splice, when it is the first
 *                              or the last node of the list spliced. Else
 *                              undefined.
 *   A list spliced into        A trap.
 *   itself
 *   A link that does not       A trap, before a push, an insert, a
 *   point back (corruption)    splice, a remove or a pop writes through
 *                              it.
 *   A list copied or moved     A trap at a push on the copy, at a pop on
 *   once initialized           it when it has nodes (Copies, above), at a
 *                              splice of it when it has nodes, or into it
 *                              at its back, and at a check of it. The
 *                              rest is undefined.
 *   A broken list, such as a   check: a trap, which names the invariant
 *   count that is not the      that broke. pop_front and pop_back: a
 *   number of nodes            trap, when the count says the list has
 *                              nodes and its head links to itself. The
 *                              rest is not looked for: undefined. In a
 *                              build with LD_PARANOID each function that
 *                              may change the list checks it as it
 *                              returns, and traps so.
 *   A change during a pass     ld_list_for_each: none may be made:
 *                              undefined. ld_list_for_each_safe: pos may
 *                              be removed; any other change is undefined.
 *   Threads                    One thread at a time, or any number that
 *                              only read, with front, back, is_empty,
 *                              count, check and ld_list_for_each. Calls
 *                              that overlap otherwise are a data race:
 *                              undefined, and not detected.
 *   Never made                 Undefined: ld_list_init makes a list,
 *                              before its first use. A list owns no
 *                              memory, so it has no destroy.
 *
 * Promises, for each function and macro: whether it calls lightc's heap,
 * which system calls it may make, whether a signal handler and the child
 * of a raw clone may call it, and which threads may.
 *
 *                         Heap  System calls  Handler, clone  Threads
 *   init                  no    P             yes             one
 *   node_init             no    none          yes             any, on a
 *                                                             node of its
 *                                                             own
 *   push_front            no    trap          yes             one
 *   push_back             no    trap          yes             one
 *   remove                no    trap          yes             one
 *   pop_front             no    trap          yes             one
 *   pop_back              no    trap          yes             one
 *   insert_before         no    trap          yes             one
 *   insert_after          no    trap          yes             one
 *   splice                no    trap          yes             one
 *   front                 no    none          yes             readers
 *   back                  no    none          yes             readers
 *   is_empty              no    none          yes             readers
 *   count                 no    none          yes             readers
 *   check                 no    trap          yes             readers
 *   ld_list_entry         no    none          yes             any
 *   ld_list_for_each      no    none          yes             readers
 *   ld_list_for_each_safe no    none          yes             readers, or
 *                                                             one when
 *                                                             its body
 *                                                             removes
 *
 *   trap     lc_panic's, to stop the program, on a misuse the table above
 *            answers with a trap, and on a broken list: a write to fd 2
 *            and SIGABRT, which a signal handler and the child of a raw
 *            clone may make. In a build with LD_PARANOID each function
 *            that may change the list checks it as it returns, and may
 *            trap so too.
 *   P        a trap, in a build with LD_PARANOID only. Else none.
 *   one      the one thread that uses the list, while no other call on it
 *            goes on.
 *   readers  any number of threads at once, while no function of one
 *            runs on the list.
 *   any      any thread: node_init on a node that no list holds and no
 *            other thread uses, ld_list_entry on any pointer, as it is
 *            only arithmetic.
 *
 * A signal handler is one more caller, as a thread is: one that
 * interrupts a call on the same list makes a call that overlaps it. The
 * body of a pass is the caller's, and makes the calls it makes.
 */

typedef struct ld_list_node {
    struct ld_list_node *prev;  /* the previous node, or the head; NULL when not linked */
    struct ld_list_node *next;  /* the next node, or the head; NULL when not linked */
} ld_list_node;

typedef struct {
    ld_list_node head;  /* sentinel node: links to itself when empty */
    size_t       count;
} ld_list;

/* Make list empty: its head linked to itself, and its count 0. Once made,
 * a list must not be copied or moved (Copies, above). Making a list again
 * that has nodes leaves their links as they were, though the list no
 * longer holds them: each is set up by ld_list_node_init before its next
 * push. A NULL list is undefined. */
[[gnu::nonnull(1)]]
void ld_list_init(ld_list *list);

/* Make node not linked, both its links NULL, as zeroing it does, ready for
 * its first push. A node in a list is undefined: the list keeps its links
 * to it. A NULL node is undefined. */
[[gnu::nonnull(1)]]
void ld_list_node_init(ld_list_node *node);

/* Push node to the front of list. node must not be linked: a trap when
 * either of its links is not NULL. A trap too, before anything is
 * written, when the list's first node does not link back to its head, as
 * on a copy. A NULL list or node is undefined. */
[[gnu::nonnull(1, 2)]]
void ld_list_push_front(ld_list *list, ld_list_node *node);

/* Push node to the back of list. node must not be linked: a trap when
 * either of its links is not NULL. A trap too, before anything is
 * written, when the list's last node does not link back to its head, as
 * on a copy. A NULL list or node is undefined. */
[[gnu::nonnull(1, 2)]]
void ld_list_push_back(ld_list *list, ld_list_node *node);

/* Remove node from list, the list it is in, and leave it not linked. A
 * node not linked, both its links NULL, is left as it is. Before anything
 * is written, a trap when node is the list's head; when its previous or
 * its next node does not link back to it; and when the list can tell in
 * O(1) that node is not in it: when node is neither its first nor its
 * last node, and list has fewer than 3 nodes, or node's own list has
 * fewer than 3, its neighbours being one node, or linked to each other.
 * A NULL list or node is undefined. */
[[gnu::nonnull(1, 2)]]
void ld_list_remove(ld_list *list, ld_list_node *node);

/* Link node into list just before pos, a node of list, or just after it:
 * the push of a node at a place in the list, in O(1). node must not be
 * linked: a trap when either of its links is not NULL, as for a push.
 * Before anything is written, a trap too when pos is not linked, when it
 * is the list's own head, which is no node of it, when its previous or its
 * next node does not link back to it, and when the list can tell in O(1)
 * that pos is not in it, as ld_list_remove can of its node. To insert at
 * either end, push. A NULL list, pos or node is undefined. */
[[gnu::nonnull(1, 2, 3)]]
void ld_list_insert_before(ld_list *list, ld_list_node *pos, ld_list_node *node);

[[gnu::nonnull(1, 2, 3)]]
void ld_list_insert_after(ld_list *list, ld_list_node *pos, ld_list_node *node);

/*
 * Move every node of other into list, in their order, just before pos, a
 * node of list, or at list's back when pos is NULL; other is then empty,
 * as ld_list_init makes it, and may be used again. It writes four links,
 * whatever the nodes, so it takes O(1) time. ld_list_splice(list,
 * ld_list_front(list), other) puts them at the front, even of an empty
 * list, whose front is NULL.
 *
 * Before anything is written it traps: when other is list; when other's
 * count says it has nodes and its head links to itself; when other's first
 * node or its last does not link back to its head, as on a copy; at the
 * back, when list's last node does not link back to its head; and when
 * pos is not a node list may hold, as for ld_list_insert_before, or is
 * other's first or last node. A pos in the middle of other, when both
 * have 3 nodes or more, it cannot tell: undefined. An empty other moves
 * nothing, and its position is checked all the same. A NULL list or other
 * is undefined; pos may be NULL, which it checks, so it is not declared
 * nonnull.
 */
[[gnu::nonnull(1, 3)]]
void ld_list_splice(ld_list *list, ld_list_node *pos, ld_list *other);

/* Pop from front, and leave the node not linked. Returns NULL if empty.
 * Before anything is written, a trap when the count says the list has
 * nodes and its head links to itself, and when the first node does not
 * link back to the head, or its next node to it. A NULL list is
 * undefined. */
[[gnu::nonnull(1)]]
ld_list_node *ld_list_pop_front(ld_list *list);

/* Pop from back, and leave the node not linked. Returns NULL if empty.
 * Before anything is written, a trap when the count says the list has
 * nodes and its head links to itself, and when the last node does not
 * link back to the head, or its previous node to it. A NULL list is
 * undefined. */
[[gnu::nonnull(1)]]
ld_list_node *ld_list_pop_back(ld_list *list);

/* Get front node (without removing). Returns NULL if empty. A NULL list
 * is undefined. */
[[gnu::nonnull(1)]]
ld_list_node *ld_list_front(const ld_list *list);

/* Get back node (without removing). Returns NULL if empty. A NULL list
 * is undefined. */
[[gnu::nonnull(1)]]
ld_list_node *ld_list_back(const ld_list *list);

/* Is the list empty? A NULL list is undefined. */
[[gnu::nonnull(1)]]
bool ld_list_is_empty(const ld_list *list);

/* Number of elements. A NULL list is undefined. */
[[gnu::nonnull(1)]]
size_t ld_list_count(const ld_list *list);

/*
 * Check the list's links and count: return when they agree, and stop the
 * program with lc_panic, naming ld_list_check and what does not hold, when
 * they do not, as a stray write into a node or the list can make. From
 * the head, count steps forward along each node's next link reach count
 * nodes, none of them the head, the next step comes back to the head, and
 * each node reached links back by its previous link to the node before
 * it: so the walk backward from the head, along the previous links, meets
 * the same nodes the other way round. It stops the program, at the first
 * link that breaks them, when
 *
 *   - a link is NULL, as in a list never made;
 *   - the walk comes back to the head in fewer steps than the count;
 *   - it has not come back after count steps and one more: there are more
 *     nodes than the count, or a link leads out of the list;
 *   - a node does not link back to the node before it, as on a list
 *     copied or moved, whose first node links back to the original's head.
 *
 * It walks no further than the count, or than the first node that does
 * not link back, so a corrupted list cannot make it go on for ever. It
 * cannot see a node's links when they hold the address of memory that is
 * not mapped, which ends the process by SIGSEGV as it reads them.
 *
 * It takes time in proportion to the count, allocates nothing, changes
 * nothing and makes no system call but lc_panic's. It may be called
 * whenever ld_list_for_each may: from the one thread that uses the list,
 * or from any of the threads that only read it. A build with LD_PARANOID
 * defined calls it as each function that may change the list returns, as
 * README.md says. A NULL list is undefined.
 */
[[gnu::nonnull(1)]]
void ld_list_check(const ld_list *list);

/* Get the containing struct from a list node.
 * Usage: ld_list_entry(node_ptr, struct_type, member_name) */
#define ld_list_entry(ptr, type, member) \
    ((type *)((uint8_t *)(ptr) - __builtin_offsetof(type, member)))

/* Iterate over all nodes. */
#define ld_list_for_each(pos, list) \
    for (pos = (list)->head.next; pos != &(list)->head; pos = pos->next)

/* Iterate safely (allows removal during iteration). */
#define ld_list_for_each_safe(pos, tmp, list) \
    for (pos = (list)->head.next, tmp = pos->next; \
         pos != &(list)->head; \
         pos = tmp, tmp = pos->next)

#endif
