/*
 * model_list — ld_list against a plain model.
 *
 * Two lists, A and B, share a pool of POOL nodes, each embedded in an item
 * of the target's, between two words that no call may write. The model
 * says where each node is: in A or in B, and at which place, as an array
 * of the pool's indexes for each list, in order; or out of both, either
 * not linked, both its links NULL, or with links a call has not set up,
 * which only ld_list_node_init or zeroing it make usable again: a node
 * never initialized, as half the pool starts, its links bytes of a
 * pattern, and a node that a list held when ld_list_init made the list
 * again, which the header says keeps its links as they were. It shares
 * no code with ld_list. The input is a list of operations, each run on
 * both:
 *
 *   PUSH_FRONT, PUSH_BACK  ld_list_push_front and ld_list_push_back of a
 *                     node not linked, onto A or B, as the input says: the
 *                     node the input names, or the first after it that is
 *                     not linked, or none, when no node is
 *   REMOVE            ld_list_remove of a node from the list that holds
 *                     it; or of a node not linked, from A or B, which
 *                     changes nothing
 *   POP_FRONT, POP_BACK  ld_list_pop_front and ld_list_pop_back of A or B:
 *                     NULL when it is empty, else its first or last node,
 *                     not linked once popped
 *   NODE_INIT         ld_list_node_init of a node no list holds
 *   ZERO              the bytes of such a node set to 0, as the header
 *                     says a node may be made ready
 *   INIT              ld_list_init of A or B again: empty, and the nodes
 *                     it held keep their links, out of both lists
 *   REMOVE_SAFE       a pass of ld_list_for_each_safe over A or B whose
 *                     body removes the node it is given when the input
 *                     says so, the one change the header allows there,
 *                     and checks the list after each removal: the pass
 *                     must give the list's nodes in order, each once
 *   INSERT_BEFORE, INSERT_AFTER  ld_list_insert_before and
 *                     ld_list_insert_after of a node not linked, chosen as
 *                     a push's is, beside a node of A or B that the input
 *                     names by its place, when the list has one
 *   SPLICE            ld_list_splice of the other list into A or B, before
 *                     a node of it that the input names by its place, or
 *                     at its back: the other's nodes, in their order, go
 *                     there, and the other is left empty
 *
 * After each operation both lists must keep their invariants:
 * ld_list_check, the list's own checker, must return for each, which the
 * lane's LD_PARANOID also calls as each call that may change a list
 * returns. And each must match the model: ld_list_count,
 * ld_list_is_empty, ld_list_front and ld_list_back; a pass of
 * ld_list_for_each, each node mapped to its item by ld_list_entry, must
 * give the model's nodes in order; every node of a list must link to the
 * node or the head before and after it, as the model says; every node not
 * linked must have both links NULL; every other node out of both lists
 * must have the links it had when it left them, or its pattern; and the
 * words around each node and each list must be as they were. No list
 * call allocates, so none fails: there is no error to model, only the
 * NULL of an empty list's pop, front and back.
 *
 * Not driven, as the header says each traps or is undefined, and a target
 * cannot survive either: a push or an insert of a node that is linked, in
 * a list or out of both with links not set up (a trap); an insert or a
 * splice beside a position not in the list, or of a list into itself (a
 * trap, where the list can tell, else undefined); a remove of a node from a
 * list it is not in (a trap, where the list can tell, else undefined) or
 * of the list's own head (a trap); a remove of a node whose links were
 * not set up (undefined, or a trap when one link is NULL);
 * ld_list_node_init of a node a list holds (undefined); a list copied or
 * moved, and a link written over (traps, or undefined); a change inside
 * ld_list_for_each, or one other than removing pos inside
 * ld_list_for_each_safe (undefined); a NULL list or node (declared
 * nonnull). tests/test_containers.c and tests/test_check.c drive the
 * traps, as death tests. One thread only: the header allows others only
 * to read.
 *
 * Known defects of lightdata it allows, by their ids, so the item that
 * fixes one deletes its allowance: none.
 *
 * Input, read with tests/fuzz/fuzz.h: operations until the input ends,
 * each a byte whose value modulo LIST_KINDS is its kind, then its
 * arguments, as the functions below read them: a list is a byte, even
 * for A and odd for B, and a node a byte, its index in the pool modulo
 * POOL, and a place in a list a byte, modulo the list's length; SPLICE's
 * place is a byte, 0 modulo 4 for the back, else the place in the list of
 * the node to splice before, of the byte divided by 4.
 * Both lists start empty; the pool's even nodes start zeroed, not
 * linked, and its odd ones never initialized. tests/fuzz/seeds.sh writes
 * inputs of this form.
 */
