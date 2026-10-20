// =============================================================================
// mdfeed/book/order_book.hpp
//
// PURPOSE
//   A correct local Level-3 order book for one instrument: it stores every
//   individual resting order the venue has told us about, keeps FIFO time
//   priority within each price level, maintains aggregated per-level quantity, and
//   answers best bid/ask, top-of-book and N-level aggregated depth.
//
// RESPONSIBILITY BOUNDARY
//   State machine over book *operations* (add / execute / cancel / delete /
//   replace). It knows nothing about:
//     * the wire protocol (no protocol types appear in this header);
//     * sequencing, gaps or recovery;
//     * publication or downstream consumers.
//   The pipeline translates decoded messages into these calls. That separation is
//   what allows the book to be tested with a few dozen direct calls and no bytes.
//
//   WHAT THIS IS NOT: a matching engine. This book applies effects the exchange
//   has already decided and published. It never decides that two orders trade, it
//   never generates an execution, and it never accepts an order from a client. A
//   matching engine owns the opposite direction: it receives inbound orders,
//   decides crossing by price/time priority, mutates the authoritative book and
//   emits the executions that feeds like this one later replay. The data structures
//   look similar; the authority, the inputs and the failure semantics do not.
//
// OWNERSHIP
//   Owns everything: the node pool holding order records, both price-level maps,
//   and the order-ID index. Accessors are const and expose no mutable handles.
//   `top_of_book()`/`depth()` fill caller-provided value objects; the book never
//   hands out a pointer or reference into its internals across a module boundary,
//   because those internals are rearranged by the very next message.
//
// CONCURRENCY MODEL
//   Single-writer, no internal locking. The feed thread that decodes a packet is
//   the only thread that mutates the book. Readers on other threads consume the
//   published value snapshots, not the book. This is a deliberate design choice:
//   a lock on the book would serialise the hot path, and a lock-free book that
//   supports arbitrary concurrent depth queries is a research project, not an
//   interview answer.
//
// HOT-PATH STATUS
//   Hot. Per message the reference implementation performs one hash lookup
//   (order-ID index) plus one O(log L) map lookup (price level), where L is the
//   number of active levels — typically tens.
//
// ALLOCATION BEHAVIOUR
//   Order records: never allocate after construction (fixed-capacity pool).
//   Price levels: std::map nodes DO allocate when a new price level appears and
//   free when it empties. This is the one remaining allocation in the reference
//   design and it is called out honestly rather than hidden: it is bounded by the
//   number of distinct prices, it is off the per-order path, and the documented
//   production evolution (a preallocated price ladder) removes it entirely.
//
// KEY INVARIANTS  (all enforced here and verified by book_invariants.hpp)
//   I1. Every live order ID appears exactly once in the order index.
//   I2. Every live order belongs to exactly one price level, on the side and at
//       the price recorded in its own node.
//   I3. For every level: total_quantity == sum of member order quantities, and
//       order_count == number of member orders.
//   I4. A level with zero orders does not exist in the map (empty levels are
//       erased immediately, never left behind with zero quantity).
//   I5. Only non-empty levels can be best bid/ask; therefore best bid is the
//       largest key of `bids_` and best ask the smallest key of `asks_`.
//   I6. Every live order has quantity > 0.
//   I7. The FIFO list of each level is a valid doubly linked list: head/tail
//       consistent, no cycles, length == order_count.
//   I8. An operation that returns a non-Ok Status leaves the book unmodified.
//       This "all or nothing" property is what makes duplicate or malformed
//       events harmless rather than corrupting.
//
// DESIGN ALTERNATIVES  (fully discussed in DESIGN_GUIDE.md)
//   * std::map for levels (chosen): ordered iteration for depth, O(log L) access,
//     stable references, one allocation per new level.
//   * Sorted std::vector of levels: better locality and no allocation, but O(L)
//     insertion in the middle — usually still faster in practice because L is
//     small and memmove is cheap.
//   * Fixed price ladder (array indexed by (price - base) / tick): O(1) level
//     access, zero allocation, needs a bounded price range and a plan for limit
//     moves; the usual production answer for liquid instruments, often combined
//     with a bitmap of active levels so that "find best bid" is one instruction
//     over 64 levels.
//   * Order index: std::unordered_map (chosen, clear and standard) versus an
//     open-addressed / Robin Hood flat table (one cache miss instead of two or
//     three, no per-node allocation, needs a growth policy) versus exploiting
//     venue-assigned dense order IDs to index an array directly.
//   * Intrusive FIFO list via pool indices (chosen) versus std::list per level
//     (allocation per order) versus a per-level vector of order indices (great
//     locality, O(n) removal from the middle, which cancels make common).
// =============================================================================
#pragma once

