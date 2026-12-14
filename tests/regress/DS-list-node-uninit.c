/*
 * DS-list-node-uninit — a node says whether it is in a list: it is not
 * linked when both its links are NULL, as ld_list_node_init sets them, as
 * zeroing it sets them, and as a remove or a pop leaves them; and a node
 * is set up so before its first push. A push takes only a node that is
 * not linked. A push of one whose links are not both NULL, because it is
 * in a list, this one or another, or because it was never initialized,
 * stops the program, in every build, with an lc_panic that names the
 * call, before it writes anything.
 *
 * There was no way to initialize a node, and nothing in a node said
 * whether it was linked: a push took any node and overwrote its links,
 * so a node pushed twice, or pushed into a second list while it was in a
 * first, was linked again where the push put it, and the list it had been
 * in kept links to it that no longer pointed back; and a remove of a node
 * never pushed read whatever its links held. ld_list_node_init is added,
 * list.h says that a node is set up by it, or zeroed, before its first
 * push, and each push traps on a node whose links are not both NULL.
 *
 * The tests here zero their nodes, as ld_list_node_init did not exist
 * before the fix; tests/test_containers.c checks ld_list_node_init. Each
 * sets up its lists in a child and pushes a node that is linked, or has
 * links left in it, through tests/regress/misuse.h, which checks that the
 * child died of SIGABRT and that what it wrote names the call.
 */

#include "misuse.h"
#include <lightdata/list.h>

#define NODES 4

/* The scenario's lists and nodes, each child's own: static, so the nodes
 * start zeroed, not linked. */
static ld_list list, other;
static ld_list_node nodes[NODES], others[NODES];

/* list of nodes[0], [1] and [2], front to back, and other of others[0]
 * and [1]; false if either did not come out so. */
static bool make_lists(void) {
    ld_list_init(&list);
    ld_list_init(&other);
    for (size_t i = 0; i < 3; i++) ld_list_push_back(&list, &nodes[i]);
    for (size_t i = 0; i < 2; i++) ld_list_push_back(&other, &others[i]);
    return ld_list_count(&list) == 3 && ld_list_count(&other) == 2;
}

/* --- A node pushed while it is linked, into its own list --- */

static int32_t push_back_the_last_node_again(void) {
    if (!make_lists()) return MISUSE_STEP_SETUP;
    ld_list_push_back(&list, &nodes[2]);
    return MISUSE_WENT_ON;
}

static int32_t push_back_a_middle_node_again(void) {
    if (!make_lists()) return MISUSE_STEP_SETUP;
    ld_list_push_back(&list, &nodes[1]);
    return MISUSE_WENT_ON;
}

static int32_t push_front_the_first_node_again(void) {
    if (!make_lists()) return MISUSE_STEP_SETUP;
    ld_list_push_front(&list, &nodes[0]);
    return MISUSE_WENT_ON;
}

static int32_t push_front_the_last_node_again(void) {
    if (!make_lists()) return MISUSE_STEP_SETUP;
    ld_list_push_front(&list, &nodes[2]);
    return MISUSE_WENT_ON;
}

static void test_a_node_pushed_twice_stops_the_program(void) {
    misuse_expect_panic(push_back_the_last_node_again, "ld_list_push_back");
    misuse_expect_panic(push_back_a_middle_node_again, "ld_list_push_back");
    misuse_expect_panic(push_front_the_first_node_again, "ld_list_push_front");
    misuse_expect_panic(push_front_the_last_node_again, "ld_list_push_front");
}

/* --- A node pushed into a list while it is in another --- */

static int32_t push_back_a_node_of_another_list(void) {
    if (!make_lists()) return MISUSE_STEP_SETUP;
    ld_list_push_back(&other, &nodes[1]);
    return MISUSE_WENT_ON;
}

static int32_t push_front_a_node_of_another_list(void) {
    if (!make_lists()) return MISUSE_STEP_SETUP;
    ld_list_push_front(&list, &others[0]);
    return MISUSE_WENT_ON;
}

static void test_a_node_pushed_while_it_is_in_another_list_stops_the_program(void) {
    misuse_expect_panic(push_back_a_node_of_another_list, "ld_list_push_back");
    misuse_expect_panic(push_front_a_node_of_another_list, "ld_list_push_front");
}

/* --- A node never initialized, whose links hold what its memory held --- */

/* nodes[3], never pushed, holds the links of another node, as memory a
 * node is made in may hold an earlier one's; or one link only. */
static int32_t push_back_a_node_holding_old_links(void) {
    if (!make_lists()) return MISUSE_STEP_SETUP;
    nodes[3] = nodes[1];
    ld_list_push_back(&other, &nodes[3]);
    return MISUSE_WENT_ON;
}

static int32_t push_front_a_node_holding_one_old_link(void) {
    if (!make_lists()) return MISUSE_STEP_SETUP;
    nodes[3].next = &others[1];
    ld_list_push_front(&other, &nodes[3]);
    return MISUSE_WENT_ON;
}

static void test_a_node_never_initialized_that_holds_links_stops_its_push(void) {
    misuse_expect_panic(push_back_a_node_holding_old_links, "ld_list_push_back");
    misuse_expect_panic(push_front_a_node_holding_one_old_link, "ld_list_push_front");
}

/* --- The list's own head, which is linked --- */

static int32_t push_back_the_lists_own_head(void) {
    if (!make_lists()) return MISUSE_STEP_SETUP;
    ld_list_push_back(&list, &list.head);
    return MISUSE_WENT_ON;
}

static void test_a_push_of_the_lists_own_head_stops_the_program(void) {
    misuse_expect_panic(push_back_the_lists_own_head, "ld_list_push_back");
}

int main(int argc, char **argv, char **envp) {
    (void)envp;
    test_init(argc, argv);
    TEST_RUN(test_a_node_pushed_twice_stops_the_program);
    TEST_RUN(test_a_node_pushed_while_it_is_in_another_list_stops_the_program);
    TEST_RUN(test_a_node_never_initialized_that_holds_links_stops_its_push);
    TEST_RUN(test_a_push_of_the_lists_own_head_stops_the_program);
    return test_main();
}
