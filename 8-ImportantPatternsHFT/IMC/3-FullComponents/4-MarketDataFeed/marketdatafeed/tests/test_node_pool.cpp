// =============================================================================
// tests/test_node_pool.cpp
//
// PURPOSE
//   Cover the fixed-capacity node pool that backs the order book's order nodes.
//   This is the project's concrete low-latency allocation strategy: one allocation at
//   construction, index-based handles afterwards, and an explicit failure when the
//   pool is exhausted.
//
// WHY THESE TESTS EXIST
//   `new`/`delete` per order is the default that a market-data feed cannot afford:
//   it takes an unpredictable path through the allocator, touches cold memory, and
//   fragments over a trading day. The pool replaces that with a free list of indices,
//   which also makes handles 4 bytes instead of 8 and keeps nodes contiguous.
//
//   Exhaustion policy is a DESIGN DECISION, not an oversight: the pool refuses rather
//   than grows, because growing would invalidate every index the book is holding.
//   The book turns that refusal into Status::PoolExhausted, which the pipeline
//   escalates to a recovery condition.
// =============================================================================
#include <vector>

#include "mdfeed/book/node_pool.hpp"
#include "test_framework.hpp"

namespace {

struct Item {
    int value{0};
    mdfeed::NodeIndex next{mdfeed::kNullNode};
};

}  // namespace

MDFEED_TEST(allocate_and_access) {
    mdfeed::book::NodePool<Item> pool(4);
    CHECK_EQ(pool.capacity(), std::size_t{4});
    CHECK_EQ(pool.in_use(), std::size_t{0});
    CHECK_EQ(pool.available(), std::size_t{4});

    mdfeed::NodeIndex a = mdfeed::kNullNode;
    REQUIRE(pool.allocate(a));
    CHECK(pool.valid(a));
    pool[a].value = 42;
    CHECK_EQ(pool[a].value, 42);
    CHECK_EQ(pool.in_use(), std::size_t{1});
}

MDFEED_TEST(exhaustion_is_reported_not_grown) {
    mdfeed::book::NodePool<Item> pool(3);
    std::vector<mdfeed::NodeIndex> handles;
    for (int i = 0; i < 3; ++i) {
        mdfeed::NodeIndex h = mdfeed::kNullNode;
        REQUIRE(pool.allocate(h));
        handles.push_back(h);
    }
    mdfeed::NodeIndex overflow = mdfeed::kNullNode;
    CHECK(!pool.allocate(overflow));
    CHECK_EQ(overflow, mdfeed::kNullNode);  // untouched on failure
    CHECK_EQ(pool.capacity(), std::size_t{3});
    CHECK_EQ(pool.available(), std::size_t{0});
}

MDFEED_TEST(deallocate_makes_slots_reusable) {
    mdfeed::book::NodePool<Item> pool(2);
    mdfeed::NodeIndex a = mdfeed::kNullNode;
    mdfeed::NodeIndex b = mdfeed::kNullNode;
    REQUIRE(pool.allocate(a));
    REQUIRE(pool.allocate(b));
    pool.deallocate(a);
    CHECK_EQ(pool.in_use(), std::size_t{1});

    mdfeed::NodeIndex c = mdfeed::kNullNode;
    REQUIRE(pool.allocate(c));
    CHECK_EQ(c, a);  // LIFO free list: the most recently freed slot comes back first,
                     // which is also the slot most likely still in cache
    CHECK_EQ(pool.in_use(), std::size_t{2});
}

MDFEED_TEST(high_water_mark_supports_capacity_planning) {
    // The high-water mark is what you look at to decide the production capacity.
    // Sizing a pool by guesswork is how you discover PoolExhausted at the open.
    mdfeed::book::NodePool<Item> pool(8);
    std::vector<mdfeed::NodeIndex> handles;
    for (int i = 0; i < 5; ++i) {
        mdfeed::NodeIndex h = mdfeed::kNullNode;
        REQUIRE(pool.allocate(h));
        handles.push_back(h);
    }
    CHECK_EQ(pool.high_water(), std::size_t{5});
    for (const mdfeed::NodeIndex h : handles) {
        pool.deallocate(h);
    }
    CHECK_EQ(pool.in_use(), std::size_t{0});
    CHECK_EQ(pool.high_water(), std::size_t{5});  // remembers the peak
}

MDFEED_TEST(indices_stay_valid_across_churn) {
    // Index handles remain meaningful for the pool's whole life because the backing
    // storage is never reallocated. A pointer-based pool that grew would dangle here.
    mdfeed::book::NodePool<Item> pool(16);
    mdfeed::NodeIndex kept = mdfeed::kNullNode;
    REQUIRE(pool.allocate(kept));
    pool[kept].value = 7;

    for (int round = 0; round < 100; ++round) {
        mdfeed::NodeIndex temp = mdfeed::kNullNode;
        REQUIRE(pool.allocate(temp));
        pool[temp].value = round;
        pool.deallocate(temp);
    }
    CHECK_EQ(pool[kept].value, 7);
    CHECK(pool.valid(kept));
}

MDFEED_TEST(null_index_is_never_valid) {
    mdfeed::book::NodePool<Item> pool(2);
    CHECK(!pool.valid(mdfeed::kNullNode));
    CHECK(!pool.valid(1000));
}

MDFEED_TEST_MAIN("node_pool")