#include <cstddef>
#include <functional>
#include <map>
#include <unordered_map>

#include "mdfeed/book/node_pool.hpp"
#include "mdfeed/core/status.hpp"
#include "mdfeed/core/types.hpp"
#include "mdfeed/publish/market_data_events.hpp"

namespace mdfeed::book {

// 40 bytes: fits comfortably with a sibling in one cache line. Indices instead of
// pointers, see node_pool.hpp for why.
struct OrderNode {
    OrderId id{kInvalidOrderId};
    Price price{0};
    Quantity quantity{0};
    Side side{Side::Buy};
    NodeIndex next{kNullNode};
    NodeIndex prev{kNullNode};
};

struct PriceLevel {
    Quantity total_quantity{0};
    std::uint32_t order_count{0};
    NodeIndex head{kNullNode};  // oldest order: front of the FIFO queue
    NodeIndex tail{kNullNode};  // newest order
};

// What the caller needs to know about a successful mutation, so that the pipeline
// can publish a BookUpdate without querying the book again.
struct MutationResult {
    Side side{Side::Buy};
    Price price{0};
    Quantity event_quantity{0};      // added / executed / cancelled amount
    Quantity remaining_quantity{0};  // resting quantity left on the order
    bool order_removed{false};
    bool level_removed{false};
};

class OrderBook {
public:
    // Greater-first for bids so that begin() is the best bid; less-first for asks
    // so that begin() is the best ask. Depth iteration is then a straight walk
    // from begin() on both sides, with no reverse iterators to get wrong.
    using BidLevels = std::map<Price, PriceLevel, std::greater<Price>>;
    using AskLevels = std::map<Price, PriceLevel, std::less<Price>>;
    using OrderIndex = std::unordered_map<OrderId, NodeIndex>;

    explicit OrderBook(InstrumentId instrument, std::size_t order_capacity = 4096);

    // ---- mutations ---------------------------------------------------------
    // All of them: [[nodiscard]] Status, no exceptions, no allocation on the
    // order path, and no partial application on failure (invariant I8).

    [[nodiscard]] Status add_order(OrderId id, Side side, Price price, Quantity quantity,
                                   MutationResult& out) noexcept;

    // Exchange-reported execution against a resting order. `executed` must not
    // exceed the resting quantity: that would mean we and the venue disagree about
    // the order, which is a recover-now condition, not something to clamp.
    [[nodiscard]] Status execute_order(OrderId id, Quantity executed,
                                       MutationResult& out) noexcept;

    // Partial cancel: reduce the resting quantity by `cancelled`. Reducing to
    // exactly zero removes the order (some venues send a separate delete instead;
    // both are handled).
    [[nodiscard]] Status cancel_order(OrderId id, Quantity cancelled,
                                      MutationResult& out) noexcept;

    [[nodiscard]] Status delete_order(OrderId id, MutationResult& out) noexcept;

