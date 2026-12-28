/*
 * DS-list-unsafe-unlink — a remove or a pop writes through the links of
 * the node it takes out, and a push through the link of the node it links
 * its node next to, so each checks those links first: a remove and a pop,
 * that the node's previous node and next node both link back to it; a
 * push, that the node it links next to links back to the list's head. A
 * remove checks too, where it can tell in O(1), that the node is in the
 * list it was given: it is when it is the list's first or last node, and
 * it is not when it is neither and the list, or the node's own list, has
 * fewer than 3 nodes. Nor is the list's own head one of its nodes, which a
 * pop checks too, when the count says the list has nodes. When a check
 * fails, the call stops the program, in every build, with an lc_panic
 * that names it, before it writes anything.
 *
 * ld_list_remove, and the pops through it, wrote through both of the
 * node's links without looking at them, and the pushes through their
 * neighbour's, so a link that did not point back was written through as
 * if it did, and the list went on broken. A node of another list was
 * taken out of that list and counted out of the one given, whose count
 * wrapped when it had no nodes; and the list's own head was taken out of
 * it, by a remove, or by a pop when the count was off. Each call now
 * checks the links it writes through, and the remove the node's list
 * where it can tell, and traps when a check fails.
 *
 * Each test sets up its lists in a child, points the one link it names at
 * a spare node of the test's own, which is in no list, or sets the count
 * it names, and runs the call, through tests/regress/misuse.h, which
 * checks that the child died of SIGABRT and that what it wrote names the
 * call.
 */

#include "misuse.h"
#include <lightdata/list.h>

#define NODES 5

/* The scenario's lists and nodes, each child's own: static, so the nodes
 * start zeroed, not linked. */
static ld_list list, other;
static ld_list_node nodes[NODES], others[NODES], spare;

/* list of nodes[0] up to count, front to back, and other of others[0] up
 * to other_count; false if either did not come out so. */
static bool make_lists(size_t count, size_t other_count) {
    ld_list_init(&list);
    ld_list_init(&other);
    for (size_t i = 0; i < count; i++) ld_list_push_back(&list, &nodes[i]);
    for (size_t i = 0; i < other_count; i++) ld_list_push_back(&other, &others[i]);
    return ld_list_count(&list) == count && ld_list_count(&other) == other_count;
}

/* --- A remove whose node's neighbours do not link back to it --- */

/* list holds nodes 0, 1 and 2, and the remove takes out node 1. */
static int32_t remove_after(void (*overwrite)(void)) {
    if (!make_lists(3, 0)) return MISUSE_STEP_SETUP;
    overwrite();
    ld_list_remove(&list, &nodes[1]);
    return MISUSE_WENT_ON;
}

static void previous_node_links_elsewhere(void) { nodes[0].next = &spare; }
static void next_node_links_elsewhere(void)     { nodes[2].prev = &spare; }
static void node_links_back_elsewhere(void)     { nodes[1].prev = &spare; }
static void node_links_forward_elsewhere(void)  { nodes[1].next = &spare; }
static void node_links_back_to_null(void)       { nodes[1].prev = NULL; }
static void node_links_forward_to_null(void)    { nodes[1].next = NULL; }

static int32_t remove_previous_node_links_elsewhere(void) { return remove_after(previous_node_links_elsewhere); }
static int32_t remove_next_node_links_elsewhere(void)     { return remove_after(next_node_links_elsewhere); }
static int32_t remove_node_links_back_elsewhere(void)     { return remove_after(node_links_back_elsewhere); }
static int32_t remove_node_links_forward_elsewhere(void)  { return remove_after(node_links_forward_elsewhere); }
static int32_t remove_node_links_back_to_null(void)       { return remove_after(node_links_back_to_null); }
static int32_t remove_node_links_forward_to_null(void)    { return remove_after(node_links_forward_to_null); }

static void test_a_remove_whose_previous_node_does_not_link_back_stops_the_program(void) {
    misuse_expect_panic(remove_previous_node_links_elsewhere, "ld_list_remove");
    misuse_expect_panic(remove_node_links_back_elsewhere, "ld_list_remove");
    misuse_expect_panic(remove_node_links_back_to_null, "ld_list_remove");
}

static void test_a_remove_whose_next_node_does_not_link_back_stops_the_program(void) {
    misuse_expect_panic(remove_next_node_links_elsewhere, "ld_list_remove");
    misuse_expect_panic(remove_node_links_forward_elsewhere, "ld_list_remove");
    misuse_expect_panic(remove_node_links_forward_to_null, "ld_list_remove");
}

/* --- A pop whose node's links do not point back --- */

static int32_t pop_front_after(void (*overwrite)(void)) {
    if (!make_lists(3, 0)) return MISUSE_STEP_SETUP;
    overwrite();
    (void)ld_list_pop_front(&list);
    return MISUSE_WENT_ON;
}

static int32_t pop_back_after(void (*overwrite)(void)) {
    if (!make_lists(3, 0)) return MISUSE_STEP_SETUP;
    overwrite();
    (void)ld_list_pop_back(&list);
    return MISUSE_WENT_ON;
}

static void first_node_links_back_elsewhere(void)    { nodes[0].prev = &spare; }
static void second_node_links_back_elsewhere(void)   { nodes[1].prev = &spare; }
static void last_node_links_forward_elsewhere(void)  { nodes[2].next = &spare; }
static void middle_node_links_forward_elsewhere(void) { nodes[1].next = &spare; }

