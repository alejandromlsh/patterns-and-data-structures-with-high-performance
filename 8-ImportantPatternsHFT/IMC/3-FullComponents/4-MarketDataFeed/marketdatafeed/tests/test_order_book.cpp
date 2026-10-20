// =============================================================================
// tests/test_order_book.cpp
//
// PURPOSE
//   Cover every L3 book operation the feed applies: add, partial execute, full
//   execute, partial cancel, full cancel, delete, replace — plus best bid/ask,
//   top-of-book and aggregated depth.
//
// SCOPE REMINDER (the distinction the interview will probe)
//   This book RECONSTRUCTS what the venue reports. Each operation here corresponds to
//   a message the exchange published about its own book. The book never decides that
//   two orders trade: an execution arrives as an event, it is not computed locally.
//   That decision belongs to the exchange's matching engine, which is a different
//   component in a different process on a different machine and is explicitly not part
//   of this project. The practical consequence is visible in these tests: a crossed
//   book (bid >= ask) is *representable* and merely flagged, because a feed must be
//   able to display whatever the venue tells it, including transient crosses.
//
// WHY THESE TESTS EXIST
//   Every operation touches three structures at once — the order index, the price
//   level, and the intrusive FIFO list. A change that updates two of the three leaves
//   a book that looks fine at top-of-book and is quietly wrong three levels down.
// =============================================================================
#include "mdfeed/book/book_invariants.hpp"
#include "mdfeed/book/order_book.hpp"
#include "test_framework.hpp"

namespace bk = mdfeed::book;

namespace {

constexpr mdfeed::InstrumentId kInstrument = 1;

bk::OrderBook make_book(std::size_t capacity = 64) {
    return bk::OrderBook(kInstrument, capacity);
}

mdfeed::Status add(bk::OrderBook& book, mdfeed::OrderId id, mdfeed::Side side, mdfeed::Price price,
                   mdfeed::Quantity quantity) {
    bk::MutationResult result{};
    return book.add_order(id, side, price, quantity, result);
}

void check_sound(const bk::OrderBook& book) {
    CHECK(bk::check_invariants(book).structurally_sound());
}

}  // namespace

MDFEED_TEST(empty_book_has_no_top_of_book) {
    const auto book = make_book();
    mdfeed::Price price = 0;
    mdfeed::Quantity quantity = 0;
    CHECK(!book.best_bid(price, quantity));
    CHECK(!book.best_ask(price, quantity));

    mdfeed::publish::TopOfBook top{};
    book.top_of_book(top);
    CHECK(!top.has_bid);
    CHECK(!top.has_ask);
    CHECK_EQ(book.live_orders(), std::size_t{0});
}

MDFEED_TEST(add_orders_and_read_top_of_book) {
    auto book = make_book();
    CHECK_EQ(add(book, 1, mdfeed::Side::Buy, 100, 10), mdfeed::Status::Ok);
    CHECK_EQ(add(book, 2, mdfeed::Side::Buy, 101, 5), mdfeed::Status::Ok);   // better bid
    CHECK_EQ(add(book, 3, mdfeed::Side::Sell, 105, 7), mdfeed::Status::Ok);
    CHECK_EQ(add(book, 4, mdfeed::Side::Sell, 104, 3), mdfeed::Status::Ok);  // better ask

    mdfeed::publish::TopOfBook top{};
    book.top_of_book(top);
    CHECK(top.has_bid);
    CHECK(top.has_ask);
    CHECK_EQ(top.bid_price, mdfeed::Price{101});   // highest bid
    CHECK_EQ(top.bid_quantity, mdfeed::Quantity{5});
    CHECK_EQ(top.ask_price, mdfeed::Price{104});   // lowest ask
    CHECK_EQ(top.ask_quantity, mdfeed::Quantity{3});
    CHECK(!top.crossed());
    CHECK_EQ(book.live_orders(), std::size_t{4});
    CHECK_EQ(book.bid_levels(), std::size_t{2});
    CHECK_EQ(book.ask_levels(), std::size_t{2});
    check_sound(book);
}

