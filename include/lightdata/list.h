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
 */

typedef struct ld_list_node {
    struct ld_list_node *prev;
    struct ld_list_node *next;
} ld_list_node;

typedef struct {
    ld_list_node head;  /* sentinel node */
    size_t       count;
} ld_list;

/* Initialize a list. */
void ld_list_init(ld_list *list);

/* Push to front. */
void ld_list_push_front(ld_list *list, ld_list_node *node);

/* Push to back. */
void ld_list_push_back(ld_list *list, ld_list_node *node);

/* Remove a node from whatever list it's in. */
void ld_list_remove(ld_list *list, ld_list_node *node);

/* Pop from front. Returns NULL if empty. */
ld_list_node *ld_list_pop_front(ld_list *list);

/* Pop from back. Returns NULL if empty. */
ld_list_node *ld_list_pop_back(ld_list *list);

/* Get front node (without removing). Returns NULL if empty. */
ld_list_node *ld_list_front(const ld_list *list);

/* Get back node (without removing). Returns NULL if empty. */
ld_list_node *ld_list_back(const ld_list *list);

/* Is the list empty? */
bool ld_list_is_empty(const ld_list *list);

/* Number of elements. */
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
