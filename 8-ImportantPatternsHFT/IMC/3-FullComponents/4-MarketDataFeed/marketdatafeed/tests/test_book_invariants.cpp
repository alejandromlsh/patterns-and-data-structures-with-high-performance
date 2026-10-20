// =============================================================================
// tests/test_book_invariants.cpp
//
// PURPOSE
//   Test the invariant CHECKER itself, by deliberately corrupting book internals
//   through the test-only hooks and asserting that each violation is reported.
//
// WHY THIS SUITE MATTERS MORE THAN IT LOOKS
//   test_order_book.cpp calls check_invariants() after every mutation. Those
//   assertions are only worth something if the checker actually detects breakage.
//   A checker that always returns "ok" would make the entire book suite pass while
//   proving nothing. So this suite shows the checker a broken book on purpose.
//
//   This is also how the same code earns its place in production: compiled in under
//   an audit/debug build and run on a timer or on state transitions, never in the
//   hot path (it is O(orders), which is fine once a second and fatal per message).
//
// THE INVARIANTS (mirrored from order_book.hpp)
//   I1  the order index size equals the number of nodes reachable from all levels
//   I2  every level member is in the index, at the right node, price and side
//   I3  a level's aggregate quantity and order count equal the sum/count of members
//   I4  no empty level is left in the price map
//   I6  no live order has zero quantity
//   I7  head/tail/prev/next form a consistent doubly linked list
//   +   pool occupancy equals the live order count
//   +   crossed book (data quality, not structure)
// =============================================================================
#include "mdfeed/book/book_invariants.hpp"
#include "mdfeed/book/order_book.hpp"
#include "test_framework.hpp"

namespace bk = mdfeed::book;

namespace {

// A small, healthy book: two bid levels (one with two orders), two ask levels.
bk::OrderBook healthy_book() {
    bk::OrderBook book(1, 32);
    bk::MutationResult r{};
    (void)book.add_order(1, mdfeed::Side::Buy, 100, 10, r);
    (void)book.add_order(2, mdfeed::Side::Buy, 100, 20, r);
    (void)book.add_order(3, mdfeed::Side::Buy, 99, 30, r);
    (void)book.add_order(4, mdfeed::Side::Sell, 110, 40, r);
    (void)book.add_order(5, mdfeed::Side::Sell, 111, 50, r);
    return book;
}

}  // namespace

MDFEED_TEST(healthy_book_reports_no_violations) {
    const auto book = healthy_book();
    const auto report = bk::check_invariants(book);
    CHECK(report.ok());
    CHECK(report.structurally_sound());
    CHECK_EQ(report.violations, std::uint32_t{0});
    CHECK_EQ(report.orders_walked, std::size_t{5});
    CHECK_EQ(report.levels_walked, std::size_t{4});
    CHECK_EQ(report.total_bid_quantity, mdfeed::Quantity{60});
    CHECK_EQ(report.total_ask_quantity, mdfeed::Quantity{90});
}

MDFEED_TEST(empty_book_is_trivially_consistent) {
    const bk::OrderBook book(1, 8);
    const auto report = bk::check_invariants(book);
    CHECK(report.ok());
    CHECK_EQ(report.orders_walked, std::size_t{0});
    CHECK_EQ(report.levels_walked, std::size_t{0});
}

MDFEED_TEST(level_quantity_desynchronisation_is_detected) {
    // I3. This is the single most common real bug: the order is updated but the
    // level aggregate is not (or vice versa). Top-of-book quantity silently drifts.
    auto book = healthy_book();
    book.test_bids().find(100)->second.total_quantity += 5;

    const auto report = bk::check_invariants(book);
    CHECK(!report.ok());
    CHECK(!report.structurally_sound());
    CHECK(report.has(bk::InvariantFlag::LevelQuantityMismatch));
}

MDFEED_TEST(level_order_count_desynchronisation_is_detected) {
    // I3, the count half. A wrong order_count corrupts published depth even when
    // quantities happen to be right.
    auto book = healthy_book();
    book.test_asks().find(110)->second.order_count = 7;

    const auto report = bk::check_invariants(book);
    CHECK(report.has(bk::InvariantFlag::LevelCountMismatch));
}

MDFEED_TEST(empty_level_left_behind_is_detected) {
    // I4. An empty level that stays in the map becomes a phantom best price: the
    // book advertises a level with zero quantity, and consumers see a bogus TOB.
    auto book = healthy_book();
    auto& level = book.test_bids()[95];  // fabricate an empty level
    level.total_quantity = 0;
    level.order_count = 0;
    level.head = mdfeed::kNullNode;
    level.tail = mdfeed::kNullNode;

    const auto report = bk::check_invariants(book);
    CHECK(report.has(bk::InvariantFlag::EmptyLevelPresent));
}

MDFEED_TEST(order_missing_from_the_index_is_detected) {
    // I2 / I1. The node still hangs off a level but the id lookup is gone, so a
    // later cancel or execute for it would be rejected as UnknownOrderId even though
    // the quantity is still being published.
    auto book = healthy_book();
    book.test_orders().erase(3);

    const auto report = bk::check_invariants(book);
    CHECK(report.has(bk::InvariantFlag::OrderNotInIndex));
    CHECK(report.has(bk::InvariantFlag::OrderIndexSizeMismatch));
}

MDFEED_TEST(index_pointing_at_the_wrong_node_is_detected) {
    // I2. Two ids resolving to one node: a later delete frees a slot that another id
    // still references, which is a use-after-free waiting to happen.
    auto book = healthy_book();
    const mdfeed::NodeIndex node_of_1 = book.test_orders().find(1)->second;
    book.test_orders().find(2)->second = node_of_1;

    const auto report = bk::check_invariants(book);
    CHECK(!report.structurally_sound());
    CHECK(report.has(bk::InvariantFlag::OrderIndexMismatch) ||
          report.has(bk::InvariantFlag::OrderNotInIndex));
}