MDFEED_TEST(duplicate_order_id_is_rejected_without_side_effects) {
    auto book = make_book();
    CHECK_EQ(add(book, 1, mdfeed::Side::Buy, 100, 10), mdfeed::Status::Ok);
    CHECK_EQ(add(book, 1, mdfeed::Side::Sell, 200, 99), mdfeed::Status::DuplicateOrderId);
    // Validate-then-mutate: the rejected add must leave nothing behind.
    CHECK_EQ(book.live_orders(), std::size_t{1});
    CHECK_EQ(book.ask_levels(), std::size_t{0});
    CHECK_EQ(book.order_quantity(1), mdfeed::Quantity{10});
    check_sound(book);
}

MDFEED_TEST(zero_quantity_and_invalid_inputs_are_rejected) {
    auto book = make_book();
    CHECK_EQ(add(book, 1, mdfeed::Side::Buy, 100, 0), mdfeed::Status::ZeroQuantity);
    CHECK_EQ(add(book, mdfeed::kInvalidOrderId, mdfeed::Side::Buy, 100, 5),
             mdfeed::Status::UnknownOrderId);
    CHECK_EQ(add(book, 2, mdfeed::Side::Buy, mdfeed::kInvalidPrice, 5), mdfeed::Status::InvalidPrice);
    CHECK_EQ(book.live_orders(), std::size_t{0});
}

MDFEED_TEST(level_aggregation_sums_members_and_counts_them) {
    auto book = make_book();
    CHECK_EQ(add(book, 1, mdfeed::Side::Buy, 100, 10), mdfeed::Status::Ok);
    CHECK_EQ(add(book, 2, mdfeed::Side::Buy, 100, 15), mdfeed::Status::Ok);
    CHECK_EQ(add(book, 3, mdfeed::Side::Buy, 100, 25), mdfeed::Status::Ok);

    mdfeed::publish::TopOfBook top{};
    book.top_of_book(top);
    CHECK_EQ(top.bid_quantity, mdfeed::Quantity{50});
    CHECK_EQ(top.bid_orders, std::uint32_t{3});
    CHECK_EQ(book.bid_levels(), std::size_t{1});
    check_sound(book);
}

MDFEED_TEST(partial_execution_reduces_order_and_level) {
    auto book = make_book();
    CHECK_EQ(add(book, 1, mdfeed::Side::Sell, 105, 100), mdfeed::Status::Ok);
    bk::MutationResult r{};
    CHECK_EQ(book.execute_order(1, 30, r), mdfeed::Status::Ok);
    CHECK_EQ(r.event_quantity, mdfeed::Quantity{30});
    CHECK_EQ(r.remaining_quantity, mdfeed::Quantity{70});
    CHECK(!r.order_removed);
    CHECK_EQ(r.price, mdfeed::Price{105});
    CHECK_EQ(r.side, mdfeed::Side::Sell);

    mdfeed::publish::TopOfBook top{};
    book.top_of_book(top);
    CHECK_EQ(top.ask_quantity, mdfeed::Quantity{70});
    CHECK_EQ(top.ask_orders, std::uint32_t{1});
    CHECK_EQ(book.order_quantity(1), mdfeed::Quantity{70});
    check_sound(book);
}

MDFEED_TEST(full_execution_removes_order_and_empty_level) {
    auto book = make_book();
    CHECK_EQ(add(book, 1, mdfeed::Side::Sell, 105, 40), mdfeed::Status::Ok);
    CHECK_EQ(add(book, 2, mdfeed::Side::Sell, 106, 10), mdfeed::Status::Ok);

    bk::MutationResult r{};
    CHECK_EQ(book.execute_order(1, 40, r), mdfeed::Status::Ok);
    CHECK(r.order_removed);
    CHECK(r.level_removed);  // it was the only order at 105
    CHECK_EQ(r.remaining_quantity, mdfeed::Quantity{0});
    CHECK(!book.has_order(1));
    CHECK_EQ(book.ask_levels(), std::size_t{1});

    // The next-best level becomes the new best ask. Only NON-EMPTY levels count.
    mdfeed::publish::TopOfBook top{};
    book.top_of_book(top);
    CHECK_EQ(top.ask_price, mdfeed::Price{106});
    check_sound(book);
}

