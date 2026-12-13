/*
 * test_containers.c — tests for lightdata's containers (array, hashmap, ringbuf, list).
 */

#include "test.h"
#include <lightc/string.h>
#include <lightc/format.h>
#include <lightdata/array.h>
#include <lightdata/hashmap.h>
#include <lightdata/ringbuf.h>
#include <lightdata/list.h>
#include <lightc/thread.h>
#include <stdatomic.h>

/* ========================================================================
 * ld_array tests
 * ======================================================================== */

static void test_array_create(void) {
    ld_array arr = ld_array_create(sizeof(int32_t));
    TEST_ASSERT_EQ(ld_array_count(&arr), 0);
    TEST_ASSERT(ld_array_is_empty(&arr));
    ld_array_destroy(&arr);
}

static void test_array_push_and_get(void) {
    ld_array arr = ld_array_create(sizeof(int32_t));
    int32_t val = 42;
    lc_result_ptr pr = ld_array_push(&arr, &val);
    TEST_ASSERT_PTR_OK(pr);
    TEST_ASSERT_EQ(ld_array_count(&arr), 1);
    TEST_ASSERT(!ld_array_is_empty(&arr));

    int32_t *got = ld_array_get(&arr, 0);
    TEST_ASSERT_EQ(*got, 42);
    ld_array_destroy(&arr);
}

static void test_array_push_multiple(void) {
    ld_array arr = ld_array_create(sizeof(int32_t));
    for (int32_t i = 0; i < 100; i++) {
        (void)ld_array_push(&arr, &i);
    }
    TEST_ASSERT_EQ(ld_array_count(&arr), 100);

    for (int32_t i = 0; i < 100; i++) {
        int32_t *got = ld_array_get(&arr, (size_t)i);
        TEST_ASSERT_EQ(*got, i);
    }
    ld_array_destroy(&arr);
}

static void test_array_pop(void) {
    ld_array arr = ld_array_create(sizeof(int32_t));
    int32_t val = 99;
    (void)ld_array_push(&arr, &val);

    int32_t out = 0;
    bool ok = ld_array_pop(&arr, &out);
    TEST_ASSERT(ok);
    TEST_ASSERT_EQ(out, 99);
    TEST_ASSERT_EQ(ld_array_count(&arr), 0);
    ld_array_destroy(&arr);
}

static void test_array_pop_empty(void) {
    ld_array arr = ld_array_create(sizeof(int32_t));
    int32_t out = 0;
    bool ok = ld_array_pop(&arr, &out);
    TEST_ASSERT(!ok);
    ld_array_destroy(&arr);
}

static void test_array_clear(void) {
    ld_array arr = ld_array_create(sizeof(int32_t));
    int32_t val = 1;
    (void)ld_array_push(&arr, &val);
    (void)ld_array_push(&arr, &val);
    (void)ld_array_push(&arr, &val);
    TEST_ASSERT_EQ(ld_array_count(&arr), 3);

    ld_array_clear(&arr);
    TEST_ASSERT_EQ(ld_array_count(&arr), 0);
    TEST_ASSERT(ld_array_is_empty(&arr));
    ld_array_destroy(&arr);
}

static void test_array_insert(void) {
    ld_array arr = ld_array_create(sizeof(int32_t));
    int32_t vals[] = {10, 20, 30};
    (void)ld_array_push(&arr, &vals[0]);
    (void)ld_array_push(&arr, &vals[2]);

    /* Insert 20 at index 1 */
    lc_result_ptr pr = ld_array_insert(&arr, 1, &vals[1]);
    TEST_ASSERT_PTR_OK(pr);
    TEST_ASSERT_EQ(ld_array_count(&arr), 3);

    TEST_ASSERT_EQ(*(int32_t *)ld_array_get(&arr, 0), 10);
    TEST_ASSERT_EQ(*(int32_t *)ld_array_get(&arr, 1), 20);
    TEST_ASSERT_EQ(*(int32_t *)ld_array_get(&arr, 2), 30);
    ld_array_destroy(&arr);
}

static void test_array_remove(void) {
    ld_array arr = ld_array_create(sizeof(int32_t));
    int32_t vals[] = {10, 20, 30};
    for (int i = 0; i < 3; i++) (void)ld_array_push(&arr, &vals[i]);

    ld_array_remove(&arr, 1); /* remove 20 */
    TEST_ASSERT_EQ(ld_array_count(&arr), 2);
    TEST_ASSERT_EQ(*(int32_t *)ld_array_get(&arr, 0), 10);
    TEST_ASSERT_EQ(*(int32_t *)ld_array_get(&arr, 1), 30);
    ld_array_destroy(&arr);
}

