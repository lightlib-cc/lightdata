#ifndef LIGHTDATA_LIST_H
#define LIGHTDATA_LIST_H

#include <lightc/types.h>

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
 *   my_item item = { .value = 42 };
 *   ld_list_push_back(&list, &item.node);
 *
 *   // Iterate:
 *   ld_list_node *n;
 *   ld_list_for_each(n, &list) {
 *       my_item *it = ld_list_entry(n, my_item, node);
 *       // use it->value
 *   }
 *
 * Misuse, and the answer each function gives it, the same in every build;
 * README.md's "Misuse" gives the rule. No function allocates, so none
 * fails: a misuse is undefined, or, from 0.1.0, a trap, lc_panic's, which
 * names the call and ends the process. An answer after "From 0.1.0" is
 * one that a change before that release makes, in place of the answer
 * before it, which the code gives until then.
 *
 *   A NULL list or node        Undefined: each is declared nonnull.
 *   An empty list              pop_front, pop_back, front and back: NULL.
 *   A node pushed while it is  Undefined. From 0.1.0, a trap.
 *   linked, in this list or
 *   another
 *   A node pushed before it    Allowed: a push sets both its links. From
 *   was ever initialized       0.1.0, a node must be zeroed, or set up by
 *                              ld_list_node_init, before its first push.
 *   A node removed that is     Nothing happens, when both its links are
 *   not linked                 NULL, as a remove leaves them; else
 *                              undefined.
 *   A node removed from a      Undefined. From 0.1.0, a trap, where the
 *   list it is not in          list can tell.
 *   A link that does not       Not looked for: undefined. From 0.1.0, a
 *   point back (corruption)    trap, before a push or a remove writes
 *                              through it.
 *   A list copied or moved     Undefined. From 0.1.0, its next push traps.
 *   once initialized
 *   A change during a pass     ld_list_for_each: none may be made:
 *                              undefined. ld_list_for_each_safe: pos may
 *                              be removed; any other change is undefined.
 *   Threads                    One thread at a time, or any number that
 *                              only read, with front, back, is_empty,
 *                              count and ld_list_for_each. Calls that
 *                              overlap otherwise are a data race:
 *                              undefined, and not detected.
 *   Never made                 Undefined: ld_list_init makes a list,
 *                              before its first use. A list owns no
 *                              memory, so it has no destroy.
 */

typedef struct ld_list_node {
    struct ld_list_node *prev;
    struct ld_list_node *next;
} ld_list_node;

typedef struct {
    ld_list_node head;  /* sentinel node */
    size_t       count;
} ld_list;

/* Initialize a list. A NULL list is undefined. */
[[gnu::nonnull(1)]]
void ld_list_init(ld_list *list);

/* Push to front. A NULL list or node is undefined. */
[[gnu::nonnull(1, 2)]]
void ld_list_push_front(ld_list *list, ld_list_node *node);

/* Push to back. A NULL list or node is undefined. */
[[gnu::nonnull(1, 2)]]
void ld_list_push_back(ld_list *list, ld_list_node *node);

/* Remove a node from whatever list it's in. A NULL list or node is
 * undefined. */
[[gnu::nonnull(1, 2)]]
void ld_list_remove(ld_list *list, ld_list_node *node);

/* Pop from front. Returns NULL if empty. A NULL list is undefined. */
[[gnu::nonnull(1)]]
ld_list_node *ld_list_pop_front(ld_list *list);

/* Pop from back. Returns NULL if empty. A NULL list is undefined. */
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