#define _GNU_SOURCE
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <lightc/assert.h>
#include <lightdata/list.h>

#include "fuzz.h"

#define TARGET "model_list"

/* The operation going on, or the last one, for lc_panic_at. */
static const char *operation = "the start";

/* The list's calls stop the program with lc_panic when a link they would
 * write through does not point back, and ld_list_check when an invariant
 * is broken. The lane links no lightc library, whose lc_panic_at ends the
 * process through its own signal code, so the target gives its own: a
 * failure, which names where, in or after which operation, and why. */
void lc_panic_at(const char *file, int line, const char *message) {
    fuzz_fail(TARGET, "lc_panic at %s:%d, in or after %s: %s", file ? file : "?", line, operation,
              message ? message : "panic");
}

#define MAX_OPS 4000
#define POOL 128
#define GUARD 0x6a7c3d1e5b9f2a48u

enum kind {
    LIST_PUSH_FRONT, LIST_PUSH_BACK, LIST_REMOVE, LIST_POP_FRONT, LIST_POP_BACK, LIST_NODE_INIT, LIST_ZERO,
    LIST_INIT, LIST_REMOVE_SAFE, LIST_INSERT_BEFORE, LIST_INSERT_AFTER, LIST_SPLICE,
    LIST_KINDS
};

/* A node of the pool, between two words no call may write. */
typedef struct {
    uint64_t before;
    ld_list_node node;
    uint64_t after;
} item;

/* A list, the same. */
typedef struct {
    uint64_t before;
    ld_list list;
    uint64_t after;
} guarded_list;

static item pool[POOL];
static guarded_list lists[2];
static const char *const list_names[2] = { "A", "B" };

/* --- The model --- */

enum where {
    IN_A, IN_B,     /* in lists[0] or lists[1] */
    FREE,           /* in neither, not linked: both links NULL */
    LOOSE,          /* in neither, with links not set up: never initialized,
                       or held by a list when ld_list_init made it again */
};

static enum where where[POOL];
static ld_list_node loose_links[POOL];   /* a LOOSE node's links, which no call may change */
static int order[2][POOL];               /* each list's nodes, by their index in the pool */
static size_t lengths[2];

/* The pattern of a node never initialized: links into nothing the lists
 * hold, never NULL. */
static ld_list_node never_initialized(size_t i) {
    return (ld_list_node){
        .prev = (ld_list_node *)(uintptr_t)(0x5a5a5a5a5a5a0000u + 16 * i),
        .next = (ld_list_node *)(uintptr_t)(0xa5a5a5a5a5a50000u + 16 * i),
    };
}

static int index_of(const ld_list_node *node) {
    if (node == NULL) return -1;
    for (int i = 0; i < POOL; i++)
        if (&pool[i].node == node) return i;
    return -2;
}

/* The node at or after index i that is not linked, or -1. */
static int free_from(int i) {
    for (int k = 0; k < POOL; k++) {
        int j = (i + k) % POOL;
        if (where[j] == FREE) return j;
    }
    return -1;
}

static void model_push(int l, int i, bool front) {
    if (front) {
        memmove(&order[l][1], &order[l][0], lengths[l] * sizeof order[l][0]);
        order[l][0] = i;
    } else {
        order[l][lengths[l]] = i;
    }
    lengths[l]++;
    where[i] = l == 0 ? IN_A : IN_B;
}