static void test_array_reserve(void) {
    ld_array arr = ld_array_create(sizeof(int32_t));
    TEST_ASSERT_OK(ld_array_reserve(&arr, 1024));
    /* Should be able to push without reallocation */
    for (int32_t i = 0; i < 1024; i++) {
        (void)ld_array_push(&arr, &i);
    }
    TEST_ASSERT_EQ(ld_array_count(&arr), 1024);
    ld_array_destroy(&arr);
}

/* Integer-overflow hardening (H3): oversized reserves must fail cleanly —
 * neither wrap new_cap * element_size into an under-allocation (making every
 * later push an OOB write) nor let the capacity-doubling loop wrap to 0 and
 * spin forever. The array must stay fully usable after the failed reserve. */
static void test_array_reserve_overflow(void) {
    ld_array arr = ld_array_create(sizeof(uint64_t));
    uint64_t v = 42;
    TEST_ASSERT_PTR_OK(ld_array_push(&arr, &v));

    /* new_cap * 8 overflows size_t → must report NOMEM, not under-allocate. */
    TEST_ASSERT_ERR(ld_array_reserve(&arr, SIZE_MAX / 4));

    /* min_capacity beyond SIZE_MAX/2: unchecked doubling wraps to 0 and loops
     * forever. With the clamp this must terminate and fail (alloc rejects). */
    TEST_ASSERT_ERR(ld_array_reserve(&arr, SIZE_MAX - 1));

    /* Array is intact and still functional after the failed reserves. */
    TEST_ASSERT_EQ(ld_array_count(&arr), 1);
    TEST_ASSERT_EQ(*(uint64_t *)ld_array_get(&arr, 0), (uint64_t)42);
    v = 43;
    TEST_ASSERT_PTR_OK(ld_array_push(&arr, &v));
    TEST_ASSERT_EQ(*(uint64_t *)ld_array_get(&arr, 1), (uint64_t)43);

    ld_array_destroy(&arr);
}

static void test_array_destroy(void) {
    ld_array arr = ld_array_create(sizeof(int32_t));
    int32_t val = 1;
    (void)ld_array_push(&arr, &val);
    ld_array_destroy(&arr);
    TEST_ASSERT_EQ(ld_array_count(&arr), 0);
    TEST_ASSERT_NULL(ld_array_data(&arr));
}

/* ========================================================================
 * ld_hashmap tests
 * ======================================================================== */

static void test_hashmap_create(void) {
    ld_hashmap map = ld_hashmap_create();
    TEST_ASSERT_EQ(ld_hashmap_count(&map), 0);
    ld_hashmap_destroy(&map);
}

static void test_hashmap_set_and_get(void) {
    ld_hashmap map = ld_hashmap_create();
    TEST_ASSERT_OK(ld_hashmap_set(&map, "key1", (void *)100));
    TEST_ASSERT_EQ(ld_hashmap_count(&map), 1);

    void *val = ld_hashmap_get(&map, "key1");
    TEST_ASSERT_EQ((uintptr_t)val, 100);
    ld_hashmap_destroy(&map);
}

static void test_hashmap_get_missing(void) {
    ld_hashmap map = ld_hashmap_create();
    void *val = ld_hashmap_get(&map, "nonexistent");
    TEST_ASSERT_NULL(val);
    ld_hashmap_destroy(&map);
}

static void test_hashmap_overwrite(void) {
    ld_hashmap map = ld_hashmap_create();
    (void)ld_hashmap_set(&map, "key", (void *)1);
    (void)ld_hashmap_set(&map, "key", (void *)2);
    TEST_ASSERT_EQ(ld_hashmap_count(&map), 1);
    TEST_ASSERT_EQ((uintptr_t)ld_hashmap_get(&map, "key"), 2);
    ld_hashmap_destroy(&map);
}

static void test_hashmap_remove(void) {
    ld_hashmap map = ld_hashmap_create();
    (void)ld_hashmap_set(&map, "key", (void *)42);
    void *removed = ld_hashmap_remove(&map, "key");
    TEST_ASSERT_EQ((uintptr_t)removed, 42);
    TEST_ASSERT_EQ(ld_hashmap_count(&map), 0);
    TEST_ASSERT_NULL(ld_hashmap_get(&map, "key"));
    ld_hashmap_destroy(&map);
}