MDFEED_TEST(over_execution_is_rejected_and_changes_nothing) {
    // Executing more than rests is impossible on a healthy feed, so it means our state
    // diverged. Clamping would hide that; rejecting surfaces it.
    auto book = make_book();
    CHECK_EQ(add(book, 1, mdfeed::Side::Buy, 100, 10), mdfeed::Status::Ok);
    bk::MutationResult r{};
    CHECK_EQ(book.execute_order(1, 11, r), mdfeed::Status::QuantityUnderflow);
    CHECK_EQ(book.order_quantity(1), mdfeed::Quantity{10});
    CHECK_EQ(book.execute_order(1, 0, r), mdfeed::Status::ZeroQuantity);
    check_sound(book);
}

MDFEED_TEST(partial_and_full_cancel) {
    auto book = make_book();
    CHECK_EQ(add(book, 1, mdfeed::Side::Buy, 100, 50), mdfeed::Status::Ok);
    CHECK_EQ(add(book, 2, mdfeed::Side::Buy, 100, 20), mdfeed::Status::Ok);

    bk::MutationResult r{};
    CHECK_EQ(book.cancel_order(1, 20, r), mdfeed::Status::Ok);
    CHECK(!r.order_removed);
    CHECK_EQ(r.remaining_quantity, mdfeed::Quantity{30});

    mdfeed::publish::TopOfBook top{};
    book.top_of_book(top);
    CHECK_EQ(top.bid_quantity, mdfeed::Quantity{50});  // 30 + 20
    CHECK_EQ(top.bid_orders, std::uint32_t{2});

    // Cancelling the full remaining quantity removes the order but not the level,
    // because another order still rests there.
    CHECK_EQ(book.cancel_order(1, 30, r), mdfeed::Status::Ok);
    CHECK(r.order_removed);
    CHECK(!r.level_removed);
    CHECK_EQ(book.bid_levels(), std::size_t{1});
    CHECK_EQ(book.live_orders(), std::size_t{1});
    check_sound(book);
}

MDFEED_TEST(delete_removes_the_whole_order) {
    auto book = make_book();
    CHECK_EQ(add(book, 1, mdfeed::Side::Buy, 100, 50), mdfeed::Status::Ok);
    bk::MutationResult r{};
    CHECK_EQ(book.delete_order(1, r), mdfeed::Status::Ok);
    CHECK(r.order_removed);
    CHECK(r.level_removed);
    CHECK_EQ(r.event_quantity, mdfeed::Quantity{50});  // the quantity that left the book
    CHECK_EQ(book.live_orders(), std::size_t{0});
    CHECK_EQ(book.bid_levels(), std::size_t{0});

    // A second delete of the same id is an unknown order, not a silent no-op:
    // this is exactly how a duplicate packet would present if it slipped through.
    CHECK_EQ(book.delete_order(1, r), mdfeed::Status::UnknownOrderId);
    check_sound(book);
}

MDFEED_TEST(unknown_order_operations_are_rejected) {
    auto book = make_book();
    bk::MutationResult r{};
    CHECK_EQ(book.execute_order(42, 1, r), mdfeed::Status::UnknownOrderId);
    CHECK_EQ(book.cancel_order(42, 1, r), mdfeed::Status::UnknownOrderId);
    CHECK_EQ(book.delete_order(42, r), mdfeed::Status::UnknownOrderId);
    CHECK_EQ(book.replace_order(42, 43, 100, 1, r), mdfeed::Status::UnknownOrderId);
}