MDFEED_TEST(node_price_disagreeing_with_its_level_is_detected) {
    // I2. If a node's own price no longer matches the level it lives on, a later
    // unlink looks in the wrong level and corrupts a different price point.
    auto book = healthy_book();
    const mdfeed::NodeIndex idx = book.test_orders().find(4)->second;
    book.test_pool()[idx].price = 999;

    const auto report = bk::check_invariants(book);
    CHECK(report.has(bk::InvariantFlag::OrderPriceMismatch));
}

MDFEED_TEST(node_side_disagreeing_with_its_level_is_detected) {
    // I2. Side is stored on the node so that execute/cancel/delete — which carry no
    // side on the wire — know which map to touch. A wrong side sends the unlink to
    // the opposite book.
    auto book = healthy_book();
    const mdfeed::NodeIndex idx = book.test_orders().find(4)->second;
    book.test_pool()[idx].side = mdfeed::Side::Buy;  // it rests on the ask side

    const auto report = bk::check_invariants(book);
    CHECK(report.has(bk::InvariantFlag::OrderSideMismatch));
}

MDFEED_TEST(zero_quantity_live_order_is_detected) {
    // I6. A zero-quantity resting order should never exist: full executions and full
    // cancels remove the order instead of leaving it at zero.
    auto book = healthy_book();
    const mdfeed::NodeIndex idx = book.test_orders().find(1)->second;
    auto& level = book.test_bids().find(100)->second;
    level.total_quantity -= book.test_pool()[idx].quantity;  // keep I3 satisfied
    book.test_pool()[idx].quantity = 0;

    const auto report = bk::check_invariants(book);
    CHECK(report.has(bk::InvariantFlag::ZeroQuantityOrder));
}

MDFEED_TEST(broken_linked_list_is_detected) {
    // I7. A truncated list means members become unreachable: their quantity is still
    // counted in the aggregate but they can never be walked, so depth and FIFO
    // position both go wrong.
    auto book = healthy_book();
    auto& level = book.test_bids().find(100)->second;
    book.test_pool()[level.head].next = mdfeed::kNullNode;  // drop the second member

    const auto report = bk::check_invariants(book);
    CHECK(!report.structurally_sound());
    CHECK(report.has(bk::InvariantFlag::BrokenLinkedList) ||
          report.has(bk::InvariantFlag::LevelCountMismatch));
}

MDFEED_TEST(tail_not_matching_the_last_node_is_detected) {
    // I7, the tail half. A stale tail makes the next append link onto a node that is
    // no longer last, silently reordering the FIFO queue.
    auto book = healthy_book();
    auto& level = book.test_bids().find(100)->second;
    level.tail = level.head;

    const auto report = bk::check_invariants(book);
    CHECK(report.has(bk::InvariantFlag::BrokenLinkedList));
}

MDFEED_TEST(pool_accounting_mismatch_is_detected) {
    // Leaked pool slots are invisible in book output and eventually exhaust the pool
    // mid-session, which is the worst possible time to discover it.
    auto book = healthy_book();
    mdfeed::NodeIndex leaked = mdfeed::kNullNode;
    REQUIRE(book.test_pool().allocate(leaked));  // allocated but never linked

    const auto report = bk::check_invariants(book);
    CHECK(report.has(bk::InvariantFlag::PoolAccountingMismatch));
}

MDFEED_TEST(crossed_book_is_flagged_but_not_structural) {
    // The one flag that is a data-quality signal rather than corruption: the book is
    // internally perfect, it just shows bid >= ask because the venue told us so (or
    // because we missed an event). Treating it as fatal would halt the feed on a
    // legitimate transient cross; ignoring it entirely would hide a real gap.
    bk::OrderBook book(1, 8);
    bk::MutationResult r{};
    (void)book.add_order(1, mdfeed::Side::Buy, 105, 10, r);
    (void)book.add_order(2, mdfeed::Side::Sell, 105, 10, r);  // equal prices cross

    const auto report = bk::check_invariants(book);
    CHECK(!report.ok());
    CHECK(report.structurally_sound());
    CHECK(report.has(bk::InvariantFlag::CrossedBook));
    CHECK_EQ(report.violations, bk::to_mask(bk::InvariantFlag::CrossedBook));
}

MDFEED_TEST(multiple_violations_accumulate_in_the_bitmask) {
    // Flags are a bitmask rather than a first-error-wins status so that one pass
    // reports everything it found: when a book is broken you want the full picture,
    // not the alphabetically first symptom.
    auto book = healthy_book();
    book.test_bids().find(100)->second.total_quantity += 1;
    book.test_asks().find(110)->second.order_count += 1;

    const auto report = bk::check_invariants(book);
    CHECK(report.has(bk::InvariantFlag::LevelQuantityMismatch));
    CHECK(report.has(bk::InvariantFlag::LevelCountMismatch));
}

MDFEED_TEST(flag_names_are_printable) {
    // Small but real: an invariant failure is only actionable if the log says which.
    CHECK(bk::to_string(bk::InvariantFlag::CrossedBook) != nullptr);
    CHECK(bk::to_string(bk::InvariantFlag::LevelQuantityMismatch) != nullptr);
    CHECK(bk::to_string(bk::InvariantFlag::None) != nullptr);
}

MDFEED_TEST_MAIN("book_invariants")