static void test_hashmap_remove_missing(void) {
    ld_hashmap map = ld_hashmap_create();
    void *removed = ld_hashmap_remove(&map, "nope");
    TEST_ASSERT_NULL(removed);
    ld_hashmap_destroy(&map);
}

static void test_hashmap_contains(void) {
    ld_hashmap map = ld_hashmap_create();
    (void)ld_hashmap_set(&map, "present", (void *)1);
    TEST_ASSERT(ld_hashmap_contains(&map, "present"));
    TEST_ASSERT(!ld_hashmap_contains(&map, "absent"));
    ld_hashmap_destroy(&map);
}

static void test_hashmap_count(void) {
    ld_hashmap map = ld_hashmap_create();
    TEST_ASSERT_EQ(ld_hashmap_count(&map), 0);
    (void)ld_hashmap_set(&map, "a", (void *)1);
    TEST_ASSERT_EQ(ld_hashmap_count(&map), 1);
    (void)ld_hashmap_set(&map, "b", (void *)2);
    TEST_ASSERT_EQ(ld_hashmap_count(&map), 2);
    ld_hashmap_remove(&map, "a");
    TEST_ASSERT_EQ(ld_hashmap_count(&map), 1);
    ld_hashmap_destroy(&map);
}

/* Callback for iterate test */
static bool _iterate_sum_cb(const char *key, void *value, void *user_data) {
    (void)key;
    uintptr_t *sum = user_data;
    *sum += (uintptr_t)value;
    return true;
}

static void test_hashmap_iterate(void) {
    ld_hashmap map = ld_hashmap_create();
    (void)ld_hashmap_set(&map, "a", (void *)10);
    (void)ld_hashmap_set(&map, "b", (void *)20);
    (void)ld_hashmap_set(&map, "c", (void *)30);

    uintptr_t sum = 0;
    ld_hashmap_iterate(&map, _iterate_sum_cb, &sum);
    TEST_ASSERT_EQ(sum, 60);
    ld_hashmap_destroy(&map);
}

static void test_hashmap_many_keys(void) {
    /*
     * Insert many keys to force hash collisions and table growth.
     * We generate keys like "key_000" .. "key_199" using the format builder.
     */
    ld_hashmap map = ld_hashmap_create();
    char keybuf[16];

    for (uintptr_t i = 0; i < 200; i++) {
        lc_format fmt = lc_format_start(keybuf, sizeof(keybuf));
        lc_format_add_text(&fmt, "key_");
        lc_format_add_unsigned_padded(&fmt, i, 3, '0');
        lc_format_finish(&fmt);

        TEST_ASSERT_OK(ld_hashmap_set(&map, keybuf, (void *)i));
    }
    TEST_ASSERT_EQ(ld_hashmap_count(&map), 200);

    /* Verify all keys are retrievable */
    for (uintptr_t i = 0; i < 200; i++) {
        lc_format fmt = lc_format_start(keybuf, sizeof(keybuf));
        lc_format_add_text(&fmt, "key_");
        lc_format_add_unsigned_padded(&fmt, i, 3, '0');
        lc_format_finish(&fmt);

        void *val = ld_hashmap_get(&map, keybuf);
        TEST_ASSERT_EQ((uintptr_t)val, i);
    }

    ld_hashmap_destroy(&map);
}

static void test_hashmap_destroy(void) {
    ld_hashmap map = ld_hashmap_create();
    (void)ld_hashmap_set(&map, "x", (void *)1);
    (void)ld_hashmap_set(&map, "y", (void *)2);
    ld_hashmap_destroy(&map);
    TEST_ASSERT_EQ(ld_hashmap_count(&map), 0);
}

/* ========================================================================
 * ld_ringbuf tests
 * ======================================================================== */

static void test_ringbuf_create(void) {
    ld_ringbuf ring = ld_ringbuf_create(sizeof(int32_t), 8);
    TEST_ASSERT(ld_ringbuf_is_empty(&ring));
    TEST_ASSERT(!ld_ringbuf_is_full(&ring));
    TEST_ASSERT_EQ(ld_ringbuf_count(&ring), 0);
    ld_ringbuf_destroy(&ring);
}