/* Node i into list l at place at, the nodes from there on moving up. */
static void model_insert(int l, size_t at, int i) {
    memmove(&order[l][at + 1], &order[l][at], (lengths[l] - at) * sizeof order[l][0]);
    order[l][at] = i;
    lengths[l]++;
    where[i] = l == 0 ? IN_A : IN_B;
}

static void model_remove(int l, int i) {
    size_t at = 0;
    while (order[l][at] != i) at++;
    memmove(&order[l][at], &order[l][at + 1], (lengths[l] - at - 1) * sizeof order[l][0]);
    lengths[l]--;
    where[i] = FREE;
}

/* --- The lists against the model --- */

static void check_list(int l, const char *after) {
    const ld_list *list = &lists[l].list;
    const char *name = list_names[l];
    size_t n = lengths[l];
    ld_list_check(list);
    if (ld_list_count(list) != n)
        fuzz_fail(TARGET, "after %s: ld_list_count of %s is %zu, the model holds %zu", after, name, ld_list_count(list), n);
    if (ld_list_is_empty(list) != (n == 0))
        fuzz_fail(TARGET, "after %s: ld_list_is_empty of %s is %d with %zu nodes", after, name, ld_list_is_empty(list), n);
    int front = index_of(ld_list_front(list)), back = index_of(ld_list_back(list));
    if (front != (n ? order[l][0] : -1) || back != (n ? order[l][n - 1] : -1))
        fuzz_fail(TARGET, "after %s: ld_list_front and ld_list_back of %s are nodes %d and %d, not %d and %d", after, name,
                  front, back, n ? order[l][0] : -1, n ? order[l][n - 1] : -1);
    /* ld_list_for_each, at most one step past the model's count. */
    size_t at = 0;
    ld_list_node *pos;
    ld_list_for_each(pos, list) {
        item *it = ld_list_entry(pos, item, node);
        if (at == n)
            fuzz_fail(TARGET, "after %s: ld_list_for_each of %s gives more than its %zu nodes", after, name, n);
        if (it != &pool[order[l][at]])
            fuzz_fail(TARGET, "after %s: ld_list_for_each of %s gives node %d at place %zu, not %d", after, name,
                      index_of(pos), at, order[l][at]);
        at++;
    }
    if (at != n) fuzz_fail(TARGET, "after %s: ld_list_for_each of %s gives %zu nodes, not %zu", after, name, at, n);
    /* Each link of each node, both ways, and the head's. */
    const ld_list_node *head = &list->head;
    for (size_t k = 0; k < n; k++) {
        const ld_list_node *node = &pool[order[l][k]].node;
        const ld_list_node *prev = k > 0 ? &pool[order[l][k - 1]].node : head;
        const ld_list_node *next = k + 1 < n ? &pool[order[l][k + 1]].node : head;
        if (node->prev != prev || node->next != next)
            fuzz_fail(TARGET, "after %s: node %d, at place %zu of %s, does not link to the nodes beside it", after,
                      order[l][k], k, name);
    }
    if (head->next != (n ? &pool[order[l][0]].node : head) || head->prev != (n ? &pool[order[l][n - 1]].node : head))
        fuzz_fail(TARGET, "after %s: the head of %s does not link to its first and last nodes", after, name);
}

static void check_all(const char *after) {
    check_list(0, after);
    check_list(1, after);
    for (int i = 0; i < POOL; i++) {
        const item *it = &pool[i];
        if (it->before != GUARD || it->after != GUARD)
            fuzz_fail(TARGET, "after %s: a word beside node %d was written", after, i);
        if (where[i] == FREE && (it->node.prev != NULL || it->node.next != NULL))
            fuzz_fail(TARGET, "after %s: node %d, not linked, has a link that is not NULL", after, i);
        if (where[i] == LOOSE &&
            (it->node.prev != loose_links[i].prev || it->node.next != loose_links[i].next))
            fuzz_fail(TARGET, "after %s: node %d, out of both lists with its links not set up, had a link written", after,
                      i);
    }
    for (int l = 0; l < 2; l++)
        if (lists[l].before != GUARD || lists[l].after != GUARD)
            fuzz_fail(TARGET, "after %s: a word beside list %s was written", after, list_names[l]);
}

