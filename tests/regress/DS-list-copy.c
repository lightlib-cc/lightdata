/*
 * DS-list-copy — a list must not be copied or moved once initialized, as
 * list.h says: its head links to itself, or to its first and last nodes,
 * which link back to it, so a copy's head links to the original's head,
 * or to its nodes, none of which links back to the copy. A push on a
 * copy, and a pop on a copy that has nodes, find that the node they would
 * write through does not link back to the copy's head, and a remove from
 * a copy is a remove from a list the node is not in; each stops the
 * program, in every build, with an lc_panic that names the call, before
 * it writes anything, as the remove does where the list can tell.
 *
 * Nothing said that a list must not be copied or moved, and a push on a
 * copy linked its node between the copy's head and the original's, so
 * that each list then held part of the other: a pass over the copy took
 * the original's head for one of its nodes. list.h now says so, and a
 * push on a copy, a pop on one with nodes, and a remove from a copy where
 * the list can tell, trap.
 *
 * Each test copies a list in a child, or moves it: copies it, then zeroes
 * the original, as memory a list has left may be reused. It then calls on
 * the copy, through tests/regress/misuse.h, which checks that the child
 * died of SIGABRT and that what it wrote names the call.
 */

#include "misuse.h"
#include <lightdata/list.h>

#define NODES 4

/* The scenario's lists and nodes, each child's own: static, so the nodes
 * start zeroed, not linked. */
static ld_list original, copy;
static ld_list_node nodes[NODES];

/* original of nodes[0] up to count, front to back, and copy a copy of it,
 * or, when moved, a copy of it and the original zeroed; false if the
 * original did not come out so. */
static bool copy_a_list(size_t count, bool moved) {
    ld_list_init(&original);
    for (size_t i = 0; i < count; i++) ld_list_push_back(&original, &nodes[i]);
    if (ld_list_count(&original) != count) return false;
    copy = original;
    if (moved) original = (ld_list){};
    return true;
}

/* What is called on the copy */
typedef enum { PUSH_FRONT, PUSH_BACK, POP_FRONT, POP_BACK, REMOVE } copy_call;

/* The scenario: the original's count of nodes, whether it was moved, and
 * what is called on the copy. */
static size_t length;
static bool moved;
static copy_call call;

static int32_t call_on_the_copy(void) {
    if (!copy_a_list(length, moved)) return MISUSE_STEP_SETUP;
    switch (call) {
    case PUSH_FRONT: ld_list_push_front(&copy, &nodes[NODES - 1]); break;
    case PUSH_BACK:  ld_list_push_back(&copy, &nodes[NODES - 1]); break;
    case POP_FRONT:  (void)ld_list_pop_front(&copy); break;
    case POP_BACK:   (void)ld_list_pop_back(&copy); break;
    case REMOVE:     ld_list_remove(&copy, &nodes[0]); break;
    }
    return MISUSE_WENT_ON;
}

static void expect_a_stop(size_t count, bool move, copy_call what, const char *name) {
    length = count;
    moved = move;
    call = what;
    misuse_expect_panic(call_on_the_copy, name);
}

static void test_a_push_on_a_copy_stops_the_program(void) {
    for (size_t count = 0; count < NODES; count++) {
        expect_a_stop(count, false, PUSH_FRONT, "ld_list_push_front");
        expect_a_stop(count, false, PUSH_BACK, "ld_list_push_back");
    }
}

static void test_a_push_on_a_moved_list_stops_the_program(void) {
    for (size_t count = 0; count < NODES; count++) {
        expect_a_stop(count, true, PUSH_FRONT, "ld_list_push_front");
        expect_a_stop(count, true, PUSH_BACK, "ld_list_push_back");
    }
}

static void test_a_pop_on_a_copy_with_nodes_stops_the_program(void) {
    for (size_t count = 1; count < NODES; count++) {
        expect_a_stop(count, false, POP_FRONT, "ld_list_pop_front");
        expect_a_stop(count, false, POP_BACK, "ld_list_pop_back");
        expect_a_stop(count, true, POP_FRONT, "ld_list_pop_front");
        expect_a_stop(count, true, POP_BACK, "ld_list_pop_back");
    }
}

/* Of fewer than 3 nodes, so that the remove can tell. */
static void test_a_remove_from_a_copy_of_fewer_than_3_nodes_stops_the_program(void) {
    expect_a_stop(1, false, REMOVE, "ld_list_remove");
    expect_a_stop(2, false, REMOVE, "ld_list_remove");
}

int main(int argc, char **argv, char **envp) {
    (void)envp;
    test_init(argc, argv);
    TEST_RUN(test_a_push_on_a_copy_stops_the_program);
    TEST_RUN(test_a_push_on_a_moved_list_stops_the_program);
    TEST_RUN(test_a_pop_on_a_copy_with_nodes_stops_the_program);
    TEST_RUN(test_a_remove_from_a_copy_of_fewer_than_3_nodes_stops_the_program);
    return test_main();
}