static void test_ringbuf_push_pop(void) {
    ld_ringbuf ring = ld_ringbuf_create(sizeof(int32_t), 8);
    int32_t val = 42;
    TEST_ASSERT_OK(ld_ringbuf_push(&ring, &val));
    TEST_ASSERT_EQ(ld_ringbuf_count(&ring), 1);

    int32_t out = 0;
    bool ok = ld_ringbuf_pop(&ring, &out);
    TEST_ASSERT(ok);
    TEST_ASSERT_EQ(out, 42);
    TEST_ASSERT_EQ(ld_ringbuf_count(&ring), 0);
    ld_ringbuf_destroy(&ring);
}

static void test_ringbuf_peek(void) {
    ld_ringbuf ring = ld_ringbuf_create(sizeof(int32_t), 8);
    int32_t val = 77;
    (void)ld_ringbuf_push(&ring, &val);

    int32_t *peeked = ld_ringbuf_peek(&ring);
    TEST_ASSERT_NOT_NULL(peeked);
    TEST_ASSERT_EQ(*peeked, 77);
    /* Count should not change */
    TEST_ASSERT_EQ(ld_ringbuf_count(&ring), 1);
    ld_ringbuf_destroy(&ring);
}

static void test_ringbuf_peek_empty(void) {
    ld_ringbuf ring = ld_ringbuf_create(sizeof(int32_t), 8);
    TEST_ASSERT_NULL(ld_ringbuf_peek(&ring));
    ld_ringbuf_destroy(&ring);
}

static void test_ringbuf_pop_empty(void) {
    ld_ringbuf ring = ld_ringbuf_create(sizeof(int32_t), 8);
    int32_t out = 0;
    bool ok = ld_ringbuf_pop(&ring, &out);
    TEST_ASSERT(!ok);
    ld_ringbuf_destroy(&ring);
}

static void test_ringbuf_full(void) {
    ld_ringbuf ring = ld_ringbuf_create(sizeof(int32_t), 4);
    /* Capacity is next power of 2, so 4 */
    for (int32_t i = 0; i < 4; i++) {
        TEST_ASSERT_OK(ld_ringbuf_push(&ring, &i));
    }
    TEST_ASSERT(ld_ringbuf_is_full(&ring));

    /* Push should fail when full */
    int32_t extra = 99;
    TEST_ASSERT_ERR(ld_ringbuf_push(&ring, &extra));
    ld_ringbuf_destroy(&ring);
}

static void test_ringbuf_wraparound(void) {
    /*
     * Fill, drain half, fill again to exercise wrap-around.
     * Capacity = 4 (power of 2).
     */
    ld_ringbuf ring = ld_ringbuf_create(sizeof(int32_t), 4);

    /* Push 4 elements: 0, 1, 2, 3 */
    for (int32_t i = 0; i < 4; i++) {
        (void)ld_ringbuf_push(&ring, &i);
    }

    /* Pop 2 elements: should get 0, 1 */
    int32_t out;
    ld_ringbuf_pop(&ring, &out);
    TEST_ASSERT_EQ(out, 0);
    ld_ringbuf_pop(&ring, &out);
    TEST_ASSERT_EQ(out, 1);

    /* Now count=2, push 2 more: 10, 11 (these wrap around) */
    int32_t v10 = 10, v11 = 11;
    TEST_ASSERT_OK(ld_ringbuf_push(&ring, &v10));
    TEST_ASSERT_OK(ld_ringbuf_push(&ring, &v11));
    TEST_ASSERT_EQ(ld_ringbuf_count(&ring), 4);

    /* Pop all: should get 2, 3, 10, 11 */
    ld_ringbuf_pop(&ring, &out);
    TEST_ASSERT_EQ(out, 2);
    ld_ringbuf_pop(&ring, &out);
    TEST_ASSERT_EQ(out, 3);
    ld_ringbuf_pop(&ring, &out);
    TEST_ASSERT_EQ(out, 10);
    ld_ringbuf_pop(&ring, &out);
    TEST_ASSERT_EQ(out, 11);

    TEST_ASSERT(ld_ringbuf_is_empty(&ring));
    ld_ringbuf_destroy(&ring);
}