/* --- Operations --- */

static int take_list(fuzz_input *in) {
    return fuzz_take_u8(in) & 1;
}

static int take_node(fuzz_input *in) {
    return fuzz_take_u8(in) % POOL;
}

static void push(fuzz_input *in, bool front) {
    int l = take_list(in);
    int i = free_from(take_node(in));
    if (i < 0) return;
    if (front) ld_list_push_front(&lists[l].list, &pool[i].node);
    else ld_list_push_back(&lists[l].list, &pool[i].node);
    model_push(l, i, front);
}

static void remove_node(fuzz_input *in) {
    int i = take_node(in);
    int named = take_list(in);
    switch (where[i]) {
    case IN_A:
    case IN_B: {
        int l = where[i] == IN_A ? 0 : 1;
        ld_list_remove(&lists[l].list, &pool[i].node);
        model_remove(l, i);
        break;
    }
    case FREE:
        /* Not linked: the remove changes nothing, from either list. */
        ld_list_remove(&lists[named].list, &pool[i].node);
        break;
    case LOOSE:
        break;
    }
}

static void insert(fuzz_input *in, bool after) {
    int l = take_list(in);
    uint8_t place = fuzz_take_u8(in);
    int i = free_from(take_node(in));
    if (i < 0 || lengths[l] == 0) return;
    size_t at = place % lengths[l];
    ld_list_node *pos = &pool[order[l][at]].node;
    if (after) ld_list_insert_after(&lists[l].list, pos, &pool[i].node);
    else ld_list_insert_before(&lists[l].list, pos, &pool[i].node);
    model_insert(l, after ? at + 1 : at, i);
}

static void splice(fuzz_input *in) {
    int l = take_list(in), o = 1 - l;
    uint8_t place = fuzz_take_u8(in);
    size_t at = lengths[l];
    ld_list_node *pos = NULL;
    if (place % 4 != 0 && lengths[l] > 0) {
        at = (size_t)(place / 4) % lengths[l];
        pos = &pool[order[l][at]].node;
    }
    ld_list_splice(&lists[l].list, pos, &lists[o].list);
    size_t moved = lengths[o];
    memmove(&order[l][at + moved], &order[l][at], (lengths[l] - at) * sizeof order[l][0]);
    for (size_t k = 0; k < moved; k++) {
        order[l][at + k] = order[o][k];
        where[order[o][k]] = l == 0 ? IN_A : IN_B;
    }
    lengths[l] += moved;
    lengths[o] = 0;
}

static void pop(fuzz_input *in, bool front) {
    int l = take_list(in);
    ld_list_node *node = front ? ld_list_pop_front(&lists[l].list) : ld_list_pop_back(&lists[l].list);
    int got = index_of(node);
    size_t n = lengths[l];
    int want = n == 0 ? -1 : order[l][front ? 0 : n - 1];
    if (got != want)
        fuzz_fail(TARGET, "%s of %s, of %zu nodes, gave node %d, not %d", front ? "ld_list_pop_front" : "ld_list_pop_back",
                  list_names[l], n, got, want);
    if (want >= 0) model_remove(l, want);
}

static void node_init(fuzz_input *in, bool zero) {
    int i = take_node(in);
    if (where[i] == IN_A || where[i] == IN_B) return;
    if (zero) memset(&pool[i].node, 0, sizeof pool[i].node);
    else ld_list_node_init(&pool[i].node);
    where[i] = FREE;
}

