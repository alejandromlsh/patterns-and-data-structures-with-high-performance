// =============================================================================
// mdfeed/publish/market_data_events.hpp
//
// PURPOSE
//   The value types that cross the publication boundary: top-of-book, aggregated
//   depth snapshots and generic book-update notifications.
//
// RESPONSIBILITY BOUNDARY
//   Data only. These types deliberately have no methods that reach back into the
//   book and no pointers into book internals.
//
// OWNERSHIP
//   THE key rule of this file: every published event OWNS its data. A depth
//   snapshot carries fixed-size arrays by value, not a pointer or span into the
//   book's price-level containers. Reasons:
//     1. The book keeps mutating the instant the callback returns; a span into it
//        would be a data race in the threaded configuration and a stale read in the
//        single-threaded one.
//     2. If the event is ever pushed through a queue to a consumer thread, the
//        consumer must be able to read it without touching producer memory.
//   The cost is a bounded memcpy of a few hundred bytes; the alternative is a
//   correctness bug that appears only under load.
//
// CONCURRENCY MODEL
//   Trivially copyable, no invariants across fields, safe to copy between threads.
//   Being trivially copyable is also what makes them legal payloads for the SPSC
//   ring buffer.
//
// HOT-PATH STATUS
//   Hot. TopOfBook is 56 bytes (one cache line). DepthSnapshot is sized by
//   kMaxDepthLevels; 8 levels keeps it near 300 bytes.
//
// ALLOCATION BEHAVIOUR
//   None: std::array, never std::vector.
//
// KEY INVARIANTS
//   * bid_count/ask_count <= kMaxDepthLevels, and only the first N array entries
//     are meaningful.
//   * `sequence` identifies the last applied packet sequence, so a consumer can
//     detect staleness and ordering without trusting wall-clock time.
//   * `stale` is true when the producing book is not currently trustworthy (gap
//     or recovery in progress). A consumer that ignores this flag will trade on a
//     book that stopped tracking reality.
//   * Depth is aggregated per price level: quantity is the sum over the resting
//     orders at that level, order_count is how many there are. That aggregation is
//     precisely the L3 -> L2 projection.
//
// DESIGN ALTERNATIVES
//   * Publishing a `const OrderBook&` and letting consumers query it: zero copy,
//     and legitimate when producer and consumer share a thread and the consumer is
//     trusted to be synchronous. Rejected as the default because it exports the
//     book's mutable internals across an ownership boundary and makes any future
//     threading change a rewrite.
//   * Variable-length depth with a heap buffer: needed for full-depth publication;
//     here a fixed cap keeps the type trivially copyable, which is worth more.
//   * Versioned double-buffer / seqlock snapshot for cross-thread readers: the
//     right production answer for many-reader fan-out, described in the design
//     guide, not implemented in the reference path.
// =============================================================================
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>

#include "mdfeed/core/types.hpp"

namespace mdfeed::publish {

inline constexpr std::size_t kMaxDepthLevels = 8;

struct TopOfBook {
    InstrumentId instrument{kInvalidInstrumentId};
    SeqNum sequence{0};
    Timestamp exchange_timestamp{0};

    bool has_bid{false};
    bool has_ask{false};
    bool stale{false};

    Price bid_price{0};
    Quantity bid_quantity{0};
    std::uint32_t bid_orders{0};

    Price ask_price{0};
    Quantity ask_quantity{0};
    std::uint32_t ask_orders{0};

    // A crossed book (bid >= ask) on an incremental feed almost always means a
    // lost or misapplied message, so it is worth flagging explicitly rather than
    // letting a strategy discover a "free" arbitrage that does not exist.
    [[nodiscard]] bool crossed() const noexcept {
        return has_bid && has_ask && bid_price >= ask_price;
    }
    [[nodiscard]] bool has_both_sides() const noexcept { return has_bid && has_ask; }
};

struct DepthLevel {
    Price price{0};
    Quantity quantity{0};
    std::uint32_t order_count{0};
};

struct DepthSnapshot {
    InstrumentId instrument{kInvalidInstrumentId};
    SeqNum sequence{0};
    Timestamp exchange_timestamp{0};
    bool stale{false};

    std::uint8_t bid_count{0};
    std::uint8_t ask_count{0};
    std::array<DepthLevel, kMaxDepthLevels> bids{};  // index 0 = best bid
    std::array<DepthLevel, kMaxDepthLevels> asks{};  // index 0 = best ask
};

enum class BookUpdateKind : std::uint8_t {
    OrderAdded,
    OrderExecuted,
    OrderCancelled,
    OrderDeleted,
    OrderReplaced,
    Trade,
    BookCleared,
    BookStale,
    BookRecovered,
};

[[nodiscard]] constexpr const char* to_string(BookUpdateKind k) noexcept {
    switch (k) {
        case BookUpdateKind::OrderAdded: return "OrderAdded";
        case BookUpdateKind::OrderExecuted: return "OrderExecuted";
        case BookUpdateKind::OrderCancelled: return "OrderCancelled";
        case BookUpdateKind::OrderDeleted: return "OrderDeleted";
        case BookUpdateKind::OrderReplaced: return "OrderReplaced";
        case BookUpdateKind::Trade: return "Trade";
        case BookUpdateKind::BookCleared: return "BookCleared";
        case BookUpdateKind::BookStale: return "BookStale";
        case BookUpdateKind::BookRecovered: return "BookRecovered";
    }
    return "Unknown";
}

// Generic notification: enough for a consumer to know what happened without
// re-deriving it, small enough to stay trivially copyable.
struct BookUpdate {
    BookUpdateKind kind{BookUpdateKind::OrderAdded};
    InstrumentId instrument{kInvalidInstrumentId};
    SeqNum sequence{0};
    Timestamp exchange_timestamp{0};
    OrderId order_id{kInvalidOrderId};
    Side side{Side::Buy};
    Price price{0};
    Quantity quantity{0};  // event quantity (added, executed, cancelled, traded)
    bool top_of_book_changed{false};
};

}  // namespace mdfeed::publish