static void test_ringbuf_clear(void) {
    ld_ringbuf ring = ld_ringbuf_create(sizeof(int32_t), 8);
    int32_t val = 1;
    (void)ld_ringbuf_push(&ring, &val);
    (void)ld_ringbuf_push(&ring, &val);
    ld_ringbuf_clear(&ring);
    TEST_ASSERT(ld_ringbuf_is_empty(&ring));
    TEST_ASSERT_EQ(ld_ringbuf_count(&ring), 0);
    ld_ringbuf_destroy(&ring);
}

static void test_ringbuf_destroy(void) {
    ld_ringbuf ring = ld_ringbuf_create(sizeof(int32_t), 8);
    int32_t val = 5;
    (void)ld_ringbuf_push(&ring, &val);
    ld_ringbuf_destroy(&ring);
    TEST_ASSERT_NULL(ring.data);
}

/* ===== M5: single-producer / single-consumer across threads =====
 *
 * A producer thread pushes 0..N-1 through a small ring while the consumer (this
 * thread) pops them. A missing release on `tail` (or acquire on the reader)
 * would let the consumer observe a bumped index before the slot write, reading
 * torn/garbage data; a lost or duplicated slot would break the strict 0,1,2,...
 * sequence. The small ring forces thousands of wrap-arounds so the SPSC
 * hand-off is exercised heavily. (On strongly-ordered x86 a missing barrier may
 * not surface at runtime, but the fix is required by the C memory model — a
 * data race on plain size_t indices is UB the compiler may reorder at -O2.)
 */
#define SPSC_N 100000
static ld_ringbuf spsc_ring;

static int32_t spsc_producer(void *arg) {
    (void)arg;
    for (int32_t i = 0; i < SPSC_N; i++) {
        while (lc_is_err(ld_ringbuf_push(&spsc_ring, &i))) {
            /* ring full — spin until the consumer frees a slot */
        }
    }
    return 0;
}

static void test_ringbuf_spsc_concurrent(void) {
    spsc_ring = ld_ringbuf_create(sizeof(int32_t), 64);  /* small => many wraps */
    TEST_ASSERT_NOT_NULL(spsc_ring.data);

    lc_thread prod;
    TEST_ASSERT_OK(lc_thread_create(&prod, spsc_producer, NULL));

    int32_t expected = 0;
    while (expected < SPSC_N) {
        int32_t v;
        if (ld_ringbuf_pop(&spsc_ring, &v)) {
            TEST_ASSERT_EQ(v, expected);  /* in order, no gaps, no garbage */
            expected++;
        }
    }

    lc_thread_join(&prod);
    TEST_ASSERT_EQ(expected, SPSC_N);
    TEST_ASSERT(ld_ringbuf_is_empty(&spsc_ring));
    ld_ringbuf_destroy(&spsc_ring);
}

static void test_ringbuf_fifo_order(void) {
    ld_ringbuf ring = ld_ringbuf_create(sizeof(int32_t), 16);
    for (int32_t i = 0; i < 10; i++) {
        (void)ld_ringbuf_push(&ring, &i);
    }
    for (int32_t i = 0; i < 10; i++) {
        int32_t out;
        ld_ringbuf_pop(&ring, &out);
        TEST_ASSERT_EQ(out, i);
    }
    ld_ringbuf_destroy(&ring);
}

/* ========================================================================
 * ld_list tests
 * ======================================================================== */

typedef struct {
    int value;
    ld_list_node node;
} test_item;

static void test_list_init(void) {
    ld_list list;
    ld_list_init(&list);
    TEST_ASSERT(ld_list_is_empty(&list));
    TEST_ASSERT_EQ(ld_list_count(&list), 0);
    TEST_ASSERT_NULL(ld_list_front(&list));
    TEST_ASSERT_NULL(ld_list_back(&list));
}

static void test_list_push_front(void) {
    ld_list list;
    ld_list_init(&list);

    test_item a = { .value = 10 };
    test_item b = { .value = 20 };

    ld_list_push_front(&list, &a.node);
    ld_list_push_front(&list, &b.node);

    TEST_ASSERT_EQ(ld_list_count(&list), 2);
    TEST_ASSERT(!ld_list_is_empty(&list));

    /* Front should be b (pushed last to front) */
    ld_list_node *front = ld_list_front(&list);
    test_item *front_item = ld_list_entry(front, test_item, node);
    TEST_ASSERT_EQ(front_item->value, 20);

    /* Back should be a */
    ld_list_node *back = ld_list_back(&list);
    test_item *back_item = ld_list_entry(back, test_item, node);
    TEST_ASSERT_EQ(back_item->value, 10);
}