    // REPLACE — stated assumptions, because venues differ and guessing is how
    // books silently drift:
    //   1. The old order must exist; otherwise UnknownOrderId and no change.
    //   2. The new ID must not already exist; otherwise DuplicateOrderId and no
    //      change (checked BEFORE removing the old order, so I8 holds).
    //   3. The replacement is modelled as delete-then-add: it loses time priority
    //      and joins the back of the FIFO queue at its (possibly new) price. This
    //      matches the common venue rule that any quantity increase or price change
    //      forfeits priority. A venue that preserves priority on a pure quantity
    //      *decrease* would need a distinct code path, and this is exactly the kind
    //      of assumption to state out loud in an interview.
    //   4. new_id may equal old_id (some venues reuse the ID); handled as remove
    //      then re-add.
    [[nodiscard]] Status replace_order(OrderId old_id, OrderId new_id, Price new_price,
                                       Quantity new_quantity, MutationResult& out) noexcept;

    // Drops all state. Used before applying a recovery snapshot: the snapshot is
    // the authoritative starting point, so keeping stale orders would corrupt it.
    void clear() noexcept;

    // ---- queries -----------------------------------------------------------
    [[nodiscard]] bool best_bid(Price& price, Quantity& quantity) const noexcept;
    [[nodiscard]] bool best_ask(Price& price, Quantity& quantity) const noexcept;

    // Fills a caller-owned value object. `sequence`/`stale` are supplied by the
    // pipeline because the book itself has no notion of sequencing.
    void top_of_book(publish::TopOfBook& out) const noexcept;

    // Aggregates up to `levels` price levels per side (capped by kMaxDepthLevels).
    // This is the L3 -> L2 projection: individual orders collapse into
    // (price, total quantity, order count).
    void depth(std::size_t levels, publish::DepthSnapshot& out) const noexcept;

    // ---- introspection (const, for tests, metrics and the invariant checker) --
    [[nodiscard]] InstrumentId instrument() const noexcept { return instrument_; }
    [[nodiscard]] std::size_t live_orders() const noexcept { return orders_.size(); }
    [[nodiscard]] std::size_t bid_levels() const noexcept { return bids_.size(); }
    [[nodiscard]] std::size_t ask_levels() const noexcept { return asks_.size(); }
    [[nodiscard]] const BidLevels& bids() const noexcept { return bids_; }
    [[nodiscard]] const AskLevels& asks() const noexcept { return asks_; }
    [[nodiscard]] const OrderIndex& orders() const noexcept { return orders_; }
    [[nodiscard]] const NodePool<OrderNode>& pool() const noexcept { return pool_; }
    [[nodiscard]] std::size_t pool_high_water() const noexcept { return pool_.high_water(); }

    // Convenience for tests: resting quantity of a live order, 0 if absent.
    [[nodiscard]] Quantity order_quantity(OrderId id) const noexcept;
    [[nodiscard]] bool has_order(OrderId id) const noexcept;

#if defined(MDFEED_ENABLE_TEST_HOOKS)
    // ---- test-only mutable access -------------------------------------------
    // WHY THIS EXISTS: an invariant checker that is never shown a broken book is
    // untested. These hooks let the test suite corrupt internals deliberately
    // (desynchronise a level aggregate, break a linked list) and assert that the
    // checker reports it. Production code cannot reach them: the whole block is
    // compiled out unless MDFEED_ENABLE_TEST_HOOKS is defined, which only the test
    // targets do. The alternative — a `friend` declaration naming test functions —
    // couples the header to test names, and leaving the members public would let
    // real code bypass the mutation API and break the invariants for good.
    [[nodiscard]] BidLevels& test_bids() noexcept { return bids_; }
    [[nodiscard]] AskLevels& test_asks() noexcept { return asks_; }
    [[nodiscard]] OrderIndex& test_orders() noexcept { return orders_; }
    [[nodiscard]] NodePool<OrderNode>& test_pool() noexcept { return pool_; }
#endif

private:
    // Unlinks a node from its level's FIFO list, updates aggregates and erases the
    // level if it becomes empty. Returns whether the level was erased.
    bool unlink_from_level(const OrderNode& node, NodeIndex idx, bool& level_removed) noexcept;
    void append_to_level(PriceLevel& level, NodeIndex idx) noexcept;

    InstrumentId instrument_;
    NodePool<OrderNode> pool_;
    OrderIndex orders_;
    BidLevels bids_;
    AskLevels asks_;
};

}  // namespace mdfeed::book
