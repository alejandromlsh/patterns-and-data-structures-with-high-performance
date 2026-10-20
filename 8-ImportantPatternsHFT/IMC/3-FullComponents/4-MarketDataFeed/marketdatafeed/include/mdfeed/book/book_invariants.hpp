// =============================================================================
// mdfeed/book/book_invariants.hpp
//
// PURPOSE
//   An independent, O(orders + levels) verifier for every structural invariant of
//   the L3 book. It recomputes aggregates from the raw order nodes and compares
//   them against what the book claims.
//
// RESPONSIBILITY BOUNDARY
//   Verification only: it never repairs the book. Deciding what to do about a
//   violation (log, metric, halt, recover, abort) is policy and lives in the
//   pipeline.
//
// OWNERSHIP
//   Borrows a `const OrderBook&` for the duration of the call. Returns an owning,
//   allocation-free report value.
//
// CONCURRENCY MODEL
//   Read-only; must not run concurrently with a mutation because the book is not
//   internally synchronised.
//
// HOT-PATH STATUS
//   NOT hot. It walks the whole book, so it is for tests, for a debug build, and
//   at most for a periodic audit (e.g. once per second, or after every recovery)
//   in production. Running it per message would be O(n) per event.
//
// ALLOCATION BEHAVIOUR
//   None: a bitmask plus counters, no strings built at runtime.
//
// KEY INVARIANTS (mirrors the I1..I7 list in order_book.hpp)
//   Checked by walking every level's FIFO list once and cross-checking against the
//   order index. Deliberately written *without* reusing the book's own bookkeeping
//   so that a bug in the book cannot hide itself in the checker.
//
// DESIGN ALTERNATIVES
//   * assert() inside the book's mutators: cheaper to write, but disappears in
//     release builds and cannot be exercised as a test assertion. Having a
//     first-class checker means the test suite can assert "after this event stream
//     the book is structurally perfect", which is the strongest statement available.
//   * Property-based / fuzz testing driving random event streams and checking the
//     report after every event: the natural extension of this file and the highest
//     value follow-up; noted in DESIGN_GUIDE.md.
// =============================================================================
#pragma once

#include <cstdint>

#include "mdfeed/book/order_book.hpp"

namespace mdfeed::book {

enum class InvariantFlag : std::uint32_t {
    None = 0,
    OrderIndexSizeMismatch = 1u << 0,   // I1: index size != nodes reachable from levels
    OrderNotInIndex = 1u << 1,          // I2: a level member is missing from the index
    OrderIndexMismatch = 1u << 2,       // I2: index points at a different node
    OrderPriceMismatch = 1u << 3,       // I2: node price != level price
    OrderSideMismatch = 1u << 4,        // I2: node side != level side
    LevelQuantityMismatch = 1u << 5,    // I3: aggregate != sum of members
    LevelCountMismatch = 1u << 6,       // I3: order_count != members walked
    EmptyLevelPresent = 1u << 7,        // I4: level with zero orders still in map
    ZeroQuantityOrder = 1u << 8,        // I6: live order with quantity 0
    BrokenLinkedList = 1u << 9,         // I7: head/tail/prev/next inconsistency
    PoolAccountingMismatch = 1u << 10,  // pool in_use != live order count
    CrossedBook = 1u << 11,             // best bid >= best ask (data-quality signal)
};

[[nodiscard]] constexpr std::uint32_t to_mask(InvariantFlag f) noexcept {
    return static_cast<std::uint32_t>(f);
}

[[nodiscard]] constexpr const char* to_string(InvariantFlag f) noexcept {
    switch (f) {
        case InvariantFlag::None: return "None";
        case InvariantFlag::OrderIndexSizeMismatch: return "OrderIndexSizeMismatch";
        case InvariantFlag::OrderNotInIndex: return "OrderNotInIndex";
        case InvariantFlag::OrderIndexMismatch: return "OrderIndexMismatch";
        case InvariantFlag::OrderPriceMismatch: return "OrderPriceMismatch";
        case InvariantFlag::OrderSideMismatch: return "OrderSideMismatch";
        case InvariantFlag::LevelQuantityMismatch: return "LevelQuantityMismatch";
        case InvariantFlag::LevelCountMismatch: return "LevelCountMismatch";
        case InvariantFlag::EmptyLevelPresent: return "EmptyLevelPresent";
        case InvariantFlag::ZeroQuantityOrder: return "ZeroQuantityOrder";
        case InvariantFlag::BrokenLinkedList: return "BrokenLinkedList";
        case InvariantFlag::PoolAccountingMismatch: return "PoolAccountingMismatch";
        case InvariantFlag::CrossedBook: return "CrossedBook";
    }
    return "Unknown";
}

struct InvariantReport {
    std::uint32_t violations{0};
    std::size_t orders_walked{0};
    std::size_t levels_walked{0};
    Quantity total_bid_quantity{0};
    Quantity total_ask_quantity{0};

    // A crossed book is a *data-quality* signal, not a structural corruption: the
    // structure can be perfectly consistent and still cross if we misapplied or
    // missed an event. Tests therefore usually assert `structurally_sound()`.
    [[nodiscard]] bool ok() const noexcept { return violations == 0; }
    [[nodiscard]] bool structurally_sound() const noexcept {
        return (violations & ~to_mask(InvariantFlag::CrossedBook)) == 0;
    }
    [[nodiscard]] bool has(InvariantFlag f) const noexcept {
        return (violations & to_mask(f)) != 0;
    }
};

[[nodiscard]] InvariantReport check_invariants(const OrderBook& book) noexcept;

}  // namespace mdfeed::book