static void test_list_push_back(void) {
    ld_list list;
    ld_list_init(&list);

    test_item a = { .value = 10 };
    test_item b = { .value = 20 };

    ld_list_push_back(&list, &a.node);
    ld_list_push_back(&list, &b.node);

    TEST_ASSERT_EQ(ld_list_count(&list), 2);

    /* Front should be a (pushed first) */
    ld_list_node *front = ld_list_front(&list);
    test_item *front_item = ld_list_entry(front, test_item, node);
    TEST_ASSERT_EQ(front_item->value, 10);

    /* Back should be b */
    ld_list_node *back = ld_list_back(&list);
    test_item *back_item = ld_list_entry(back, test_item, node);
    TEST_ASSERT_EQ(back_item->value, 20);
}

static void test_list_pop_front(void) {
    ld_list list;
    ld_list_init(&list);

    test_item a = { .value = 10 };
    test_item b = { .value = 20 };

    ld_list_push_back(&list, &a.node);
    ld_list_push_back(&list, &b.node);

    ld_list_node *popped = ld_list_pop_front(&list);
    test_item *item = ld_list_entry(popped, test_item, node);
    TEST_ASSERT_EQ(item->value, 10);
    TEST_ASSERT_EQ(ld_list_count(&list), 1);
}

static void test_list_pop_back(void) {
    ld_list list;
    ld_list_init(&list);

    test_item a = { .value = 10 };
    test_item b = { .value = 20 };

    ld_list_push_back(&list, &a.node);
    ld_list_push_back(&list, &b.node);

    ld_list_node *popped = ld_list_pop_back(&list);
    test_item *item = ld_list_entry(popped, test_item, node);
    TEST_ASSERT_EQ(item->value, 20);
    TEST_ASSERT_EQ(ld_list_count(&list), 1);
}

static void test_list_pop_empty(void) {
    ld_list list;
    ld_list_init(&list);
    TEST_ASSERT_NULL(ld_list_pop_front(&list));
    TEST_ASSERT_NULL(ld_list_pop_back(&list));
}

static void test_list_remove(void) {
    ld_list list;
    ld_list_init(&list);

    test_item a = { .value = 10 };
    test_item b = { .value = 20 };
    test_item c = { .value = 30 };

    ld_list_push_back(&list, &a.node);
    ld_list_push_back(&list, &b.node);
    ld_list_push_back(&list, &c.node);

    /* Remove middle element */
    ld_list_remove(&list, &b.node);
    TEST_ASSERT_EQ(ld_list_count(&list), 2);

    ld_list_node *front = ld_list_front(&list);
    test_item *front_item = ld_list_entry(front, test_item, node);
    TEST_ASSERT_EQ(front_item->value, 10);

    ld_list_node *back = ld_list_back(&list);
    test_item *back_item = ld_list_entry(back, test_item, node);
    TEST_ASSERT_EQ(back_item->value, 30);
}

static void test_list_for_each(void) {
    ld_list list;
    ld_list_init(&list);

    test_item items[5];
    for (int i = 0; i < 5; i++) {
        items[i].value = (i + 1) * 10;
        ld_list_push_back(&list, &items[i].node);
    }

    /* Sum values by iterating */
    int sum = 0;
    ld_list_node *n;
    ld_list_for_each(n, &list) {
        test_item *it = ld_list_entry(n, test_item, node);
        sum += it->value;
    }
    /* 10 + 20 + 30 + 40 + 50 = 150 */
    TEST_ASSERT_EQ(sum, 150);
}

static void test_list_is_empty(void) {
    ld_list list;
    ld_list_init(&list);
    TEST_ASSERT(ld_list_is_empty(&list));

    test_item a = { .value = 1 };
    ld_list_push_back(&list, &a.node);
    TEST_ASSERT(!ld_list_is_empty(&list));

    ld_list_pop_front(&list);
    TEST_ASSERT(ld_list_is_empty(&list));
}

static void test_list_count(void) {
    ld_list list;
    ld_list_init(&list);
    TEST_ASSERT_EQ(ld_list_count(&list), 0);

    test_item a = { .value = 1 };
    test_item b = { .value = 2 };
    test_item c = { .value = 3 };

    ld_list_push_back(&list, &a.node);
    TEST_ASSERT_EQ(ld_list_count(&list), 1);
    ld_list_push_back(&list, &b.node);
    TEST_ASSERT_EQ(ld_list_count(&list), 2);
    ld_list_push_back(&list, &c.node);
    TEST_ASSERT_EQ(ld_list_count(&list), 3);

    ld_list_pop_front(&list);
    TEST_ASSERT_EQ(ld_list_count(&list), 2);
}