static void init(fuzz_input *in) {
    int l = take_list(in);
    /* The nodes the list held leave it with the links they have. */
    for (size_t k = 0; k < lengths[l]; k++) {
        int i = order[l][k];
        where[i] = LOOSE;
        loose_links[i] = pool[i].node;
    }
    ld_list_init(&lists[l].list);
    lengths[l] = 0;
}

static void remove_safe(fuzz_input *in) {
    int l = take_list(in);
    uint64_t mask = fuzz_take_u64(in);
    ld_list *list = &lists[l].list;
    size_t n = lengths[l], at = 0;
    int was[POOL];
    memcpy(was, order[l], n * sizeof was[0]);
    ld_list_node *pos, *tmp;
    ld_list_for_each_safe(pos, tmp, list) {
        if (at == n)
            fuzz_fail(TARGET, "ld_list_for_each_safe of %s gives more than its %zu nodes", list_names[l], n);
        if (index_of(pos) != was[at])
            fuzz_fail(TARGET, "ld_list_for_each_safe of %s gives node %d at place %zu, not %d", list_names[l],
                      index_of(pos), at, was[at]);
        if (mask >> (at % 64) & 1) {
            ld_list_remove(list, pos);
            model_remove(l, was[at]);
            if (pos->prev != NULL || pos->next != NULL)
                fuzz_fail(TARGET, "ld_list_remove inside ld_list_for_each_safe left node %d linked", was[at]);
            ld_list_check(list);
            if (ld_list_count(list) != lengths[l])
                fuzz_fail(TARGET, "inside ld_list_for_each_safe, after removing node %d, ld_list_count of %s is %zu, not %zu",
                          was[at], list_names[l], ld_list_count(list), lengths[l]);
        }
        at++;
    }
    if (at != n)
        fuzz_fail(TARGET, "ld_list_for_each_safe of %s gives %zu nodes, not %zu", list_names[l], at, n);
}

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size) {
    fuzz_input in = fuzz_input_of(data, size);
    operation = "the start";
    for (int i = 0; i < POOL; i++) {
        pool[i].before = pool[i].after = GUARD;
        if (i % 2 == 0) {
            memset(&pool[i].node, 0, sizeof pool[i].node);
            where[i] = FREE;
        } else {
            pool[i].node = never_initialized((size_t)i);
            loose_links[i] = pool[i].node;
            where[i] = LOOSE;
        }
    }
    for (int l = 0; l < 2; l++) {
        lists[l].before = lists[l].after = GUARD;
        ld_list_init(&lists[l].list);
        lengths[l] = 0;
    }
    check_all("the start");
    static const char *const names[LIST_KINDS] = {
        "PUSH_FRONT", "PUSH_BACK", "REMOVE", "POP_FRONT", "POP_BACK", "NODE_INIT", "ZERO", "INIT", "REMOVE_SAFE",
        "INSERT_BEFORE", "INSERT_AFTER", "SPLICE",
    };

    for (size_t op = 0; op < MAX_OPS && !fuzz_is_done(&in); op++) {
        enum kind kind = (enum kind)(fuzz_take_u8(&in) % LIST_KINDS);
        operation = names[kind];
        switch (kind) {
        case LIST_PUSH_FRONT:
        case LIST_PUSH_BACK:
            push(&in, kind == LIST_PUSH_FRONT);
            break;
        case LIST_REMOVE:
            remove_node(&in);
            break;
        case LIST_POP_FRONT:
        case LIST_POP_BACK:
            pop(&in, kind == LIST_POP_FRONT);
            break;
        case LIST_NODE_INIT:
        case LIST_ZERO:
            node_init(&in, kind == LIST_ZERO);
            break;
        case LIST_INIT:
            init(&in);
            break;
        case LIST_REMOVE_SAFE:
            remove_safe(&in);
            break;
        case LIST_INSERT_BEFORE:
        case LIST_INSERT_AFTER:
            insert(&in, kind == LIST_INSERT_AFTER);
            break;
        case LIST_SPLICE:
            splice(&in);
            break;
        case LIST_KINDS:
            break;
        }
        check_all(names[kind]);
    }
    return 0;
}
