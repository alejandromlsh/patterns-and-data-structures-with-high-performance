// =============================================================================
// tests/test_instrument_map.cpp
//
// PURPOSE
//   Cover the reference-data step between decoding and book maintenance: mapping a
//   venue instrument id to local state (symbol, price scale, lot size, trading state)
//   and to a DENSE index used to reach the book without a hash lookup.
//
// WHY THESE TESTS EXIST
//   The instrument map is the boundary between "the venue's identifier space" and
//   "our arrays". Two properties matter: an unknown instrument must be *rejected*
//   rather than silently create a book, and the dense index must be stable, because
//   the order-owner index and the book vector both depend on it.
// =============================================================================
#include <string_view>

#include "mdfeed/instrument/instrument_map.hpp"
#include "mdfeed/protocol/wire_format.hpp"
#include "test_framework.hpp"

namespace {

mdfeed::protocol::FeedMessage definition(mdfeed::InstrumentId id, const char* symbol,
                                        std::uint32_t scale = 100, std::uint32_t lot = 1) {
    mdfeed::protocol::FeedMessage msg{};
    msg.type = mdfeed::protocol::MessageType::InstrumentDefinition;
    msg.instrument = id;
    msg.price_scale = scale;
    msg.lot_size = lot;
    for (std::size_t i = 0; i < msg.symbol.size() && symbol[i] != '\0'; ++i) {
        msg.symbol[i] = symbol[i];
    }
    return msg;
}

}  // namespace

MDFEED_TEST(define_then_find) {
    mdfeed::instrument::InstrumentMap map(8);
    CHECK_EQ(map.define(definition(7, "ACME", 100, 10)), mdfeed::Status::Ok);
    CHECK_EQ(map.size(), std::size_t{1});

    const auto* info = map.find(7);
    REQUIRE(info != nullptr);
    CHECK_EQ(info->id, mdfeed::InstrumentId{7});
    CHECK_EQ(info->price_scale, std::uint32_t{100});
    CHECK_EQ(info->lot_size, std::uint32_t{10});
    CHECK(std::string_view(info->symbol.data(), 4) == "ACME");
}

MDFEED_TEST(unknown_instrument_is_not_silently_created) {
    // Auto-creating on first use is tempting and wrong: it hides the real problem
    // (we joined mid-session and need a snapshot) and it lets a corrupt id allocate.
    mdfeed::instrument::InstrumentMap map(8);
    CHECK(map.find(1234) == nullptr);
    std::uint32_t dense = 99;
    CHECK(!map.dense_index(1234, dense));
    CHECK_EQ(dense, std::uint32_t{99});  // untouched on failure
    CHECK_EQ(map.size(), std::size_t{0});
}

MDFEED_TEST(duplicate_definition_is_reported_not_applied_twice) {
    // Snapshots repeat reference data, so duplicates are expected. They must not
    // consume a second dense slot, which would orphan the first book.
    mdfeed::instrument::InstrumentMap map(8);
    CHECK_EQ(map.define(definition(3, "AAA")), mdfeed::Status::Ok);
    std::uint32_t first = 0;
    CHECK(map.dense_index(3, first));
    CHECK_EQ(map.define(definition(3, "AAA")), mdfeed::Status::DuplicateInstrument);
    std::uint32_t again = 0;
    CHECK(map.dense_index(3, again));
    CHECK_EQ(again, first);
    CHECK_EQ(map.size(), std::size_t{1});
}

MDFEED_TEST(dense_indices_are_sequential_and_stable) {
    mdfeed::instrument::InstrumentMap map(8);
    CHECK_EQ(map.define(definition(100, "AAA")), mdfeed::Status::Ok);
    CHECK_EQ(map.define(definition(5, "BBB")), mdfeed::Status::Ok);
    CHECK_EQ(map.define(definition(90210, "CCC")), mdfeed::Status::Ok);

    std::uint32_t a = 0;
    std::uint32_t b = 0;
    std::uint32_t c = 0;
    CHECK(map.dense_index(100, a));
    CHECK(map.dense_index(5, b));
    CHECK(map.dense_index(90210, c));
    CHECK_EQ(a, std::uint32_t{0});
    CHECK_EQ(b, std::uint32_t{1});
    CHECK_EQ(c, std::uint32_t{2});

    // at_dense() is the inverse mapping used on the hot path. It returns a reference
    // and does no bounds checking, which is why callers must obtain the index from
    // dense_index() rather than inventing one.
    CHECK_EQ(map.at_dense(1).id, mdfeed::InstrumentId{5});
    CHECK_EQ(map.at_dense(2).id, mdfeed::InstrumentId{90210});
}

MDFEED_TEST(capacity_is_bounded_and_exhaustion_is_reported) {
    // Preallocation means a bounded table. Exhaustion is a status, not a resize:
    // resizing would invalidate the dense indices other components are holding.
    mdfeed::instrument::InstrumentMap map(2);
    CHECK_EQ(map.define(definition(1, "A")), mdfeed::Status::Ok);
    CHECK_EQ(map.define(definition(2, "B")), mdfeed::Status::Ok);
    CHECK_EQ(map.define(definition(3, "C")), mdfeed::Status::InstrumentTableFull);
    CHECK_EQ(map.size(), std::size_t{2});
    CHECK_EQ(map.capacity(), std::size_t{2});
}

MDFEED_TEST(trading_state_transitions) {
    mdfeed::instrument::InstrumentMap map(4);
    CHECK_EQ(map.define(definition(11, "HALT")), mdfeed::Status::Ok);
    CHECK_EQ(map.find(11)->state, mdfeed::protocol::TradingState::PreOpen);
    CHECK_EQ(map.set_state(11, mdfeed::protocol::TradingState::Open), mdfeed::Status::Ok);
    CHECK_EQ(map.find(11)->state, mdfeed::protocol::TradingState::Open);
    CHECK_EQ(map.set_state(11, mdfeed::protocol::TradingState::Halted), mdfeed::Status::Ok);
    CHECK_EQ(map.find(11)->state, mdfeed::protocol::TradingState::Halted);
    // A halt does NOT clear the book: resting orders remain, and that is what the
    // venue reports. Clearing on halt is a venue-specific rule to confirm, not assume.
    CHECK_EQ(map.set_state(999, mdfeed::protocol::TradingState::Open),
             mdfeed::Status::UnknownInstrument);
}

MDFEED_TEST(invalid_instrument_id_is_rejected) {
    mdfeed::instrument::InstrumentMap map(4);
    CHECK(!ok(map.define(definition(mdfeed::kInvalidInstrumentId, "ZERO"))));
}

MDFEED_TEST_MAIN("instrument_map")
