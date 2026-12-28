/*
 * DS-hashmap-iter-mutate — inside a pass of ld_hashmap_iterate, the
 * changes the map allows are the removal of the key the pass gave its
 * function, and a new value for a key the map holds, which moves no
 * entry. Any other stops the program, in every build, with an lc_panic
 * that names the call that would make it, before that call changes
 * anything: an insert, an insert that grows the table, an insert of the
 * key the function has just removed, the removal of another key, a
 * removal from a pass inside another, and ld_hashmap_destroy. Inside the
 * pass of ld_hashmap_clear, and a pass of ld_hashmap_iterate that its
 * value_free makes, even a new value stops it.
 *
 * Such a change went unnoticed, and the pass went on over a map that had
 * changed under it: an insert or a removal moves entries the pass has
 * given or has still to give, so it skipped some and gave some twice; a
 * growth moved the pass to the new table at the index it had reached in
 * the old one; and a destroy freed the keys' copies, the one the function
 * was given among them. Each call that would add or remove an entry now
 * stops the program when a pass over it is going on, but the removal of
 * the key given, and the pass checks after each call of its function that
 * the map's generation has not moved.
 *
 * A set of a key the map holds stopped the program too, until
 * ld_hashmap_set came to replace such a key's value in place, moving,
 * copying and allocating nothing: it is no longer a change the pass
 * forbids, and tests/test_containers.c checks that it goes ahead. The set
 * of a key the pass has just removed is an insert, and still stops it.
 * And ld_hashmap_clear's pass still forbids a new value, from its
 * value_free or from a pass that value_free makes: value_free would never
 * be given a value set for an entry it was given, nor the value replaced
 * for one it has still to be given.
 *
 * Each test runs its change in a child, through tests/regress/misuse.h,
 * which checks that the child died of SIGABRT and that what it wrote names
 * the call.
 */

#include "misuse.h"
#include <lightc/format.h>
#include <lightdata/hashmap.h>

#define KEY_SIZE 16

static const uint8_t map_key[16] = { 0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15 };

/* The key "k<n>" in buf. */
static const char *numbered_key(char *buf, uint32_t n) {
    lc_format f = lc_format_start(buf, KEY_SIZE);
    lc_format_add_text(&f, "k");
    lc_format_add_unsigned(&f, n);
    lc_format_finish(&f);
    return buf;
}

/* The scenario's map, and how many times its function was called. */
static ld_hashmap map;
static uint32_t calls;

/* map, of the keys k0 up to count, k<n> with the value n + 1. */
static bool make_map(uint32_t count) {
    map = ld_hashmap_create_keyed(map_key);
    char key[KEY_SIZE];
    for (uint32_t n = 0; n < count; n++)
        if (lc_is_err(ld_hashmap_set(&map, numbered_key(key, n), (void *)(uintptr_t)(n + 1)))) return false;
    return ld_hashmap_count(&map) == count;
}

/* Run a pass over map with func, after making it of count keys. */
static int32_t pass_with(uint32_t count, bool (*func)(const char *, void *, void *)) {
    if (!make_map(count)) return MISUSE_STEP_SETUP;
    calls = 0;
    ld_hashmap_iterate(&map, func, NULL);
    return MISUSE_WENT_ON;
}

/* The program's copy of key, which a change may outlive, unlike the map's. */
static char copy[KEY_SIZE];
static const char *copy_of(const char *key) {
    size_t length = lc_string_length(key);
    if (length >= KEY_SIZE) length = KEY_SIZE - 1;
    lc_bytes_copy(copy, key, length);
    copy[length] = '\0';
    return copy;
}

/* --- An insert --- */

static bool insert_a_key(const char *key, void *value, void *user_data) {
    (void)key, (void)value, (void)user_data;
    if (calls++ == 0) (void)ld_hashmap_set(&map, "new", (void *)1);
    return true;
}

/* 4 keys in 16 slots: the insert fits, and does not grow the table. */
static int32_t insert_inside_the_pass(void) {
    return pass_with(4, insert_a_key);
}

static void test_an_insert_inside_the_pass_stops_the_program(void) {
    misuse_expect_panic(insert_inside_the_pass, "ld_hashmap_set");
}

/* 12 keys in 16 slots, 3/4 of them: the insert grows the table. */
static int32_t growth_inside_the_pass(void) {
    return pass_with(12, insert_a_key);
}

static void test_an_insert_that_grows_the_table_inside_the_pass_stops_the_program(void) {
    misuse_expect_panic(growth_inside_the_pass, "ld_hashmap_set");
}

/* --- A set of the key the function removed --- */

/* The removal is allowed, and the set of the key it removed, which the
 * map then does not hold, is an insert. */
static bool remove_then_set_the_key_given(const char *key, void *value, void *user_data) {
    (void)value, (void)user_data;
    if (calls++ == 0) {
        const char *own = copy_of(key);
        if (!ld_hashmap_remove(&map, own, NULL)) return false;
        (void)ld_hashmap_set(&map, own, (void *)99);
    }
    return true;
}

static int32_t set_of_the_key_removed_inside_the_pass(void) {
    return pass_with(4, remove_then_set_the_key_given);
}

static void test_a_set_of_the_key_the_pass_removed_stops_the_program(void) {
    misuse_expect_panic(set_of_the_key_removed_inside_the_pass, "ld_hashmap_set");
}