static void test_list_front_back(void) {
    ld_list list;
    ld_list_init(&list);

    test_item a = { .value = 100 };
    ld_list_push_back(&list, &a.node);

    /* Single element: front and back should be the same */
    ld_list_node *f = ld_list_front(&list);
    ld_list_node *b = ld_list_back(&list);
    TEST_ASSERT_EQ(f, b);

    test_item *fi = ld_list_entry(f, test_item, node);
    TEST_ASSERT_EQ(fi->value, 100);
}

/* ===== main ===== */

/* ld_list_remove must be a no-op on a node that is not linked (already removed,
 * or never pushed) — otherwise a double remove corrupts the count and pointers. */
static void test_list_remove_idempotent(void) {
    ld_list list;
    ld_list_init(&list);
    ld_list_node a = {0}, b = {0}, unlinked = {0};

    ld_list_push_back(&list, &a);
    ld_list_push_back(&list, &b);
    TEST_ASSERT_EQ(ld_list_count(&list), (size_t)2);

    ld_list_remove(&list, &a);
    TEST_ASSERT_EQ(ld_list_count(&list), (size_t)1);
    ld_list_remove(&list, &a);                         /* double remove: no-op */
    TEST_ASSERT_EQ(ld_list_count(&list), (size_t)1);
    ld_list_remove(&list, &unlinked);                  /* never pushed: no-op */
    TEST_ASSERT_EQ(ld_list_count(&list), (size_t)1);

    ld_list_remove(&list, &b);
    TEST_ASSERT_EQ(ld_list_count(&list), (size_t)0);
}

int main(int argc, char **argv, char **envp) {
    (void)envp;
    test_init(argc, argv);

    /* Array tests */
    TEST_RUN(test_array_create);
    TEST_RUN(test_array_push_and_get);
    TEST_RUN(test_array_push_multiple);
    TEST_RUN(test_array_pop);
    TEST_RUN(test_array_pop_empty);
    TEST_RUN(test_array_clear);
    TEST_RUN(test_array_insert);
    TEST_RUN(test_array_remove);
    TEST_RUN(test_array_reserve);
    TEST_RUN(test_array_reserve_overflow);
    TEST_RUN(test_array_destroy);

    /* HashMap tests */
    TEST_RUN(test_hashmap_create);
    TEST_RUN(test_hashmap_set_and_get);
    TEST_RUN(test_hashmap_get_missing);
    TEST_RUN(test_hashmap_overwrite);
    TEST_RUN(test_hashmap_remove);
    TEST_RUN(test_hashmap_remove_missing);
    TEST_RUN(test_hashmap_contains);
    TEST_RUN(test_hashmap_count);
    TEST_RUN(test_hashmap_iterate);
    TEST_RUN(test_hashmap_many_keys);
    TEST_RUN(test_hashmap_destroy);

    /* RingBuffer tests */
    TEST_RUN(test_ringbuf_create);
    TEST_RUN(test_ringbuf_push_pop);
    TEST_RUN(test_ringbuf_peek);
    TEST_RUN(test_ringbuf_peek_empty);
    TEST_RUN(test_ringbuf_pop_empty);
    TEST_RUN(test_ringbuf_full);
    TEST_RUN(test_ringbuf_wraparound);
    TEST_RUN(test_ringbuf_clear);
    TEST_RUN(test_ringbuf_destroy);
    TEST_RUN(test_ringbuf_fifo_order);
    TEST_RUN(test_ringbuf_spsc_concurrent);

    /* List tests */
    TEST_RUN(test_list_init);
    TEST_RUN(test_list_push_front);
    TEST_RUN(test_list_push_back);
    TEST_RUN(test_list_pop_front);
    TEST_RUN(test_list_pop_back);
    TEST_RUN(test_list_pop_empty);
    TEST_RUN(test_list_remove);
    TEST_RUN(test_list_for_each);
    TEST_RUN(test_list_is_empty);
    TEST_RUN(test_list_count);
    TEST_RUN(test_list_front_back);
    TEST_RUN(test_list_remove_idempotent);

    return test_main();
}