MDFEED_TEST(replace_moves_price_and_quantity_and_loses_priority) {
    // STATED ASSUMPTIONS for replace in this project:
    //   * the new order keeps the original SIDE (a replace never crosses sides);
    //   * it goes to the BACK of its new level's FIFO queue, i.e. time priority is
    //     lost — the usual venue rule when price or quantity increases;
    //   * new_id may equal old_id (some venues keep the id);
    //   * it is applied as delete-then-add and reuses the same pool slot.
    // Different venues differ here (e.g. priority retained on a quantity decrease),
    // which is why this is a clarifying question, not an assumption to bury in code.
    auto book = make_book();
    CHECK_EQ(add(book, 1, mdfeed::Side::Buy, 100, 10), mdfeed::Status::Ok);
    CHECK_EQ(add(book, 2, mdfeed::Side::Buy, 99, 10), mdfeed::Status::Ok);
    CHECK_EQ(add(book, 3, mdfeed::Side::Buy, 99, 10), mdfeed::Status::Ok);

    bk::MutationResult r{};
    CHECK_EQ(book.replace_order(1, 4, 99, 25, r), mdfeed::Status::Ok);
    CHECK(!book.has_order(1));
    CHECK(book.has_order(4));
    CHECK_EQ(r.price, mdfeed::Price{99});
    CHECK_EQ(r.remaining_quantity, mdfeed::Quantity{25});
    CHECK(r.level_removed);  // level 100 became empty

    mdfeed::publish::TopOfBook top{};
    book.top_of_book(top);
    CHECK_EQ(top.bid_price, mdfeed::Price{99});
    CHECK_EQ(top.bid_quantity, mdfeed::Quantity{45});  // 10 + 10 + 25
    CHECK_EQ(top.bid_orders, std::uint32_t{3});
    CHECK_EQ(book.bid_levels(), std::size_t{1});
    check_sound(book);

    // Pool occupancy is unchanged by a replace: the slot is reused, not recycled.
    CHECK_EQ(book.pool_high_water(), std::size_t{3});
}

MDFEED_TEST(replace_keeping_the_same_id_is_allowed) {
    auto book = make_book();
    CHECK_EQ(add(book, 7, mdfeed::Side::Sell, 200, 5), mdfeed::Status::Ok);
    bk::MutationResult r{};
    CHECK_EQ(book.replace_order(7, 7, 201, 6, r), mdfeed::Status::Ok);
    CHECK(book.has_order(7));
    CHECK_EQ(book.order_quantity(7), mdfeed::Quantity{6});
    check_sound(book);
}

MDFEED_TEST(replace_to_an_existing_id_is_rejected_before_mutation) {
    auto book = make_book();
    CHECK_EQ(add(book, 1, mdfeed::Side::Buy, 100, 10), mdfeed::Status::Ok);
    CHECK_EQ(add(book, 2, mdfeed::Side::Buy, 100, 10), mdfeed::Status::Ok);
    bk::MutationResult r{};
    CHECK_EQ(book.replace_order(1, 2, 101, 5, r), mdfeed::Status::DuplicateOrderId);
    // Nothing must have moved: the old order is still where it was.
    CHECK(book.has_order(1));
    CHECK_EQ(book.order_quantity(1), mdfeed::Quantity{10});
    CHECK_EQ(book.bid_levels(), std::size_t{1});
    check_sound(book);
}

MDFEED_TEST(fifo_order_within_a_level_is_preserved) {
    // FIFO within a level is what makes an L3 book more than an L2 book: it is the
    // information a queue-position model needs. Aggregate depth alone cannot answer
    // "how much is ahead of me".
    auto book = make_book();
    CHECK_EQ(add(book, 10, mdfeed::Side::Buy, 100, 5), mdfeed::Status::Ok);
    CHECK_EQ(add(book, 11, mdfeed::Side::Buy, 100, 6), mdfeed::Status::Ok);
    CHECK_EQ(add(book, 12, mdfeed::Side::Buy, 100, 7), mdfeed::Status::Ok);

    const auto& bids = book.bids();
    const auto it = bids.find(100);
    REQUIRE(it != bids.end());
    const auto& level = it->second;

    // Walk the intrusive list: head is the oldest order, tail the newest.
    mdfeed::NodeIndex cursor = level.head;
    CHECK_EQ(book.pool()[cursor].id, mdfeed::OrderId{10});
    cursor = book.pool()[cursor].next;
    CHECK_EQ(book.pool()[cursor].id, mdfeed::OrderId{11});
    cursor = book.pool()[cursor].next;
    CHECK_EQ(book.pool()[cursor].id, mdfeed::OrderId{12});
    CHECK_EQ(book.pool()[cursor].next, mdfeed::kNullNode);
    CHECK_EQ(book.pool()[level.tail].id, mdfeed::OrderId{12});

    // Removing the middle order must relink both neighbours.
    bk::MutationResult r{};
    CHECK_EQ(book.delete_order(11, r), mdfeed::Status::Ok);
    cursor = bids.find(100)->second.head;
    CHECK_EQ(book.pool()[cursor].id, mdfeed::OrderId{10});
    cursor = book.pool()[cursor].next;
    CHECK_EQ(book.pool()[cursor].id, mdfeed::OrderId{12});
    check_sound(book);
}