static int32_t pop_front_first_links_back_elsewhere(void)  { return pop_front_after(first_node_links_back_elsewhere); }
static int32_t pop_front_second_links_back_elsewhere(void) { return pop_front_after(second_node_links_back_elsewhere); }
static int32_t pop_back_last_links_forward_elsewhere(void) { return pop_back_after(last_node_links_forward_elsewhere); }
static int32_t pop_back_middle_links_forward_elsewhere(void) { return pop_back_after(middle_node_links_forward_elsewhere); }

static void test_a_pop_whose_links_do_not_point_back_stops_the_program(void) {
    misuse_expect_panic(pop_front_first_links_back_elsewhere, "ld_list_pop_front");
    misuse_expect_panic(pop_front_second_links_back_elsewhere, "ld_list_pop_front");
    misuse_expect_panic(pop_back_last_links_forward_elsewhere, "ld_list_pop_back");
    misuse_expect_panic(pop_back_middle_links_forward_elsewhere, "ld_list_pop_back");
}

/* A count that says the list has a node, when its head links to itself:
 * the pop would take the head out. */
static int32_t pop_front_of_a_list_whose_count_is_off(void) {
    if (!make_lists(0, 0)) return MISUSE_STEP_SETUP;
    list.count = 1;
    (void)ld_list_pop_front(&list);
    return MISUSE_WENT_ON;
}

static int32_t pop_back_of_a_list_whose_count_is_off(void) {
    if (!make_lists(0, 0)) return MISUSE_STEP_SETUP;
    list.count = 1;
    (void)ld_list_pop_back(&list);
    return MISUSE_WENT_ON;
}

static void test_a_pop_of_a_list_whose_count_says_it_has_nodes_when_it_has_none_stops_the_program(void) {
    misuse_expect_panic(pop_front_of_a_list_whose_count_is_off, "ld_list_pop_front");
    misuse_expect_panic(pop_back_of_a_list_whose_count_is_off, "ld_list_pop_back");
}

/* --- A push next to a node that does not link back to the head --- */

static int32_t push_front_first_links_back_elsewhere(void) {
    if (!make_lists(3, 0)) return MISUSE_STEP_SETUP;
    nodes[0].prev = &spare;
    ld_list_push_front(&list, &nodes[3]);
    return MISUSE_WENT_ON;
}

static int32_t push_back_last_links_forward_elsewhere(void) {
    if (!make_lists(3, 0)) return MISUSE_STEP_SETUP;
    nodes[2].next = &spare;
    ld_list_push_back(&list, &nodes[3]);
    return MISUSE_WENT_ON;
}

static void test_a_push_next_to_a_node_that_does_not_link_back_stops_the_program(void) {
    misuse_expect_panic(push_front_first_links_back_elsewhere, "ld_list_push_front");
    misuse_expect_panic(push_back_last_links_forward_elsewhere, "ld_list_push_back");
}

/* --- A remove from a list the node is not in, where the list can tell --- */

/* The scenario: list of list_length nodes, other of other_length, and
 * the remove from list of others[which]. */
static size_t list_length, other_length, which;

static int32_t remove_a_node_of_the_other_list(void) {
    if (!make_lists(list_length, other_length)) return MISUSE_STEP_SETUP;
    ld_list_remove(&list, &others[which]);
    return MISUSE_WENT_ON;
}

static void expect_a_stop(size_t list_count, size_t other_count, size_t node) {
    list_length = list_count;
    other_length = other_count;
    which = node;
    misuse_expect_panic(remove_a_node_of_the_other_list, "ld_list_remove");
}

static void test_a_remove_from_a_list_of_fewer_than_3_nodes_that_the_node_is_not_in_stops_the_program(void) {
    for (size_t list_count = 0; list_count < 3; list_count++) {
        expect_a_stop(list_count, 3, 0);   /* the other list's first */
        expect_a_stop(list_count, 3, 1);   /* between its first and last */
        expect_a_stop(list_count, 3, 2);   /* its last */
        expect_a_stop(list_count, 1, 0);   /* its only one */
    }
}

static void test_a_remove_of_a_node_of_a_list_of_fewer_than_3_from_another_list_stops_the_program(void) {
    expect_a_stop(3, 1, 0);
    expect_a_stop(3, 2, 0);
    expect_a_stop(3, 2, 1);
    expect_a_stop(5, 2, 1);
}

static int32_t remove_the_lists_own_head(void) {
    if (!make_lists(3, 0)) return MISUSE_STEP_SETUP;
    ld_list_remove(&list, &list.head);
    return MISUSE_WENT_ON;
}

static void test_a_remove_of_the_lists_own_head_stops_the_program(void) {
    misuse_expect_panic(remove_the_lists_own_head, "ld_list_remove");
}

int main(int argc, char **argv, char **envp) {
    (void)envp;
    test_init(argc, argv);
    TEST_RUN(test_a_remove_whose_previous_node_does_not_link_back_stops_the_program);
    TEST_RUN(test_a_remove_whose_next_node_does_not_link_back_stops_the_program);
    TEST_RUN(test_a_pop_whose_links_do_not_point_back_stops_the_program);
    TEST_RUN(test_a_pop_of_a_list_whose_count_says_it_has_nodes_when_it_has_none_stops_the_program);
    TEST_RUN(test_a_push_next_to_a_node_that_does_not_link_back_stops_the_program);
    TEST_RUN(test_a_remove_from_a_list_of_fewer_than_3_nodes_that_the_node_is_not_in_stops_the_program);
    TEST_RUN(test_a_remove_of_a_node_of_a_list_of_fewer_than_3_from_another_list_stops_the_program);
    TEST_RUN(test_a_remove_of_the_lists_own_head_stops_the_program);
    return test_main();
}