/* --- The removal of another key --- */

static bool remove_another_key(const char *key, void *value, void *user_data) {
    (void)value, (void)user_data;
    if (calls++ != 0) return true;
    char other[KEY_SIZE];
    for (uint32_t n = 0; n < 4; n++) {
        numbered_key(other, n);
        if (!lc_string_equal(other, lc_string_length(other), key, lc_string_length(key))) {
            (void)ld_hashmap_remove(&map, other, NULL);
            break;
        }
    }
    return true;
}

static int32_t removal_of_another_key_inside_the_pass(void) {
    return pass_with(4, remove_another_key);
}

static void test_the_removal_of_another_key_inside_the_pass_stops_the_program(void) {
    misuse_expect_panic(removal_of_another_key_inside_the_pass, "ld_hashmap_remove");
}

/* --- A removal from a pass inside another --- */

static uint32_t inner_calls;
static bool inner_removes_the_outer_key;
static char outer_key[KEY_SIZE];

/* The inner pass removes, at its first call, the key the outer pass gave
 * its function, or, at its second, the key it was given itself. */
static bool remove_from_the_inner_pass(const char *key, void *value, void *user_data) {
    (void)value, (void)user_data;
    uint32_t call = inner_calls++;
    if (inner_removes_the_outer_key && call == 0) (void)ld_hashmap_remove(&map, outer_key, NULL);
    if (!inner_removes_the_outer_key && call == 1) (void)ld_hashmap_remove(&map, copy_of(key), NULL);
    return true;
}

static bool start_an_inner_pass(const char *key, void *value, void *user_data) {
    (void)value, (void)user_data;
    if (calls++ == 0) {
        lc_bytes_copy(outer_key, copy_of(key), KEY_SIZE);
        inner_calls = 0;
        ld_hashmap_iterate(&map, remove_from_the_inner_pass, NULL);
    }
    return true;
}

static int32_t removal_from_a_pass_inside_another(void) {
    return pass_with(4, start_an_inner_pass);
}

static void test_a_removal_from_a_pass_inside_another_stops_the_program(void) {
    inner_removes_the_outer_key = true;
    misuse_expect_panic(removal_from_a_pass_inside_another, "ld_hashmap_remove");
    inner_removes_the_outer_key = false;
    misuse_expect_panic(removal_from_a_pass_inside_another, "ld_hashmap_remove");
}

/* --- A new value inside ld_hashmap_clear's pass --- */

/* value_free gives a key the map holds a new value, at its first call:
 * the key k1 when the value freed is not k1's, else k0. */
static void set_a_value_in_value_free(void *value) {
    if (calls++ != 0) return;
    char key[KEY_SIZE];
    numbered_key(key, value == (void *)2 ? 0 : 1);
    (void)ld_hashmap_set(&map, key, (void *)99);
}

/* The function of a pass value_free makes: a new value for the key it
 * was given. */
static bool set_the_value_given(const char *key, void *value, void *user_data) {
    (void)value, (void)user_data;
    (void)ld_hashmap_set(&map, copy_of(key), (void *)99);
    return true;
}

static void iterate_in_value_free(void *value) {
    (void)value;
    if (calls++ == 0) ld_hashmap_iterate(&map, set_the_value_given, NULL);
}

static void (*clear_value_free)(void *value);

static int32_t clear_with(void) {
    if (!make_map(4)) return MISUSE_STEP_SETUP;
    calls = 0;
    ld_hashmap_clear(&map, clear_value_free);
    return MISUSE_WENT_ON;
}

static void test_a_new_value_inside_clear_stops_the_program(void) {
    clear_value_free = set_a_value_in_value_free;
    misuse_expect_panic(clear_with, "ld_hashmap_set");
}

static void test_a_new_value_in_a_pass_inside_clear_stops_the_program(void) {
    clear_value_free = iterate_in_value_free;
    misuse_expect_panic(clear_with, "ld_hashmap_set");
}

/* --- ld_hashmap_destroy --- */

static bool destroy_the_map(const char *key, void *value, void *user_data) {
    (void)key, (void)value, (void)user_data;
    if (calls++ == 0) ld_hashmap_destroy(&map);
    return true;
}

static int32_t destroy_inside_the_pass(void) {
    return pass_with(4, destroy_the_map);
}

static void test_ld_hashmap_destroy_inside_the_pass_stops_the_program(void) {
    misuse_expect_panic(destroy_inside_the_pass, "ld_hashmap_destroy");
}

int main(int argc, char **argv, char **envp) {
    (void)envp;
    test_init(argc, argv);
    TEST_RUN(test_an_insert_inside_the_pass_stops_the_program);
    TEST_RUN(test_an_insert_that_grows_the_table_inside_the_pass_stops_the_program);
    TEST_RUN(test_a_set_of_the_key_the_pass_removed_stops_the_program);
    TEST_RUN(test_the_removal_of_another_key_inside_the_pass_stops_the_program);
    TEST_RUN(test_a_removal_from_a_pass_inside_another_stops_the_program);
    TEST_RUN(test_a_new_value_inside_clear_stops_the_program);
    TEST_RUN(test_a_new_value_in_a_pass_inside_clear_stops_the_program);
    TEST_RUN(test_ld_hashmap_destroy_inside_the_pass_stops_the_program);
    return test_main();
}