MDFEED_TEST(aggregated_depth_is_ordered_and_bounded) {
    auto book = make_book();
    for (int i = 0; i < 10; ++i) {
        CHECK_EQ(add(book, static_cast<mdfeed::OrderId>(100 + i), mdfeed::Side::Buy,
                     static_cast<mdfeed::Price>(1000 - i), 10),
                 mdfeed::Status::Ok);
        CHECK_EQ(add(book, static_cast<mdfeed::OrderId>(200 + i), mdfeed::Side::Sell,
                     static_cast<mdfeed::Price>(1010 + i), 20),
                 mdfeed::Status::Ok);
    }

    mdfeed::publish::DepthSnapshot depth{};
    book.depth(3, depth);
    CHECK_EQ(depth.bid_count, std::uint8_t{3});
    CHECK_EQ(depth.ask_count, std::uint8_t{3});
    CHECK_EQ(depth.bids[0].price, mdfeed::Price{1000});  // descending
    CHECK_EQ(depth.bids[1].price, mdfeed::Price{999});
    CHECK_EQ(depth.bids[2].price, mdfeed::Price{998});
    CHECK_EQ(depth.asks[0].price, mdfeed::Price{1010});  // ascending
    CHECK_EQ(depth.asks[1].price, mdfeed::Price{1011});
    CHECK_EQ(depth.asks[2].price, mdfeed::Price{1012});
    CHECK_EQ(depth.bids[0].quantity, mdfeed::Quantity{10});
    CHECK_EQ(depth.bids[0].order_count, std::uint32_t{1});

    // A request for more levels than the snapshot can hold is clamped, never an
    // overflow: DepthSnapshot is a fixed-size value type so it can be copied to a
    // consumer without allocating.
    book.depth(1000, depth);
    CHECK(depth.bid_count <= mdfeed::publish::kMaxDepthLevels);
    CHECK(depth.ask_count <= mdfeed::publish::kMaxDepthLevels);

    // Fewer levels available than requested is fine too.
    auto thin = make_book();
    CHECK_EQ(add(thin, 1, mdfeed::Side::Buy, 5, 1), mdfeed::Status::Ok);
    mdfeed::publish::DepthSnapshot thin_depth{};
    thin.depth(5, thin_depth);
    CHECK_EQ(thin_depth.bid_count, std::uint8_t{1});
    CHECK_EQ(thin_depth.ask_count, std::uint8_t{0});
}

MDFEED_TEST(crossed_book_is_representable_and_flagged) {
    // A feed must be able to display what the venue reports, including a transient
    // cross seen while a burst of messages is applied. The book does NOT resolve the
    // cross by matching — that would be inventing trades the exchange never printed.
    auto book = make_book();
    CHECK_EQ(add(book, 1, mdfeed::Side::Buy, 105, 10), mdfeed::Status::Ok);
    CHECK_EQ(add(book, 2, mdfeed::Side::Sell, 104, 10), mdfeed::Status::Ok);

    mdfeed::publish::TopOfBook top{};
    book.top_of_book(top);
    CHECK(top.crossed());
    CHECK_EQ(book.live_orders(), std::size_t{2});  // both orders still rest

    const auto report = bk::check_invariants(book);
    CHECK(report.structurally_sound());  // structure is fine...
    CHECK(report.has(bk::InvariantFlag::CrossedBook));  // ...but the data is suspicious
}

MDFEED_TEST(pool_exhaustion_is_reported) {
    auto book = make_book(/*capacity=*/2);
    CHECK_EQ(add(book, 1, mdfeed::Side::Buy, 100, 1), mdfeed::Status::Ok);
    CHECK_EQ(add(book, 2, mdfeed::Side::Buy, 100, 1), mdfeed::Status::Ok);
    CHECK_EQ(add(book, 3, mdfeed::Side::Buy, 100, 1), mdfeed::Status::PoolExhausted);
    CHECK_EQ(book.live_orders(), std::size_t{2});
    check_sound(book);

    // Freeing a slot makes room again.
    bk::MutationResult r{};
    CHECK_EQ(book.delete_order(1, r), mdfeed::Status::Ok);
    CHECK_EQ(add(book, 3, mdfeed::Side::Buy, 100, 1), mdfeed::Status::Ok);
}

MDFEED_TEST(clear_resets_everything) {
    // clear() is what recovery calls before applying an authoritative snapshot.
    auto book = make_book();
    CHECK_EQ(add(book, 1, mdfeed::Side::Buy, 100, 10), mdfeed::Status::Ok);
    CHECK_EQ(add(book, 2, mdfeed::Side::Sell, 110, 10), mdfeed::Status::Ok);
    book.clear();
    CHECK_EQ(book.live_orders(), std::size_t{0});
    CHECK_EQ(book.bid_levels(), std::size_t{0});
    CHECK_EQ(book.ask_levels(), std::size_t{0});
    CHECK_EQ(book.pool().in_use(), std::size_t{0});
    check_sound(book);

    // And the book is immediately usable again with the same ids.
    CHECK_EQ(add(book, 1, mdfeed::Side::Buy, 100, 10), mdfeed::Status::Ok);
}

MDFEED_TEST(book_survives_a_long_deterministic_churn) {
    // A scripted mixed workload: the point is not the numbers but that the invariant
    // check passes after every single mutation.
    auto book = make_book(256);
    mdfeed::OrderId next_id = 1;
    std::uint32_t rng = 12345;  // deterministic LCG: no <random>, no seeds, no surprises
    const auto roll = [&rng](std::uint32_t modulus) {
        rng = rng * 1103515245u + 12345u;
        return (rng >> 16) % modulus;
    };

    std::vector<mdfeed::OrderId> live;
    for (int step = 0; step < 4000; ++step) {
        bk::MutationResult r{};
        const std::uint32_t action = roll(100);
        if (live.empty() || action < 50) {
            const auto side = (roll(2) == 0) ? mdfeed::Side::Buy : mdfeed::Side::Sell;
            const auto price = static_cast<mdfeed::Price>(1000 + roll(20));
            const auto qty = static_cast<mdfeed::Quantity>(1 + roll(100));
            if (book.add_order(next_id, side, price, qty, r) == mdfeed::Status::Ok) {
                live.push_back(next_id);
            }
            ++next_id;
        } else {
            const std::size_t victim = roll(static_cast<std::uint32_t>(live.size()));
            const mdfeed::OrderId id = live[victim];
            const mdfeed::Quantity resting = book.order_quantity(id);
            mdfeed::Status s = mdfeed::Status::Ok;
            const std::uint32_t which = action % 4;
            if (which == 0) {
                s = book.execute_order(id, 1 + (resting > 1 ? roll(static_cast<std::uint32_t>(resting - 1)) : 0), r);
            } else if (which == 1) {
                s = book.cancel_order(id, resting, r);
            } else if (which == 2) {
                s = book.delete_order(id, r);
            } else {
                s = book.replace_order(id, next_id, static_cast<mdfeed::Price>(1000 + roll(20)),
                                       1 + roll(50), r);
                if (s == mdfeed::Status::Ok) {
                    live[victim] = next_id;
                    ++next_id;
                    continue;
                }
            }
            if (s == mdfeed::Status::Ok && r.order_removed) {
                live[victim] = live.back();
                live.pop_back();
            }
        }
        const auto report = bk::check_invariants(book);
        REQUIRE(report.structurally_sound());
    }
    CHECK_EQ(book.live_orders(), live.size());
}

MDFEED_TEST_MAIN("order_book")
