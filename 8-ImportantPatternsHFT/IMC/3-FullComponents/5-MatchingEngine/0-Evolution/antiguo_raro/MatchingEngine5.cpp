// =============================================================================
// MatchingEngine5.cpp - STEP 5: order lifecycle semantics.
//   time in force: Gtc, Ioc, Fok
//   amend, with an explicit queue-priority rule
//   market orders, with a protection band
//
// Build and run alone:
//   g++ -std=c++20 -Wall -Wextra -Werror -Wshadow -Wconversion -Wsign-conversion
//       -o step5 MatchingEngine5.cpp && ./step5
//
// -----------------------------------------------------------------------------
// WHAT PROBLEM THIS STEP SOLVES THAT STEP 4 COULD NOT
//
// Every order in steps 1 to 4 was implicitly good-til-canceled, and every remainder
// rested. That single sentence hides three separate things a real participant needs to be
// able to say, and none of them can be expressed by any combination of the commands step 4
// accepts:
//
//   1. "Fill whatever you can RIGHT NOW and throw the rest away." A participant hedging a
//      position they just acquired does not want a resting order that quietly becomes a
//      new, unwanted position when the market comes back to it. That is IMMEDIATE OR
//      CANCEL (Ioc).
//   2. "All of it, or none of it." A participant legging a two-instrument spread cannot
//      accept a partial fill on one leg, because a half-built spread is an outright
//      position they never wanted. That is FILL OR KILL (Fok).
//   3. "Change my order without giving up my place in the queue." Cancel-then-new can
//      always express a change, but it always pays for it with queue position, and for a
//      market maker who is only profitable at the front of the queue, that is the whole
//      business. That is AMEND.
//
// And one convenience that is really a risk control in disguise:
//
//   4. "Buy 500 at whatever it costs, but not at a stupid price." That is a MARKET ORDER
//      WITH A PROTECTION BAND. Step 4's book cannot represent a priceless order at all,
//      because every order must land on a tick to be indexed.
//
// WHAT I AM LEARNING IN THIS STEP
//
//   1. That "check, then act" and "act, then undo" are DIFFERENT CODE SHAPES, not
//      different flags, and that the difference is forced by a property of the domain:
//      a trade, once published, is a fact. See the long note on feasible_quantity().
//   2. That queue priority is an economic asset, so the rule for when an amend keeps it
//      has to be derived from incentives rather than from what is easy to implement.
//   3. That a market order is best implemented by NOT having a market order path: convert
//      it once, at the door, into a synthetic limit order, and let the single sweep loop
//      stay single.
//   4. How to prove a NEGATIVE - "this command mutated nothing" - which needs assertions
//      on state and on event counts, because a status code alone cannot distinguish
//      "rejected before touching anything" from "traded, then rolled back badly".
//   5. How to extend a differential oracle when the semantics themselves grow, rather than
//      only when the data structures change.
//
// WHY THE NEW MECHANISM IS UNAVOIDABLE
//
// The unavoidable piece is the READ-ONLY FEASIBILITY PASS. Ioc and Gtc differ only in what
// happens to the remainder AFTER the sweep, so they share one code path and one extra
// branch at the end. Fok cannot be expressed that way, and the reason is worth saying out
// loud because it is the single best interview answer in this file:
//
//   Suppose you implement Fok as "sweep, and if the remainder is non-zero, undo". To undo,
//   you must (a) give back the quantity you took from each resting order, (b) resurrect
//   every resting order you fully consumed, at its ORIGINAL queue position, not at the
//   back, (c) un-publish the Trade events you already emitted, and (d) un-publish the
//   LevelUpdate events that told the whole market those levels had shrunk.
//
//   (a) is easy. (b) needs a journal of positions and is where the bugs live. (c) and (d)
//   are IMPOSSIBLE, and not in a "hard engineering problem" sense: a market data event that
//   has left the box has been acted upon by somebody, a fill that has been reported has
//   been booked by a risk system, and a trade that has printed may already have been
//   settled. There is no un-print. Even in-process, before anything is published, the undo
//   path is a second implementation of matching that runs only in the rare case, which is
//   the definition of code that is never exercised and therefore always broken.
//
// So Fok answers the question BEFORE it touches anything: a strictly const walk of the
// crossing liquidity that returns a number. If that number is short, the engine publishes
// one rejection and has provably mutated nothing - no book change, no pool allocation, no
// index entry, no consumed order id, and in particular NO LevelUpdate, so no downstream
// consumer ever saw a flicker. If it is enough, the normal sweep runs and is guaranteed to
// complete. The cost is that Fok walks the crossing queue twice; that is the price of the
// semantics, it is unavoidable, and it is why Fok is the slowest order type at every venue.
//
// AMEND: WHY THE PRIORITY RULE IS WHAT IT IS
//
// The rule implemented here, which is the rule of essentially every real venue:
//
//   same price and a quantity DECREASE  -> keep time priority (in-place reduce)
//   any price change, or a quantity INCREASE -> lose it (remove, re-enter at the back)
//
// The justification is incentives, not convenience. Queue position was earned by being
// early, and it is scarce: at a level with 10,000 lots resting ahead of you, being first is
// worth real money because you are the one who trades. An amend that asks for MORE than
// the order already had - more size, or a better price - is a claim on liquidity the order
// never queued for, so it must queue for it. If increases kept priority, the dominant
// strategy is obvious and corrosive: post one lot at the front of every level to reserve
// the spot, then amend to ten thousand the instant you want it. Nobody would ever post real
// size early again, and the queue would stop carrying information.
//
// A decrease is the mirror image. It asks for strictly LESS, so nobody behind you is harmed
// - they all move closer to the front - and charging for it would perversely discourage
// participants from reducing risk. A price change is not even the same claim: the order is
// joining a different queue, in which it has no history at all.
//
// WHY "AMEND = CANCEL + NEW" IS A DEFENSIBLE INTERVIEW SIMPLIFICATION AND WRONG FOR A VENUE
//
// If you are asked to add amend with fifteen minutes left, saying "amend is cancel plus
// new, and here is the one line that does it" is a GOOD answer. It is honest about scope,
// it reuses a path that is already tested, it cannot leave the book crossed, and it gets
// the observable event framing nearly right. Say it out loud as a simplification and you
// have lost nothing.
//
// It is nevertheless wrong for a real venue, for a reason that is economic rather than
// technical: it silently charges the participant queue position for every amend, including
// the amends that should be free. A market maker who reduces size on a quote because their
// risk limit tightened would be sent to the back of the queue for the privilege, so they
// would stop reducing, or they would stop quoting size, or they would move their flow to a
// venue that gets this right. The behaviour is not a rounding error in the participant's
// P&L; for a queue-position-sensitive strategy it IS the P&L. That is why this file
// implements reduce-in-place, and why the test below asserts the exact queue order string
// before and after the amend rather than merely asserting a status code: the only proof
// that priority was retained is that the ORDER OF THE QUEUE did not change.
//
// Note what amend-as-cancel-plus-new still gets right, and this file keeps: the losing-
// priority path IS implemented as remove-then-re-enter through the ordinary new-order code,
// including the sweep. That matters, because an amend that reprices across the spread must
// be able to TRADE. A version that just moved the node to another level would leave the
// book crossed - an internally inconsistent book that no participant can act on.
//
// MARKET ORDERS: THE PROTECTION BAND IS THE POINT
//
// A market order has no price, and this book cannot store a priceless order because
// position in the book IS the price. So a market order is converted, once, at the door,
// into a synthetic limit order at the far edge of a protection band measured from the
// opposite touch:
//
//   buy:  limit_tick = min(best_ask_tick + protection, last_tick)
//   sell: limit_tick = max(best_bid_tick - protection, 0)
//   protection = min(cmd.protection_ticks, config.max_protection_ticks)
//
// Everything downstream then sees a limit order, so there is no "market" branch inside the
// hot loop - the sweep stays one loop with one termination test. Three consequences, each
// of which is a decision:
//
//   * EMPTY OPPOSITE SIDE -> NoLiquidityForMarketOrder. There is no defensible alternative.
//     The order cannot rest, because it has no price of its own, and silently discarding it
//     would leave the participant believing it might still fill.
//   * (Market, Gtc) is COERCED TO Ioc rather than rejected. A market order that rested
//     would be resting at the synthetic protection price, which is a price the participant
//     never named and would be horrified to see quoted in their name. The intent of
//     (Market, Gtc) is unambiguous - "trade now" - so rejecting it would be pedantry. This
//     is a documented behaviour change, not a silent one, and the test asserts it.
//   * PROTECTION IS A CLAMP ON DEPTH, NOT A SUGGESTION. Without it, a 1,000,000-lot market
//     buy into a book whose only liquidity above the touch is 10 lots at an absurd price
//     trades at that absurd price, and the venue then has to decide whether to bust the
//     print. With it, the sweep stops at the protected tick and the remainder is cancelled,
//     so the bad print never happens. The test below builds a deliberately thin, gappy
//     book and asserts the sweep STOPS, which is the only assertion that actually proves
//     the field is read.
//
// WHAT IS DELIBERATELY STILL MISSING
//
//   - Self-trade prevention (five policies), sequence numbers on every event,
//     overflow-checked arithmetic, and a named-violation invariant checker: step 6.
//   - Multi-instrument sharding (EngineSet): step 6.
//   - Post-only, stop orders, iceberg orders, auctions, and self-match-limit accounting are
//     out of scope for the whole series, and are named here so that "we did not need them"
//     is a choice rather than an oversight.
//   - feasible_quantity() sums LEVEL TOTALS rather than walking order by order. That is
//     correct and faster while there is no per-order reason to skip an order. Step 6's
//     self-trade prevention introduces exactly such a reason, and it will force this
//     function down to per-order granularity. It is called out here because the shape of
//     the change is the interesting part, not the change.
//   - Amend does not carry a time in force. An amend is an operation on a resting order, so
//     Gtc is the only meaning it can have; an "amend to Ioc" is a cancel plus a new Ioc
//     order, and the participant can already send that.
//
// WAS STEP 4 WRONG, OR MERELY NARROWER?
//
//   MERELY NARROWER, and it is worth being precise about the sense. Step 4 implements
//   exactly one point in the lifecycle space - (Limit, Gtc) - completely and correctly.
//   Nothing in this file changes a single answer step 4 gave: a (Limit, Gtc) order run
//   through this engine produces byte-identical trades, level updates and terminal events
//   to step 4's. That is not an assumption, it is asserted below (see
//   test_gtc_limit_behaviour_is_bit_for_bit_step_four) and it is also implied by the
//   differential session, whose Gtc commands are step 4's commands.
//
//   The contrast with the 3->4 answer is the instructive part. 3->4 was "neither wrong nor
//   narrower: same semantics, different non-functional scope". 4->5 is genuinely narrower:
//   step 4's semantics are a strict SUBSET of step 5's, and the subset is closed - it is
//   not that step 4 answered Ioc badly, it is that step 4 had no way to ask. A participant
//   could not emulate Fok on top of step 4 either, because emulating it requires reading
//   the book atomically with respect to other participants' commands, which only the engine
//   can do. That last sentence is the real reason time in force must live in the matching
//   engine rather than in a client library.
// =============================================================================

#include <cstdint>
#include <cstdio>
#include <map>
#include <string>
#include <vector>

// =============================================================================
// SECTION 0: minimal self-verifying test harness (reproduced, unchanged).
//
// Deliberately NOT <cassert>: assert() compiles to nothing under NDEBUG, so a release
// build of a test file would silently pass everything. This harness counts, prints one
// line per assertion, and main() returns non-zero if anything failed.
// =============================================================================
namespace harness {

int g_passed = 0;
int g_failed = 0;

void check(bool condition, const char* expr, int line) {
    if (condition) {
        ++g_passed;
        std::printf("  pass  line %4d  %s\n", line, expr);
    } else {
        ++g_failed;
        std::printf("  FAIL  line %4d  %s\n", line, expr);
    }
}

void section(const char* title) { std::printf("\n-- %s\n", title); }

int report(const char* step) {
    std::printf("\n== %s: %d passed, %d failed\n", step, g_passed, g_failed);
    return g_failed == 0 ? 0 : 1;
}

}  // namespace harness

#define CHECK(expr) ::harness::check((expr), #expr, __LINE__)

// =============================================================================
// SECTION 1: types (reproduced from steps 1 to 4, plus this step's additions).
// =============================================================================
using Price = std::int64_t;
using Quantity = std::uint64_t;
using OrderId = std::uint64_t;
using ClientId = std::uint32_t;
using Timestamp = std::int64_t;

// Indices, not pointers: smaller, relocatable, bounds-checkable, serialisable. The four
// reasons are argued in full in step 4 and are unchanged here.
using NodeIndex = std::uint32_t;
using TickIndex = std::uint32_t;

constexpr OrderId kInvalidOrderId = 0;
constexpr ClientId kInvalidClientId = 0;
constexpr NodeIndex kNullNode = static_cast<NodeIndex>(-1);
constexpr TickIndex kNoTick = static_cast<TickIndex>(-1);

enum class Side : std::uint8_t { Buy = 0, Sell = 1 };

[[nodiscard]] constexpr Side opposite(Side s) noexcept {
    return s == Side::Buy ? Side::Sell : Side::Buy;
}

[[nodiscard]] constexpr const char* to_string(Side s) noexcept {
    return s == Side::Buy ? "Buy" : "Sell";
}

[[nodiscard]] constexpr bool crosses(Side aggressor_side, Price aggressor_limit,
                                     Price resting_price) noexcept {
    return aggressor_side == Side::Buy ? (aggressor_limit >= resting_price)
                                       : (aggressor_limit <= resting_price);
}

[[nodiscard]] constexpr bool better_price(Side s, Price a, Price b) noexcept {
    return s == Side::Buy ? (a > b) : (a < b);
}

// NEW IN STEP 5 --------------------------------------------------------------------
//
// Both enums carry a fixed underlying type. In a real system these values are serialised
// onto an outbound wire format, so their width is part of the ABI rather than something the
// compiler may choose.
enum class OrderType : std::uint8_t {
    // Trades at its limit price or better; the remainder rests, subject to time in force.
    Limit = 0,
    // Has no price of its own. Converted on arrival into a synthetic limit order at the far
    // edge of a protection band measured from the opposite touch. It never rests.
    Market = 1,
};

[[nodiscard]] constexpr const char* to_string(OrderType t) noexcept {
    return t == OrderType::Limit ? "Limit" : "Market";
}

enum class TimeInForce : std::uint8_t {
    // Good til canceled: the unfilled remainder rests. Steps 1 to 4 had only this.
    Gtc = 0,
    // Immediate or cancel: fill what crosses now, cancel the remainder. Partial fills are
    // acceptable. "Act, then discard the leftover."
    Ioc = 1,
    // Fill or kill: all or nothing. Requires a read-only feasibility pass BEFORE any
    // mutation. "Check, then act." A materially different code shape from Ioc.
    Fok = 2,
};

[[nodiscard]] constexpr const char* to_string(TimeInForce tif) noexcept {
    switch (tif) {
        case TimeInForce::Gtc: return "Gtc";
        case TimeInForce::Ioc: return "Ioc";
        case TimeInForce::Fok: return "Fok";
    }
    return "??";
}

enum class Status : std::uint8_t {
    Ok = 0,
    ZeroQuantity,
    DuplicateOrderId,
    UnknownOrderId,
    NotOrderOwner,
    PoolExhausted,
    PriceOutOfBand,
    PriceNotTickAligned,
    // NEW IN STEP 5. Each one is produced by exactly one situation and asserted below;
    // a status value nothing can return is a lie in the protocol documentation.
    FillOrKillInfeasible,       // Fok could not be filled in full: nothing was mutated
    NoLiquidityForMarketOrder,  // market order with an empty opposite side
    AmendIsNoOp,                // amend that changes neither price nor quantity
};

[[nodiscard]] constexpr bool ok(Status s) noexcept { return s == Status::Ok; }

[[nodiscard]] constexpr const char* to_string(Status s) noexcept {
    switch (s) {
        case Status::Ok: return "Ok";
        case Status::ZeroQuantity: return "ZeroQuantity";
        case Status::DuplicateOrderId: return "DuplicateOrderId";
        case Status::UnknownOrderId: return "UnknownOrderId";
        case Status::NotOrderOwner: return "NotOrderOwner";
        case Status::PoolExhausted: return "PoolExhausted";
        case Status::PriceOutOfBand: return "PriceOutOfBand";
        case Status::PriceNotTickAligned: return "PriceNotTickAligned";
        case Status::FillOrKillInfeasible: return "FillOrKillInfeasible";
        case Status::NoLiquidityForMarketOrder: return "NoLiquidityForMarketOrder";
        case Status::AmendIsNoOp: return "AmendIsNoOp";
    }
    return "??";
}

enum class CancelReason : std::uint8_t {
    UserRequest = 0,
    EngineCapacity,
    // NEW IN STEP 5. Both are distinct from UserRequest on purpose: a participant
    // reconciling their own order state needs to know WHY an order left the book, and
    // "you asked me to", "I ran out of room", "your Ioc remainder expired" and "your amend
    // replaced it" lead to four different reactions in their system.
    IocRemainder,
    AmendReplace,
};

[[nodiscard]] constexpr const char* to_string(CancelReason r) noexcept {
    switch (r) {
        case CancelReason::UserRequest: return "UserRequest";
        case CancelReason::EngineCapacity: return "EngineCapacity";
        case CancelReason::IocRemainder: return "IocRemainder";
        case CancelReason::AmendReplace: return "AmendReplace";
    }
    return "??";
}

struct NewOrder {
    OrderId id = kInvalidOrderId;
    ClientId client = kInvalidClientId;
    Side side = Side::Buy;
    // NEW IN STEP 5. Defaulted to (Limit, Gtc) so that every step 1 to 4 call site in this
    // file means exactly what it meant before - which is what makes the "step 4 is a
    // strict subset" claim checkable rather than rhetorical.
    OrderType type = OrderType::Limit;
    TimeInForce tif = TimeInForce::Gtc;
    Price limit_price = 0;  // ignored when type == Market
    Quantity quantity = 0;
    // Market orders only: how many ticks past the opposite touch the sweep may reach.
    // 0 means "the touch level only". Ignored for limit orders, and the test asserts that
    // it is ignored rather than assuming it.
    std::uint32_t protection_ticks = 0;
    Timestamp ts = 0;
};

// NEW IN STEP 5. A separate command struct rather than a flag on NewOrder, because an
// amend is an operation on an EXISTING order and shares almost no fields with an order
// entry: no side (it is fixed by the resting order), no type, no time in force.
struct AmendOrder {
    OrderId id = kInvalidOrderId;
    ClientId client = kInvalidClientId;
    Price new_price = 0;
    // The new REMAINING quantity, not the new original quantity.
    //
    // This convention is load-bearing and a real venue must put it in its spec. If it
    // meant "new original quantity", then amending an order entered for 100 that has
    // already traded 60 down to 50 is ambiguous: it has either overfilled by 10 or must be
    // reduced to zero, and real venues genuinely answer that differently. Defining the
    // field as the new remaining quantity removes the ambiguity completely, at the cost of
    // requiring the participant to know their own fills - which they do, because the engine
    // told them.
    Quantity new_quantity = 0;
    Timestamp ts = 0;
};

// =============================================================================
// SECTION 2: events and the sink (reproduced, plus OrderAmended).
//
// EVENT FRAMING PER COMMAND, unchanged from step 3 and extended to amend:
//   per-level Trade events, then ONE coalesced absolute LevelUpdate per touched level,
//   then the remainder's rest-or-cancel, then EXACTLY ONE terminal event.
// The terminal event is OrderAccepted or OrderRejected for an order entry, OrderCanceled
// or OrderRejected for a cancel, and OrderAmended or OrderRejected for an amend.
// =============================================================================
enum class EventKind : std::uint8_t {
    OrderAccepted = 0,
    OrderRejected,
    OrderCanceled,
    OrderAmended,  // NEW IN STEP 5
    Trade,
    LevelUpdate,
};

[[nodiscard]] constexpr const char* to_string(EventKind k) noexcept {
    switch (k) {
        case EventKind::OrderAccepted: return "OrderAccepted";
        case EventKind::OrderRejected: return "OrderRejected";
        case EventKind::OrderCanceled: return "OrderCanceled";
        case EventKind::OrderAmended: return "OrderAmended";
        case EventKind::Trade: return "Trade";
        case EventKind::LevelUpdate: return "LevelUpdate";
    }
    return "??";
}

struct Event {
    EventKind kind = EventKind::OrderAccepted;
    OrderId order_id = kInvalidOrderId;
    OrderId counterparty_id = kInvalidOrderId;
    ClientId client = kInvalidClientId;
    ClientId counterparty_client = kInvalidClientId;
    Side side = Side::Buy;
    Price price = 0;
    Quantity quantity = 0;
    Quantity resting_quantity = 0;
    Status status = Status::Ok;
    CancelReason reason = CancelReason::UserRequest;
    bool resting_fully_filled = false;
    // NEW IN STEP 5. On an OrderAmended event this is the whole answer the participant
    // cares about, so it is published rather than left for them to infer by watching the
    // book. Inferring it would be impossible anyway: from outside, an amend that kept
    // priority and an amend that lost it to an empty level look identical.
    bool priority_retained = false;
    std::uint32_t order_count = 0;
};

class EventSink {
public:
    virtual ~EventSink() = default;
    virtual void publish(const Event& event) = 0;
};

class RecordingSink final : public EventSink {
public:
    void publish(const Event& event) override { events.push_back(event); }

    [[nodiscard]] std::size_t count(EventKind kind) const {
        std::size_t n = 0;
        for (const Event& e : events) {
            if (e.kind == kind) {
                ++n;
            }
        }
        return n;
    }

    [[nodiscard]] const Event* nth(EventKind kind, std::size_t i) const {
        std::size_t seen = 0;
        for (const Event& e : events) {
            if (e.kind == kind) {
                if (seen == i) {
                    return &e;
                }
                ++seen;
            }
        }
        return nullptr;
    }

    // The whole event stream as one line, so a test can assert the FRAMING - order and
    // multiplicity of events - and not merely their contents. Framing bugs (two terminal
    // events, a LevelUpdate published before the trades that caused it) are invisible to
    // count-based assertions.
    [[nodiscard]] std::string trace() const {
        std::string out;
        for (const Event& e : events) {
            if (!out.empty()) {
                out += " ";
            }
            out += to_string(e.kind);
            switch (e.kind) {
                case EventKind::Trade:
                    out += "(";
                    out += std::to_string(e.price);
                    out += "x";
                    out += std::to_string(e.quantity);
                    out += ")";
                    break;
                case EventKind::LevelUpdate:
                    out += "(";
                    out += to_string(e.side);
                    out += ":";
                    out += std::to_string(e.price);
                    out += "=";
                    out += std::to_string(e.resting_quantity);
                    out += ")";
                    break;
                case EventKind::OrderCanceled:
                    out += "(";
                    out += to_string(e.reason);
                    out += ":";
                    out += std::to_string(e.quantity);
                    out += ")";
                    break;
                case EventKind::OrderRejected:
                    out += "(";
                    out += to_string(e.status);
                    out += ")";
                    break;
                case EventKind::OrderAccepted:
                    out += "(f";
                    out += std::to_string(e.quantity);
                    out += "/r";
                    out += std::to_string(e.resting_quantity);
                    out += ")";
                    break;
                case EventKind::OrderAmended:
                    out += "(";
                    out += (e.priority_retained ? "keep" : "lose");
                    out += ":r";
                    out += std::to_string(e.resting_quantity);
                    out += ")";
                    break;
            }
        }
        return out;
    }

    void clear() { events.clear(); }

    std::vector<Event> events;
};

// =============================================================================
// SECTION 3: TickRange - price to array index, by arithmetic (reproduced).
//
// index = (price - base) / tick_size, with two refusals:
//   OUT OF BAND      - outside [base, base + (count-1)*tick]. Rejected, never clamped.
//   NOT TICK ALIGNED - not on the grid. Rejected, never rounded.
// Both refusals exist for the same reason: clamping or rounding silently moves a
// participant's order to a price they never named, and then fills them at it.
//
// NEW RELEVANCE IN STEP 5: this class is also what makes the market-order protection band
// expressible as integer arithmetic on tick indices, and what forces the clamp at the edge
// of the band to be a deliberate decision (see resolve_limit_tick).
// =============================================================================
class TickRange {
public:
    TickRange(Price base_price, Price tick_size, std::uint32_t tick_count)
        : base_(base_price), tick_(tick_size), count_(tick_count) {
        // A CONFIGURATION error detected at startup, not a per-command outcome. Nothing on
        // the hot path can reach it, so aborting here costs nothing and makes the invalid
        // object unrepresentable. In production this would be a factory returning a result
        // type; the important property - no exception can escape a command - already holds.
        if (tick_size <= 0 || tick_count == 0) {
            std::printf("FATAL: invalid TickRange\n");
            std::abort();
        }
    }

    [[nodiscard]] Price base_price() const noexcept { return base_; }
    [[nodiscard]] Price tick_size() const noexcept { return tick_; }
    [[nodiscard]] std::uint32_t tick_count() const noexcept { return count_; }
    [[nodiscard]] Price max_price() const noexcept {
        return base_ + static_cast<Price>(count_ - 1) * tick_;
    }

    [[nodiscard]] Status to_index(Price price, TickIndex& out) const noexcept {
        if (price < base_ || price > max_price()) {
            return Status::PriceOutOfBand;
        }
        const Price offset = price - base_;
        if (offset % tick_ != 0) {
            return Status::PriceNotTickAligned;
        }
        out = static_cast<TickIndex>(offset / tick_);
        return Status::Ok;
    }

    [[nodiscard]] Price to_price(TickIndex index) const noexcept {
        return base_ + static_cast<Price>(index) * tick_;
    }

private:
    Price base_;
    Price tick_;
    std::uint32_t count_;
};

// =============================================================================
// SECTION 4: LevelBitmap - a two-level occupancy summary (reproduced).
//
// One bit per tick in level 0, one bit per level-0 word in level 1. "Next occupied level
// above/below i" becomes a masked word scan plus a count-trailing/leading-zeros
// instruction, instead of a tree descent or a 65536-entry array scan.
//
// NEW RELEVANCE IN STEP 5: the feasibility pass needs to walk from one occupied level to
// the NEXT WORSE one without mutating anything, and the market-order path needs the
// opposite touch. Both are this class, used read-only. A structure that could only answer
// "what is the best level" would not be enough for Fok.
// =============================================================================
class LevelBitmap {
public:
    explicit LevelBitmap(std::uint32_t bit_count)
        : bit_count_(bit_count), l0_((bit_count + 63) / 64, 0),
          l1_(((bit_count + 63) / 64 + 63) / 64, 0) {}

    void set(TickIndex i) noexcept {
        l0_[i / 64] |= (1ull << (i % 64));
        const std::uint32_t w = i / 64;
        l1_[w / 64] |= (1ull << (w % 64));
    }

    void clear(TickIndex i) noexcept {
        const std::uint32_t w = i / 64;
        l0_[w] &= ~(1ull << (i % 64));
        // The summary bit is cleared only when the whole word became empty. Forgetting this
        // is a silent bug: correct answers, slowly, degrading over time. The audit
        // re-derives the summary from level 0 precisely to catch it.
        if (l0_[w] == 0) {
            l1_[w / 64] &= ~(1ull << (w % 64));
        }
    }

    [[nodiscard]] bool test(TickIndex i) const noexcept {
        return (l0_[i / 64] & (1ull << (i % 64))) != 0;
    }

    [[nodiscard]] TickIndex lowest_at_or_above(TickIndex from) const noexcept {
        if (from >= bit_count_) {
            return kNoTick;
        }
        std::uint32_t w = from / 64;
        std::uint64_t word = l0_[w] & (~0ull << (from % 64));
        if (word != 0) {
            return static_cast<TickIndex>(w * 64 +
                                          static_cast<std::uint32_t>(__builtin_ctzll(word)));
        }
        ++w;
        while (w < l0_.size()) {
            const std::uint32_t sw = w / 64;
            std::uint64_t summary = l1_[sw] & (~0ull << (w % 64));
            if (summary != 0) {
                const std::uint32_t next_word =
                    sw * 64 + static_cast<std::uint32_t>(__builtin_ctzll(summary));
                const std::uint64_t target = l0_[next_word];
                if (target != 0) {
                    return static_cast<TickIndex>(
                        next_word * 64 + static_cast<std::uint32_t>(__builtin_ctzll(target)));
                }
            }
            w = (sw + 1) * 64;
        }
        return kNoTick;
    }

    [[nodiscard]] TickIndex highest_at_or_below(TickIndex from) const noexcept {
        if (bit_count_ == 0) {
            return kNoTick;
        }
        if (from >= bit_count_) {
            from = bit_count_ - 1;
        }
        std::uint32_t w = from / 64;
        const std::uint32_t shift = 63 - (from % 64);
        std::uint64_t word = l0_[w] & (~0ull >> shift);
        if (word != 0) {
            return static_cast<TickIndex>(w * 64 + 63 -
                                          static_cast<std::uint32_t>(__builtin_clzll(word)));
        }
        while (w > 0) {
            const std::uint32_t sw = w / 64;
            const std::uint32_t bit_in_summary = w % 64;
            std::uint64_t summary = 0;
            if (bit_in_summary > 0) {
                summary = l1_[sw] & (~0ull >> (64 - bit_in_summary));
            }
            if (summary != 0) {
                const std::uint32_t prev_word =
                    sw * 64 + 63 - static_cast<std::uint32_t>(__builtin_clzll(summary));
                const std::uint64_t target = l0_[prev_word];
                if (target != 0) {
                    return static_cast<TickIndex>(
                        prev_word * 64 + 63 -
                        static_cast<std::uint32_t>(__builtin_clzll(target)));
                }
            }
            if (sw == 0) {
                break;
            }
            w = sw * 64;
        }
        return kNoTick;
    }

    [[nodiscard]] bool any() const noexcept {
        for (const std::uint64_t word : l1_) {
            if (word != 0) {
                return true;
            }
        }
        return false;
    }

    [[nodiscard]] bool audit() const {
        for (std::size_t w = 0; w < l0_.size(); ++w) {
            const bool summary_bit = (l1_[w / 64] & (1ull << (w % 64))) != 0;
            if (summary_bit != (l0_[w] != 0)) {
                return false;
            }
        }
        if (bit_count_ % 64 != 0 && !l0_.empty()) {
            const std::uint64_t tail_mask = ~0ull << (bit_count_ % 64);
            if ((l0_[(bit_count_ - 1) / 64] & tail_mask) != 0) {
                return false;
            }
        }
        return true;
    }

private:
    std::uint32_t bit_count_;
    std::vector<std::uint64_t> l0_;
    std::vector<std::uint64_t> l1_;
};

// =============================================================================
// SECTION 5: the order node and the NodePool (reproduced).
//
// Intrusive links inside the order record: no allocation to link or unlink, one cache line
// per order instead of two, and O(1) removal from anywhere given only the index. A
// fixed-capacity pool with the free list threaded through the unused nodes' `next` field,
// which costs zero extra memory because that field is meaningless while a node is free.
//
// NEW RELEVANCE IN STEP 5: the Fok no-mutation property is asserted partly as
// "pool.live_count() did not change", so the pool's counters are part of the PROOF, not
// just part of the implementation.
// =============================================================================
struct OrderNode {
    OrderId id = kInvalidOrderId;
    ClientId client = kInvalidClientId;
    Quantity remaining = 0;
    Timestamp entry_ts = 0;
    NodeIndex prev = kNullNode;
    NodeIndex next = kNullNode;  // ALSO the free-list link while the node is free
    TickIndex tick = kNoTick;
    Side side = Side::Buy;
    bool live = false;
};

class NodePool {
public:
    explicit NodePool(std::uint32_t capacity) : nodes_(capacity) {
        if (capacity == 0) {
            std::printf("FATAL: zero-capacity NodePool\n");
            std::abort();
        }
        for (std::uint32_t i = 0; i + 1 < capacity; ++i) {
            nodes_[i].next = i + 1;
        }
        nodes_[capacity - 1].next = kNullNode;
        free_head_ = 0;
        free_count_ = capacity;
    }

    [[nodiscard]] std::uint32_t capacity() const noexcept {
        return static_cast<std::uint32_t>(nodes_.size());
    }
    [[nodiscard]] std::uint32_t free_count() const noexcept { return free_count_; }
    [[nodiscard]] std::uint32_t live_count() const noexcept { return capacity() - free_count_; }
    [[nodiscard]] bool exhausted() const noexcept { return free_head_ == kNullNode; }

    [[nodiscard]] OrderNode& operator[](NodeIndex i) noexcept { return nodes_[i]; }
    [[nodiscard]] const OrderNode& operator[](NodeIndex i) const noexcept { return nodes_[i]; }

    [[nodiscard]] NodeIndex allocate() noexcept {
        if (free_head_ == kNullNode) {
            return kNullNode;
        }
        const NodeIndex index = free_head_;
        free_head_ = nodes_[index].next;
        --free_count_;
        OrderNode& node = nodes_[index];
        node = OrderNode{};  // reset every field: no state may leak between two orders
        node.live = true;
        return index;
    }

    void release(NodeIndex index) noexcept {
        OrderNode& node = nodes_[index];
        // SCRUB before returning to the free list: the mitigation for the one real
        // disadvantage of indices over pointers. A stale index into a recycled node would
        // otherwise read a DIFFERENT LIVE ORDER's fields and look plausible.
        node = OrderNode{};
        node.live = false;
        node.next = free_head_;
        free_head_ = index;
        ++free_count_;
    }

    [[nodiscard]] NodeIndex free_head() const noexcept { return free_head_; }

    [[nodiscard]] bool audit() const {
        std::uint32_t seen = 0;
        std::vector<bool> visited(nodes_.size(), false);
        NodeIndex cursor = free_head_;
        while (cursor != kNullNode) {
            if (cursor >= nodes_.size() || visited[cursor]) {
                return false;  // out of range, or a cycle
            }
            if (nodes_[cursor].live) {
                return false;  // a live node on the free list
            }
            visited[cursor] = true;
            ++seen;
            if (seen > nodes_.size()) {
                return false;
            }
            cursor = nodes_[cursor].next;
        }
        if (seen != free_count_) {
            return false;
        }
        std::uint32_t live = 0;
        for (const OrderNode& node : nodes_) {
            if (node.live) {
                ++live;
            }
        }
        return live == live_count();
    }

private:
    std::vector<OrderNode> nodes_;
    NodeIndex free_head_ = kNullNode;
    std::uint32_t free_count_ = 0;
};

// =============================================================================
// SECTION 6: OrderIndex - order id to node index, open addressed (reproduced).
//
// Power-of-two slot array, linear probing, BACKWARD-SHIFT DELETION and no tombstones, so
// the table never degrades and never needs a rehash on the hot path. Multiply-shift hash so
// that sequential ids do not collide in bursts.
//
// NEW RELEVANCE IN STEP 5: amend is a LOOKUP-then-mutate command, so it is the third
// consumer of this table after new-order duplicate detection and cancel. It is also where
// the "id is not consumed" property of a rejected Fok is asserted: index.size() must not
// move, and the same id must be usable afterwards.
// =============================================================================
class OrderIndex {
public:
    explicit OrderIndex(std::uint32_t min_capacity) {
        std::uint32_t slots = 16;
        while (slots < min_capacity * 2) {
            slots *= 2;
        }
        slots_.assign(slots, Slot{});
        mask_ = slots - 1;
    }

    [[nodiscard]] std::uint32_t slot_count() const noexcept {
        return static_cast<std::uint32_t>(slots_.size());
    }
    [[nodiscard]] std::uint32_t size() const noexcept { return size_; }

    [[nodiscard]] std::uint32_t bucket_of(OrderId id) const noexcept {
        const std::uint64_t mixed = id * 11400714819323198485ull;
        return static_cast<std::uint32_t>(mixed >> 32) & mask_;
    }

    [[nodiscard]] bool insert(OrderId id, NodeIndex node) noexcept {
        if (size_ * 2 >= slots_.size()) {
            return false;
        }
        std::uint32_t i = bucket_of(id);
        while (slots_[i].occupied) {
            if (slots_[i].id == id) {
                return false;
            }
            i = (i + 1) & mask_;
        }
        slots_[i].occupied = true;
        slots_[i].id = id;
        slots_[i].node = node;
        ++size_;
        return true;
    }

    [[nodiscard]] NodeIndex find(OrderId id) const noexcept {
        std::uint32_t i = bucket_of(id);
        while (slots_[i].occupied) {
            if (slots_[i].id == id) {
                return slots_[i].node;
            }
            i = (i + 1) & mask_;
        }
        return kNullNode;
    }

    [[nodiscard]] bool erase(OrderId id) noexcept {
        std::uint32_t i = bucket_of(id);
        while (slots_[i].occupied) {
            if (slots_[i].id == id) {
                erase_at(i);
                return true;
            }
            i = (i + 1) & mask_;
        }
        return false;
    }

    [[nodiscard]] bool audit() const {
        std::uint32_t occupied = 0;
        for (const Slot& slot : slots_) {
            if (!slot.occupied) {
                continue;
            }
            ++occupied;
            std::uint32_t i = bucket_of(slot.id);
            bool reachable = false;
            for (std::uint32_t steps = 0; steps <= mask_; ++steps) {
                if (!slots_[i].occupied) {
                    break;
                }
                if (slots_[i].id == slot.id) {
                    reachable = true;
                    break;
                }
                i = (i + 1) & mask_;
            }
            if (!reachable) {
                return false;
            }
        }
        return occupied == size_;
    }

private:
    struct Slot {
        OrderId id = kInvalidOrderId;
        NodeIndex node = kNullNode;
        bool occupied = false;
    };

    [[nodiscard]] std::uint32_t distance(std::uint32_t from, std::uint32_t to) const noexcept {
        return (to - from) & mask_;
    }

    void erase_at(std::uint32_t hole) noexcept {
        slots_[hole].occupied = false;
        --size_;
        std::uint32_t i = (hole + 1) & mask_;
        while (slots_[i].occupied) {
            const std::uint32_t home = bucket_of(slots_[i].id);
            if (distance(home, hole) < distance(home, i)) {
                slots_[hole] = slots_[i];
                slots_[i].occupied = false;
                hole = i;
            }
            i = (i + 1) & mask_;
        }
    }

    std::vector<Slot> slots_;
    std::uint32_t mask_ = 0;
    std::uint32_t size_ = 0;
};

// =============================================================================
// SECTION 7: the flat book side (reproduced, plus reduce() and worse-tick navigation).
//
// A Level is 24 bytes: head index, tail index, total quantity, order count. Head AND tail
// are stored because fills happen at the head and new orders join at the tail, and both
// must be O(1).
//
// TWO ADDITIONS IN STEP 5, and they are both small on purpose - the whole claim of this
// step is that lifecycle semantics live in the ENGINE, and the book only needs to be able
// to do two new physical things:
//
//   reduce(node, delta)   - shrink a resting order IN PLACE, without unlinking it. This one
//                           method is the entire mechanical content of "amend retains queue
//                           priority": the node's neighbours are untouched, so its position
//                           is untouched, so every order behind it stays behind it. Doing it
//                           as remove-then-rest would be four times as much code AND would
//                           silently move the order to the back.
//   next_worse_tick(tick) - the next occupied level further from the touch. Needed by the
//                           read-only feasibility pass, which must walk the crossing
//                           liquidity without consuming it, and therefore cannot use
//                           fill_best() as its iterator.
// =============================================================================
struct Level {
    NodeIndex head = kNullNode;
    NodeIndex tail = kNullNode;
    Quantity total_quantity = 0;
    std::uint32_t order_count = 0;

    [[nodiscard]] bool empty() const noexcept { return head == kNullNode; }
};

class FlatBookSide {
public:
    FlatBookSide(Side s, const TickRange& range, NodePool& pool)
        : side_(s), range_(range), pool_(pool), levels_(range.tick_count()),
          occupancy_(range.tick_count()) {}

    [[nodiscard]] Side side() const noexcept { return side_; }
    [[nodiscard]] bool empty() const noexcept { return best_tick_ == kNoTick; }
    [[nodiscard]] std::size_t live_orders() const noexcept { return live_orders_; }
    [[nodiscard]] Quantity total_quantity() const noexcept { return total_quantity_; }
    [[nodiscard]] const Level& level_at(TickIndex tick) const noexcept { return levels_[tick]; }
    [[nodiscard]] TickIndex best_tick() const noexcept { return best_tick_; }

    [[nodiscard]] bool best_price(Price& out) const noexcept {
        if (best_tick_ == kNoTick) {
            return false;
        }
        out = range_.to_price(best_tick_);
        return true;
    }

    // NEW IN STEP 5. The next occupied level WORSE than `tick` for this side: lower for a
    // bid, higher for an ask. kNoTick when there is none.
    //
    // The underflow guard is not decoration. On the bid side, asking for
    // highest_at_or_below(tick - 1) with tick == 0 wraps to 0xFFFFFFFF, which the bitmap
    // clamps back to the TOP of the band - so the walk would jump from the worst bid to the
    // BEST bid and count the same liquidity twice, in a loop that never terminates. This is
    // the kind of bug that only appears when the walk reaches the edge of the band, i.e.
    // never in a hand-written test and always in production.
    [[nodiscard]] TickIndex next_worse_tick(TickIndex tick) const noexcept {
        if (tick == kNoTick) {
            return kNoTick;
        }
        if (side_ == Side::Buy) {
            if (tick == 0) {
                return kNoTick;
            }
            return occupancy_.highest_at_or_below(tick - 1u);
        }
        const std::uint32_t next = tick + 1u;
        if (next >= range_.tick_count()) {
            return kNoTick;
        }
        return occupancy_.lowest_at_or_above(next);
    }

    void rest(TickIndex tick, NodeIndex node) noexcept {
        OrderNode& n = pool_[node];
        n.tick = tick;
        n.side = side_;
        Level& level = levels_[tick];
        n.prev = level.tail;
        n.next = kNullNode;
        if (level.tail != kNullNode) {
            pool_[level.tail].next = node;
        } else {
            level.head = node;
            occupancy_.set(tick);  // the level just came into existence
        }
        level.tail = node;
        level.total_quantity += n.remaining;
        ++level.order_count;
        ++live_orders_;
        total_quantity_ += n.remaining;
        // The cached best tick, maintained incrementally on the cheap side: a new level can
        // only IMPROVE the best price. The expensive direction is in unlink_node.
        if (best_tick_ == kNoTick || is_better_tick(tick, best_tick_)) {
            best_tick_ = tick;
        }
    }

    // NEW IN STEP 5. Shrink a resting order in place by `delta`, keeping its queue position.
    //
    // Preconditions are checked and reported rather than assumed, because this is reachable
    // from a participant command. delta == remaining is REFUSED rather than treated as a
    // cancel: an order with zero remaining quantity resting in the book would be a phantom
    // that the audit rejects and that no amount of downstream cleverness can interpret. The
    // engine turns amend-to-zero into an explicit rejection well before this point; the
    // check here is the structural backstop.
    [[nodiscard]] Status reduce(NodeIndex node, Quantity delta) noexcept {
        OrderNode& n = pool_[node];
        if (delta == 0 || delta >= n.remaining) {
            return Status::ZeroQuantity;
        }
        n.remaining -= delta;
        Level& level = levels_[n.tick];
        level.total_quantity -= delta;
        total_quantity_ -= delta;
        // Deliberately NOT touched: n.prev, n.next, level.head, level.tail,
        // level.order_count, live_orders_, the occupancy bit and the cached best tick. That
        // list IS the definition of "priority retained", and it is why this is five lines.
        return Status::Ok;
    }

    struct BestFill {
        Quantity filled = 0;
        OrderId resting_id = kInvalidOrderId;
        ClientId resting_client = kInvalidClientId;
        Price price = 0;
        TickIndex tick = kNoTick;
        bool resting_fully_filled = false;
        bool level_now_empty = false;
    };

    [[nodiscard]] BestFill fill_best(Quantity wanted) noexcept {
        BestFill result;
        if (best_tick_ == kNoTick || wanted == 0) {
            return result;
        }
        const TickIndex tick = best_tick_;
        Level& level = levels_[tick];
        const NodeIndex head = level.head;
        OrderNode& node = pool_[head];

        result.tick = tick;
        result.price = range_.to_price(tick);
        result.resting_id = node.id;
        result.resting_client = node.client;
        result.filled = (node.remaining <= wanted) ? node.remaining : wanted;

        node.remaining -= result.filled;
        level.total_quantity -= result.filled;
        total_quantity_ -= result.filled;

        if (node.remaining == 0) {
            result.resting_fully_filled = true;
            unlink_node(head);
            pool_.release(head);
            result.level_now_empty = levels_[tick].empty();
        }
        return result;
    }

    // O(1) removal from anywhere in the queue: the node knows its neighbours.
    void unlink_node(NodeIndex index) noexcept {
        OrderNode& node = pool_[index];
        Level& level = levels_[node.tick];
        if (node.prev != kNullNode) {
            pool_[node.prev].next = node.next;
        } else {
            level.head = node.next;
        }
        if (node.next != kNullNode) {
            pool_[node.next].prev = node.prev;
        } else {
            level.tail = node.prev;
        }
        level.total_quantity -= node.remaining;
        --level.order_count;
        --live_orders_;
        total_quantity_ -= node.remaining;
        node.prev = kNullNode;
        node.next = kNullNode;

        if (level.head == kNullNode) {
            // Clear the occupancy bit FIRST, then repair the cached best tick from the
            // bitmap - in that order, or the search finds the level it is trying to skip.
            occupancy_.clear(node.tick);
            level.tail = kNullNode;
            level.total_quantity = 0;
            level.order_count = 0;
            if (best_tick_ == node.tick) {
                best_tick_ = search_best_tick();
            }
        }
    }

    [[nodiscard]] const LevelBitmap& occupancy() const noexcept { return occupancy_; }

    // Re-derive EVERYTHING denormalised - level totals and counts, side aggregates, the
    // occupancy bitmap, the cached best tick, and the list structure in both directions -
    // and compare. Five denormalised values, any one of which can drift.
    [[nodiscard]] bool audit() const {
        if (!occupancy_.audit()) {
            return false;
        }
        Quantity total = 0;
        std::size_t orders = 0;
        for (TickIndex tick = 0; tick < range_.tick_count(); ++tick) {
            const Level& level = levels_[tick];
            const bool occupied = occupancy_.test(tick);
            if (occupied != !level.empty()) {
                return false;
            }
            if (level.empty()) {
                if (level.tail != kNullNode || level.total_quantity != 0 ||
                    level.order_count != 0) {
                    return false;
                }
                continue;
            }
            Quantity level_total = 0;
            std::uint32_t count = 0;
            NodeIndex cursor = level.head;
            NodeIndex previous = kNullNode;
            while (cursor != kNullNode) {
                const OrderNode& node = pool_[cursor];
                if (!node.live || node.remaining == 0) {
                    return false;
                }
                if (node.tick != tick || node.side != side_) {
                    return false;
                }
                if (node.prev != previous) {
                    return false;
                }
                level_total += node.remaining;
                ++count;
                if (count > pool_.capacity()) {
                    return false;  // a cycle in the list
                }
                previous = cursor;
                cursor = node.next;
            }
            if (previous != level.tail) {
                return false;
            }
            if (level_total != level.total_quantity || count != level.order_count) {
                return false;
            }
            total += level_total;
            orders += count;
        }
        if (total != total_quantity_ || orders != live_orders_) {
            return false;
        }
        // NEW IN STEP 5: the worse-tick walk must visit exactly the occupied levels, in
        // order, starting from the touch. This is what makes the feasibility pass
        // trustworthy: if navigation could skip a level, Fok would under-count available
        // liquidity and reject orders it should have filled - a failure mode that produces
        // no crash, no audit failure anywhere else, and an unhappy participant.
        std::size_t walked = 0;
        TickIndex cursor_tick = best_tick_;
        TickIndex previous_tick = kNoTick;
        while (cursor_tick != kNoTick) {
            if (levels_[cursor_tick].empty()) {
                return false;
            }
            if (previous_tick != kNoTick && !is_better_tick(previous_tick, cursor_tick)) {
                return false;  // the walk must go strictly worse, or it could loop
            }
            ++walked;
            if (walked > range_.tick_count()) {
                return false;
            }
            previous_tick = cursor_tick;
            cursor_tick = next_worse_tick(cursor_tick);
        }
        std::size_t occupied_levels = 0;
        for (TickIndex tick = 0; tick < range_.tick_count(); ++tick) {
            if (!levels_[tick].empty()) {
                ++occupied_levels;
            }
        }
        if (walked != occupied_levels) {
            return false;
        }
        // The cached best tick must equal what a fresh search would find.
        return best_tick_ == search_best_tick();
    }

private:
    [[nodiscard]] bool is_better_tick(TickIndex a, TickIndex b) const noexcept {
        return better_price(side_, range_.to_price(a), range_.to_price(b));
    }

    [[nodiscard]] TickIndex search_best_tick() const noexcept {
        return side_ == Side::Buy ? occupancy_.highest_at_or_below(range_.tick_count() - 1)
                                  : occupancy_.lowest_at_or_above(0);
    }

    Side side_;
    TickRange range_;
    NodePool& pool_;
    std::vector<Level> levels_;
    LevelBitmap occupancy_;
    TickIndex best_tick_ = kNoTick;
    std::size_t live_orders_ = 0;
    Quantity total_quantity_ = 0;
};

// =============================================================================
// SECTION 8: the engine. Same structures as step 4, three new lifecycle behaviours.
//
// THREAD OWNERSHIP, restated because it is what makes all of this safe: every mutable
// piece of state below - the pool, the id index, both book sides, the sink reference - is
// owned by exactly ONE engine thread, and no other thread reads or writes any of it. There
// is no lock anywhere in this file and there must not be one, because a lock on the
// matching path is a queue, and a queue is a latency distribution with a tail. Commands
// arrive through a single-producer ring written by a gateway thread and are consumed here
// in sequence order; events leave through the sink into another ring. The engine never
// calls a clock (timestamps arrive stamped) and never allocates.
//
// THE ONE STRUCTURAL CHANGE IN THIS SECTION: step 4's on_new_order did the sweep and the
// remainder disposition inline. Here they are separate functions - sweep() and
// apply_aggressive() - for one concrete reason: amend's lose-priority path must re-enter
// through EXACTLY the same code a new order takes, including the sweep, or an amend that
// reprices across the spread would leave the book crossed. Two call sites means the code
// must be a function; it is not gratuitous decomposition.
// =============================================================================
class MatchingEngine {
public:
    // max_protection_ticks is the venue's cap on how far a market order may reach past the
    // touch, and it is a CONFIGURATION value, not a per-order one, because it is a risk
    // control the venue owns rather than a preference the participant expresses. The
    // participant's own protection_ticks is honoured only up to this cap:
    //   protection = min(cmd.protection_ticks, max_protection_ticks)
    // which means a participant can be more conservative than the venue but never less.
    MatchingEngine(const TickRange& range, std::uint32_t order_capacity, EventSink& sink,
                   std::uint32_t max_protection_ticks = 10)
        : range_(range), pool_(order_capacity), index_(order_capacity),
          bids_(Side::Buy, range, pool_), asks_(Side::Sell, range, pool_), sink_(sink),
          max_protection_ticks_(max_protection_ticks) {
        // A protection wider than the whole band is not wrong once clamped, merely
        // meaningless; refusing it at startup forces the operator to state a real number
        // instead of discovering later that the cap never bound anything.
        if (max_protection_ticks_ >= range.tick_count()) {
            std::printf("FATAL: max_protection_ticks must be < tick_count\n");
            std::abort();
        }
    }

    MatchingEngine(const MatchingEngine&) = delete;
    MatchingEngine& operator=(const MatchingEngine&) = delete;
    MatchingEngine(MatchingEngine&&) = delete;
    MatchingEngine& operator=(MatchingEngine&&) = delete;

    [[nodiscard]] const FlatBookSide& side(Side s) const noexcept {
        return s == Side::Buy ? bids_ : asks_;
    }
    [[nodiscard]] const NodePool& pool() const noexcept { return pool_; }
    [[nodiscard]] const OrderIndex& index() const noexcept { return index_; }
    [[nodiscard]] const TickRange& range() const noexcept { return range_; }
    [[nodiscard]] std::uint32_t max_protection_ticks() const noexcept {
        return max_protection_ticks_;
    }

    [[nodiscard]] bool best_bid(Price& out) const noexcept { return bids_.best_price(out); }
    [[nodiscard]] bool best_ask(Price& out) const noexcept { return asks_.best_price(out); }

    // -------------------------------------------------------------------------
    // THE READ-ONLY FEASIBILITY PASS. This function is the reason step 5 exists.
    //
    // It is `const` and it is `noexcept`, and both are load-bearing rather than decorative:
    // `const` is the compiler CHECKING the property the whole Fok design rests on, namely
    // that answering the question cannot change the answer. If a future maintainer tries to
    // "optimise" this by consuming as it goes, the build breaks. That is a much better
    // guarantee than a comment saying "do not mutate here".
    //
    // WHY IT CANNOT BE A FLAG INSIDE THE SWEEP. The tempting shape is
    // `sweep(cmd, dry_run=true)`, one function with a branch. It is a trap for three
    // reasons. First, the sweep mutates in a dozen places (node.remaining, level totals,
    // side aggregates, occupancy, cached best tick, the pool free list, the id index) and
    // every one of them would need the branch, so the "one flag" turns into twelve chances
    // to miss one. Second, the dry-run path would be the only caller of a version of the
    // loop that never runs in the common case, which is the definition of code that is
    // always broken. Third, and decisively: the sweep PUBLISHES. A dry run that publishes
    // is a lie told to the entire market, and a dry run that does not publish is a second
    // publication policy hidden inside a hot loop.
    //
    // WHY LEVEL TOTALS AND NOT AN ORDER WALK. With no per-order reason to skip an order,
    // the sum of the crossing levels' cached totals IS the available liquidity, and it costs
    // one load per level instead of one per order. Step 6's self-trade prevention introduces
    // the first per-order reason to skip (a resting order belonging to the aggressor), and
    // it will force this function down to per-order granularity. Named here so that the
    // change is a planned consequence rather than a surprise.
    //
    // The `needed` early exit matters for a market-wide reason, not a micro one: a Fok for
    // 10 lots into a book with 900 levels must not walk 900 levels to discover it can fill.
    // -------------------------------------------------------------------------
    [[nodiscard]] Quantity feasible_quantity(Side aggressor, Price limit,
                                             Quantity needed) const noexcept {
        Quantity available = 0;
        const FlatBookSide& other = side(opposite(aggressor));
        TickIndex tick = other.best_tick();
        while (tick != kNoTick && available < needed) {
            if (!crosses(aggressor, limit, range_.to_price(tick))) {
                break;  // every remaining level is worse, so nothing further can help
            }
            available += other.level_at(tick).total_quantity;
            tick = other.next_worse_tick(tick);
        }
        return available;
    }

    [[nodiscard]] Status on_new_order(const NewOrder& cmd) {
        // VALIDATION ORDER IS PART OF THE CONTRACT. When an order is bad in two ways at
        // once, the reason it gets back is observable, so it must be decided rather than
        // incidental. Cheapest and most fundamental first: intrinsic properties of the
        // message before anything that has to look at the book.
        TickIndex limit_tick = kNoTick;
        const Status validation = validate(cmd, limit_tick);
        if (!ok(validation)) {
            emit_rejected(cmd, validation);
            return validation;
        }

        // (Market, Gtc) -> Ioc. A market order that rested would be resting at the synthetic
        // protection price, which is a price the participant never named. The intent of
        // (Market, Gtc) is unambiguous, so coercion beats rejection - but it is documented
        // and asserted, never silent.
        TimeInForce effective_tif = cmd.tif;
        if (cmd.type == OrderType::Market && cmd.tif == TimeInForce::Gtc) {
            effective_tif = TimeInForce::Ioc;
        }

        const Price effective_limit = range_.to_price(limit_tick);

        if (effective_tif == TimeInForce::Fok) {
            // CHECK, THEN ACT. Everything below this branch is untouched at this point:
            // the book, the pool, the index, the sequence of published events. That is the
            // entire property Fok needs, and the test asserts every part of it separately
            // rather than trusting the status code.
            const Quantity available =
                feasible_quantity(cmd.side, effective_limit, cmd.quantity);
            if (available < cmd.quantity) {
                emit_rejected(cmd, Status::FillOrKillInfeasible);
                return Status::FillOrKillInfeasible;
            }
        }

        const ApplyResult applied = apply_aggressive(cmd, limit_tick, effective_tif);
        emit_accepted(cmd, effective_limit, applied.filled, applied.rested);
        return Status::Ok;
    }

    // CANCEL: O(1) and independent of book depth. One hash lookup, one ownership check, one
    // unlink, one release, one index erase. Unchanged from step 4, including the answer to
    // the cancel-versus-fill race: the arbitration already happened upstream when sequence
    // numbers were assigned, so a cancel for an order that just filled is UnknownOrderId and
    // the participant already has the fill in their stream.
    [[nodiscard]] Status on_cancel(OrderId id, ClientId client) {
        const NodeIndex node = index_.find(id);
        if (node == kNullNode) {
            emit_simple_reject(id, client, Status::UnknownOrderId);
            return Status::UnknownOrderId;
        }
        const OrderNode& n = pool_[node];
        if (n.client != client) {
            emit_simple_reject(id, client, Status::NotOrderOwner);
            return Status::NotOrderOwner;
        }
        const Side s = n.side;
        const Price price = range_.to_price(n.tick);
        const Quantity removed = n.remaining;
        side_mut(s).unlink_node(node);
        pool_.release(node);
        if (!index_.erase(id)) {
            std::printf("FATAL: cancel could not erase from index\n");
            std::abort();
        }
        emit_canceled(id, client, s, price, removed, CancelReason::UserRequest);
        emit_level_update(s, price);
        return Status::Ok;
    }

    // -------------------------------------------------------------------------
    // AMEND. The priority rule and its justification are argued at the top of the file;
    // this is the mechanism.
    //
    // Note what amend is NOT allowed to be: an UPSERT. An amend for an unknown id is
    // rejected, never turned into an insert. A participant who amends an order that filled
    // a microsecond earlier would otherwise silently acquire a brand new order and a brand
    // new position they never asked for - which is the same class of bug as a market order
    // with no protection, and just as expensive.
    // -------------------------------------------------------------------------
    [[nodiscard]] Status on_amend(const AmendOrder& cmd) {
        const NodeIndex node = index_.find(cmd.id);
        if (node == kNullNode) {
            emit_simple_reject(cmd.id, cmd.client, Status::UnknownOrderId);
            return Status::UnknownOrderId;
        }
        {
            const OrderNode& resting = pool_[node];
            if (resting.client != cmd.client) {
                // Authorisation before mutation, exactly as in cancel. Without it an order
                // id is a capability and anyone who can guess one can reprice a
                // competitor's quote.
                emit_simple_reject(cmd.id, cmd.client, Status::NotOrderOwner);
                return Status::NotOrderOwner;
            }
        }
        if (cmd.new_quantity == 0) {
            // Amend-to-zero is NOT accepted as a cancel. A venue that conflates them gives
            // the participant two ways to express one intent and then has to specify which
            // events each produces, which is a spec question with no good answer. One
            // intent, one message.
            emit_simple_reject(cmd.id, cmd.client, Status::ZeroQuantity);
            return Status::ZeroQuantity;
        }
        TickIndex new_tick = kNoTick;
        const Status resolved = range_.to_index(cmd.new_price, new_tick);
        if (!ok(resolved)) {
            emit_simple_reject(cmd.id, cmd.client, resolved);
            return resolved;
        }

        // Snapshot everything needed BEFORE any mutation, by value. Reading these out of the
        // node after the node has been released would be reading a scrubbed node, and
        // reading them out of a reference held across the release would be a dangling
        // reference. Copying three scalars is free and removes the whole question.
        const Side amend_side = pool_[node].side;
        const TickIndex old_tick = pool_[node].tick;
        const Quantity old_quantity = pool_[node].remaining;

        if (new_tick == old_tick && cmd.new_quantity == old_quantity) {
            // A no-op amend is REJECTED rather than acked, because an accepted no-op forces
            // the spec to answer "does it keep priority?" for a change that does not exist,
            // and every possible answer is a trap for somebody.
            emit_simple_reject(cmd.id, cmd.client, Status::AmendIsNoOp);
            return Status::AmendIsNoOp;
        }

        if (new_tick == old_tick && cmd.new_quantity < old_quantity) {
            // ---- RETAIN PRIORITY --------------------------------------------------
            // Same price, strictly less quantity. The node is reduced IN PLACE: its
            // neighbours, and therefore its queue position, are untouched. The only proof
            // of that is the queue-order assertion in the test - a status code cannot
            // distinguish this from a remove-and-re-enter that happened to land in the same
            // place.
            const Status reduced =
                side_mut(amend_side).reduce(node, old_quantity - cmd.new_quantity);
            if (!ok(reduced)) {
                // Unreachable while new_quantity is in (0, old_quantity), which the two
                // branches above guarantee. Reported rather than ignored so that a future
                // change to reduce()'s preconditions cannot silently turn an amend into a
                // no-op that still acks.
                emit_simple_reject(cmd.id, cmd.client, reduced);
                return reduced;
            }
            emit_level_update(amend_side, cmd.new_price);
            emit_amended(cmd, amend_side, cmd.new_quantity, 0, true);
            return Status::Ok;
        }

        // ---- LOSE PRIORITY ------------------------------------------------------
        // A price change, or a quantity increase. Remove the node and re-enter through the
        // ordinary new-order path.
        //
        // The removal is PUBLISHED (OrderCanceled with reason AmendReplace, then the level
        // update for the old level) and that is not optional: a consumer maintaining an
        // order-by-order book must delete the old node before the new one appears, or it
        // double-counts the quantity. AmendReplace rather than UserRequest because the
        // participant did not ask for a cancel and must not have to guess.
        side_mut(amend_side).unlink_node(node);
        pool_.release(node);
        if (!index_.erase(cmd.id)) {
            std::printf("FATAL: amend could not erase from index\n");
            std::abort();
        }
        const Price old_price = range_.to_price(old_tick);
        emit_canceled(cmd.id, cmd.client, amend_side, old_price, old_quantity,
                      CancelReason::AmendReplace);
        emit_level_update(amend_side, old_price);

        // Re-enter through the SAME path a new order takes, so that an amend which reprices
        // ACROSS THE SPREAD trades instead of leaving the book crossed. A version that just
        // moved the node to another level would produce an internally inconsistent book that
        // no participant can act on - and the audit below would catch it, which is how this
        // was found rather than argued.
        //
        // Gtc, and Limit, unconditionally: an amend is an operation on a resting order, so
        // Gtc is the only time in force it can have. An "amend to Ioc" is a cancel plus a
        // new Ioc order, which the participant can already send.
        NewOrder replacement;
        replacement.id = cmd.id;
        replacement.client = cmd.client;
        replacement.side = amend_side;
        replacement.type = OrderType::Limit;
        replacement.tif = TimeInForce::Gtc;
        replacement.limit_price = cmd.new_price;
        replacement.quantity = cmd.new_quantity;
        // The NEW timestamp, not the old entry time. The order has genuinely lost its place
        // in time; carrying the old entry_ts forward would leave the book claiming an
        // arrival order that its queue no longer reflects, and any later tie-break or
        // analysis built on entry_ts would be wrong. The retain branch above leaves entry_ts
        // alone; both halves of that claim are asserted in the amend tests through
        // pool()[index().find(id)].entry_ts.
        replacement.ts = cmd.ts;

        const ApplyResult applied = apply_aggressive(replacement, new_tick, TimeInForce::Gtc);
        emit_amended(cmd, amend_side, applied.rested, applied.filled, false);
        return Status::Ok;
    }

    [[nodiscard]] std::size_t live_orders() const noexcept {
        return bids_.live_orders() + asks_.live_orders();
    }

    [[nodiscard]] bool audit() const {
        if (!pool_.audit() || !index_.audit()) {
            return false;
        }
        if (!bids_.audit() || !asks_.audit()) {
            return false;
        }
        // Three independent counts of the same thing. If any pair disagrees, something
        // leaked - and amend is the command most likely to leak one, because it is the only
        // command that both removes and adds.
        if (pool_.live_count() != index_.size()) {
            return false;
        }
        if (pool_.live_count() != bids_.live_orders() + asks_.live_orders()) {
            return false;
        }
        // Not crossed, and not locked either: equal prices must have traded.
        Price bid = 0;
        Price ask = 0;
        if (bids_.best_price(bid) && asks_.best_price(ask) && bid >= ask) {
            return false;
        }
        return true;
    }

private:
    struct ApplyResult {
        Quantity filled = 0;
        Quantity rested = 0;
        Quantity canceled = 0;
    };

    struct SweepResult {
        Quantity filled = 0;
        Quantity remaining = 0;
    };

    [[nodiscard]] FlatBookSide& side_mut(Side s) noexcept {
        return s == Side::Buy ? bids_ : asks_;
    }

    [[nodiscard]] Status validate(const NewOrder& cmd, TickIndex& tick) const {
        if (cmd.quantity == 0) {
            return Status::ZeroQuantity;
        }
        if (cmd.id == kInvalidOrderId) {
            return Status::UnknownOrderId;
        }
        if (cmd.client == kInvalidClientId) {
            return Status::NotOrderOwner;
        }
        // Duplicate detection covers only LIVE ids, which is the right definition and worth
        // stating: an Ioc or Fok order never rests, so its id never enters the index and is
        // reusable immediately. That is not a hole - the id identified a command that is
        // completely finished, and a later cancel for it is correctly UnknownOrderId.
        if (index_.find(cmd.id) != kNullNode) {
            return Status::DuplicateOrderId;
        }
        return resolve_limit_tick(cmd, tick);
    }

    // -------------------------------------------------------------------------
    // MARKET ORDER CONVERSION. The only place in the engine that knows market orders exist.
    //
    // Everything downstream sees a limit order, which is why the sweep has no "market"
    // branch. Turning a mode into a value at the boundary, so the hot loop stays single, is
    // the same move as converting a price into a tick index at the boundary.
    // -------------------------------------------------------------------------
    [[nodiscard]] Status resolve_limit_tick(const NewOrder& cmd, TickIndex& limit_tick) const {
        if (cmd.type == OrderType::Limit) {
            // protection_ticks is deliberately IGNORED here rather than validated. It is a
            // market-order field; rejecting a limit order that carries a stray value would
            // punish a client library for filling in a struct field, and the test asserts
            // this choice so it cannot drift.
            return range_.to_index(cmd.limit_price, limit_tick);
        }
        const FlatBookSide& other = side(opposite(cmd.side));
        const TickIndex touch = other.best_tick();
        if (touch == kNoTick) {
            // Nothing to trade against. Rejecting is the only defensible answer: a market
            // order cannot rest, because it has no price of its own, and silently discarding
            // it would leave the participant believing it might still fill.
            return Status::NoLiquidityForMarketOrder;
        }
        const std::uint32_t protection = cmd.protection_ticks < max_protection_ticks_
                                             ? cmd.protection_ticks
                                             : max_protection_ticks_;
        const std::uint32_t last_tick = range_.tick_count() - 1u;
        if (cmd.side == Side::Buy) {
            // Widened to 64 bits before the add: touch + protection can exceed the band, and
            // a 32-bit add that wrapped would produce a tiny tick index, i.e. a buy order
            // with a limit BELOW the market, which would silently fill nothing. Clamping to
            // the top of the band is the correct behaviour and the arithmetic must be able
            // to detect that it needs to clamp.
            const std::uint64_t wide = static_cast<std::uint64_t>(touch) + protection;
            limit_tick = wide > last_tick ? last_tick : static_cast<TickIndex>(wide);
        } else {
            // The mirror image, and the guard is against unsigned underflow rather than
            // overflow. protection >= touch means the band reaches the bottom of the range.
            limit_tick = protection >= touch ? 0u : touch - protection;
        }
        return Status::Ok;
    }

    // The sweep. Structurally identical to step 4's inline loop - the same three termination
    // conditions, the same coalesced one-LevelUpdate-per-touched-level framing - now a
    // function because amend calls it too. It holds NO iterator and NO reference across a
    // mutation: every loop iteration re-reads the best price, which is a cached integer, so
    // re-reading costs nothing and the iterator-invalidation bug is unrepresentable rather
    // than merely avoided.
    [[nodiscard]] SweepResult sweep(const NewOrder& cmd, Price limit) {
        SweepResult out;
        out.remaining = cmd.quantity;
        FlatBookSide& other = side_mut(opposite(cmd.side));

        Price best_other_price = 0;
        Price level_price = 0;
        bool level_open = false;
        while (out.remaining > 0 && other.best_price(best_other_price) &&
               crosses(cmd.side, limit, best_other_price)) {
            if (level_open && best_other_price != level_price) {
                emit_level_update(opposite(cmd.side), level_price);
            }
            level_price = best_other_price;
            level_open = true;

            const FlatBookSide::BestFill fill = other.fill_best(out.remaining);
            if (fill.resting_fully_filled) {
                if (!index_.erase(fill.resting_id)) {
                    // The id index and the book must agree. A filled order left in the index
                    // would make a later cancel find a node belonging to somebody else.
                    std::printf("FATAL: filled order missing from index\n");
                    std::abort();
                }
            }
            out.remaining -= fill.filled;
            out.filled += fill.filled;
            emit_trade(cmd, fill.price, fill.resting_id, fill.resting_client, fill.filled,
                       fill.resting_fully_filled);
            if (fill.filled == 0) {
                break;  // unreachable while the invariants hold; a stall beats a spin
            }
        }
        if (level_open) {
            emit_level_update(opposite(cmd.side), level_price);
        }
        return out;
    }

    // REMAINDER DISPOSITION - the entire functional difference between Gtc and Ioc, in one
    // branch, which is exactly the point being made: Ioc is a one-branch change and Fok is
    // not, because Ioc's decision happens AFTER the fills and Fok's must happen BEFORE them.
    [[nodiscard]] ApplyResult apply_aggressive(const NewOrder& cmd, TickIndex limit_tick,
                                               TimeInForce effective_tif) {
        const Price limit = range_.to_price(limit_tick);
        const SweepResult swept = sweep(cmd, limit);
        ApplyResult out;
        out.filled = swept.filled;

        if (swept.remaining == 0) {
            return out;  // fully filled: nothing to rest and nothing to cancel
        }

        if (effective_tif != TimeInForce::Gtc) {
            // Ioc (and a market order, which was coerced to Ioc): the fills already happened
            // and are KEPT; only the leftover is discarded. "Act, then discard."
            //
            // A Fok order cannot reach here with a remainder, because feasibility was
            // verified before any mutation. If a future change breaks that guarantee, this
            // line cancels the remainder rather than resting a Fok order, which is the safe
            // direction to fail: a participant who asked for all-or-nothing and got nothing
            // is disappointed, whereas one who got a resting order they never authorised is
            // exposed.
            emit_canceled(cmd.id, cmd.client, cmd.side, limit, swept.remaining,
                          CancelReason::IocRemainder);
            out.canceled = swept.remaining;
            return out;
        }

        const NodeIndex node = pool_.allocate();
        if (node == kNullNode) {
            // The pool ran out, possibly AFTER the order already traded. It cannot be
            // rejected - the trades are facts - and it cannot rest. Cancelling the remainder
            // is the only outcome that is both honest and bounded.
            emit_canceled(cmd.id, cmd.client, cmd.side, limit, swept.remaining,
                          CancelReason::EngineCapacity);
            out.canceled = swept.remaining;
            return out;
        }
        OrderNode& n = pool_[node];
        n.id = cmd.id;
        n.client = cmd.client;
        n.remaining = swept.remaining;
        n.entry_ts = cmd.ts;
        if (!index_.insert(cmd.id, node)) {
            std::printf("FATAL: order index insert failed\n");
            std::abort();
        }
        side_mut(cmd.side).rest(limit_tick, node);
        out.rested = swept.remaining;
        emit_level_update(cmd.side, limit);
        return out;
    }

    void emit_rejected(const NewOrder& cmd, Status status) {
        Event ev;
        ev.kind = EventKind::OrderRejected;
        ev.order_id = cmd.id;
        ev.client = cmd.client;
        ev.side = cmd.side;
        ev.price = cmd.limit_price;
        ev.quantity = cmd.quantity;
        ev.status = status;
        sink_.publish(ev);
    }

    void emit_simple_reject(OrderId id, ClientId client, Status status) {
        Event ev;
        ev.kind = EventKind::OrderRejected;
        ev.order_id = id;
        ev.client = client;
        ev.status = status;
        sink_.publish(ev);
    }

    void emit_trade(const NewOrder& cmd, Price price, OrderId resting_id,
                    ClientId resting_client, Quantity quantity, bool resting_fully_filled) {
        Event ev;
        ev.kind = EventKind::Trade;
        ev.order_id = cmd.id;
        ev.counterparty_id = resting_id;
        ev.client = cmd.client;
        ev.counterparty_client = resting_client;
        ev.side = cmd.side;
        ev.price = price;  // the RESTING order's price
        ev.quantity = quantity;
        ev.resting_fully_filled = resting_fully_filled;
        sink_.publish(ev);
    }

    void emit_canceled(OrderId id, ClientId client, Side s, Price price, Quantity quantity,
                       CancelReason reason) {
        Event ev;
        ev.kind = EventKind::OrderCanceled;
        ev.order_id = id;
        ev.client = client;
        ev.side = s;
        ev.price = price;
        ev.quantity = quantity;
        ev.reason = reason;
        sink_.publish(ev);
    }

    void emit_accepted(const NewOrder& cmd, Price effective_price, Quantity filled,
                       Quantity rested) {
        Event ev;
        ev.kind = EventKind::OrderAccepted;
        ev.order_id = cmd.id;
        ev.client = cmd.client;
        ev.side = cmd.side;
        // The EFFECTIVE price, which for a market order is the synthetic protection limit
        // rather than the zero in the command. Publishing the zero would be publishing a
        // field the participant cannot interpret.
        ev.price = effective_price;
        ev.quantity = filled;
        ev.resting_quantity = rested;
        sink_.publish(ev);
    }

    void emit_amended(const AmendOrder& cmd, Side s, Quantity remaining, Quantity filled,
                      bool priority_retained) {
        Event ev;
        ev.kind = EventKind::OrderAmended;
        ev.order_id = cmd.id;
        ev.client = cmd.client;
        ev.side = s;
        ev.price = cmd.new_price;
        ev.quantity = filled;
        ev.resting_quantity = remaining;
        ev.priority_retained = priority_retained;
        sink_.publish(ev);
    }

    void emit_level_update(Side s, Price price) {
        TickIndex tick = kNoTick;
        const Status status = range_.to_index(price, tick);
        if (!ok(status)) {
            std::printf("FATAL: level update for an invalid price\n");
            std::abort();
        }
        const Level& level = side(s).level_at(tick);
        Event ev;
        ev.kind = EventKind::LevelUpdate;
        ev.side = s;
        ev.price = price;
        ev.resting_quantity = level.total_quantity;  // ABSOLUTE, not a delta. Zero = gone.
        ev.order_count = level.order_count;
        sink_.publish(ev);
    }

    TickRange range_;
    NodePool pool_;
    OrderIndex index_;
    FlatBookSide bids_;
    FlatBookSide asks_;
    EventSink& sink_;
    std::uint32_t max_protection_ticks_;
};

// =============================================================================
// SECTION 9: the reference model, kept and EXTENDED as an ORACLE.
//
// std::map of levels, std::vector of orders per level: step 3's structure, reduced to the
// minimum needed to produce a comparable trade stream and a comparable terminal status. It
// allocates, it chases pointers, and it does not care, because it never runs in production.
// Its only job is to be OBVIOUSLY CORRECT and to disagree loudly when the fast engine is
// wrong.
//
// WHAT CHANGED IN STEP 5, AND WHY THE ORACLE HAD TO GROW WITH THE SEMANTICS
//
// In step 4 the oracle only had to model (Limit, Gtc), because that was the whole language.
// An oracle that still only modelled Gtc would now be worse than useless: the differential
// session would either have to avoid the new commands - testing nothing new - or the model
// would have to be told to "skip" them, which quietly turns every Ioc, Fok, amend and market
// order in the session into an unchecked command while the summary line still says
// "8000 commands compared". A partial oracle is a false negative generator.
//
// So this version models all of it, and it models it INDEPENDENTLY rather than by calling
// into the engine: market-order conversion is re-derived from the model's own book, Fok
// feasibility is a separate summation over the model's own levels, and the amend priority
// rule is re-expressed in terms of vector operations (in-place edit versus erase and
// push_back). Two independent implementations of the same specification is the entire value
// of differential testing; a model that shares code with the thing it is testing shares its
// bugs.
//
// It returns a Status, not a bool, because with three time-in-force values and a rejecting
// amend there are now eight distinct terminal outcomes, and "both sides said no" is no
// longer strong enough - they must say no FOR THE SAME REASON, or the participant-visible
// contract has diverged even though the book has not.
// =============================================================================
namespace oracle {

struct Order {
    OrderId id = kInvalidOrderId;
    ClientId client = kInvalidClientId;
    Quantity remaining = 0;
};

struct TradeRecord {
    OrderId aggressor = kInvalidOrderId;
    OrderId resting = kInvalidOrderId;
    Price price = 0;
    Quantity quantity = 0;
    bool resting_fully_filled = false;
};

class Model {
public:
    Model(const TickRange& range, std::size_t max_orders, std::uint32_t max_protection_ticks)
        : range_(range), max_orders_(max_orders), max_protection_ticks_(max_protection_ticks) {}

    [[nodiscard]] Status new_order(const NewOrder& cmd, std::vector<TradeRecord>& out) {
        // Validation in the SAME order as the engine. The order is observable, so a model
        // that validated in a different order would report spurious mismatches on commands
        // that are bad in two ways at once - and the investigation would waste an hour
        // before concluding the model was wrong.
        if (cmd.quantity == 0) {
            return Status::ZeroQuantity;
        }
        if (cmd.id == kInvalidOrderId) {
            return Status::UnknownOrderId;
        }
        if (cmd.client == kInvalidClientId) {
            return Status::NotOrderOwner;
        }
        if (live_.count(cmd.id) != 0) {
            return Status::DuplicateOrderId;
        }

        Price limit = 0;
        const Status resolved = resolve_limit(cmd, limit);
        if (!ok(resolved)) {
            return resolved;
        }

        TimeInForce tif = cmd.tif;
        if (cmd.type == OrderType::Market && cmd.tif == TimeInForce::Gtc) {
            tif = TimeInForce::Ioc;
        }
        if (tif == TimeInForce::Fok && feasible(cmd.side, limit, cmd.quantity) < cmd.quantity) {
            return Status::FillOrKillInfeasible;
        }

        apply(cmd.id, cmd.client, cmd.side, limit, cmd.quantity, tif, out);
        return Status::Ok;
    }

    [[nodiscard]] Status cancel(OrderId id, ClientId client) {
        const auto it = live_.find(id);
        if (it == live_.end()) {
            return Status::UnknownOrderId;
        }
        if (it->second.client != client) {
            return Status::NotOrderOwner;
        }
        remove(it->second.side, it->second.price, id);
        live_.erase(it);
        return Status::Ok;
    }

    [[nodiscard]] Status amend(const AmendOrder& cmd, std::vector<TradeRecord>& out) {
        const auto it = live_.find(cmd.id);
        if (it == live_.end()) {
            return Status::UnknownOrderId;
        }
        if (it->second.client != cmd.client) {
            return Status::NotOrderOwner;
        }
        if (cmd.new_quantity == 0) {
            return Status::ZeroQuantity;
        }
        TickIndex tick = kNoTick;
        const Status resolved = range_.to_index(cmd.new_price, tick);
        if (!ok(resolved)) {
            return resolved;
        }
        const Side side = it->second.side;
        const Price old_price = it->second.price;
        Quantity old_quantity = 0;
        if (!find_remaining(side, old_price, cmd.id, old_quantity)) {
            // The live_ table and the book must agree. Reported as a distinct impossible
            // status rather than ignored, so that a broken MODEL cannot silently pass.
            return Status::PoolExhausted;
        }
        if (old_price == cmd.new_price && old_quantity == cmd.new_quantity) {
            return Status::AmendIsNoOp;
        }
        if (old_price == cmd.new_price && cmd.new_quantity < old_quantity) {
            // RETAIN PRIORITY: edit the vector element in place. The vector's ORDER is the
            // model's notion of queue priority, so "in place" here means exactly what
            // "reduce without unlinking" means in the fast engine.
            set_remaining(side, old_price, cmd.id, cmd.new_quantity);
            return Status::Ok;
        }
        // LOSE PRIORITY: erase, then re-enter through the same path a new order takes -
        // including the sweep, so that a repricing amend can trade.
        remove(side, old_price, cmd.id);
        live_.erase(cmd.id);
        apply(cmd.id, cmd.client, side, cmd.new_price, cmd.new_quantity, TimeInForce::Gtc, out);
        return Status::Ok;
    }

    [[nodiscard]] std::size_t live_count() const noexcept { return live_.size(); }

    // The model's own queue string, in the same format as the engine's, so that a test can
    // compare PRIORITY and not just totals. This is what proves the amend rule matches in
    // both implementations.
    [[nodiscard]] std::string queue_at(Side s, Price price) const {
        const std::map<Price, std::vector<Order>>& book = (s == Side::Buy) ? bids_ : asks_;
        const auto it = book.find(price);
        if (it == book.end()) {
            return "-";
        }
        std::string result;
        for (const Order& o : it->second) {
            if (!result.empty()) {
                result += " ";
            }
            result += std::to_string(o.id);
            result += "(";
            result += std::to_string(o.remaining);
            result += ")";
        }
        return result.empty() ? "-" : result;
    }

private:
    struct Live {
        ClientId client = kInvalidClientId;
        Side side = Side::Buy;
        Price price = 0;
    };

    [[nodiscard]] std::map<Price, std::vector<Order>>& book_for(Side s) noexcept {
        return s == Side::Buy ? bids_ : asks_;
    }
    [[nodiscard]] const std::map<Price, std::vector<Order>>& book_for(Side s) const noexcept {
        return s == Side::Buy ? bids_ : asks_;
    }

    [[nodiscard]] bool best_of(Side s, Price& out) const {
        const std::map<Price, std::vector<Order>>& book = book_for(s);
        if (book.empty()) {
            return false;
        }
        // Highest bid, lowest ask. Written with explicit iterators so the ordering is
        // visible in the model rather than hidden in a comparator.
        out = (s == Side::Buy) ? std::prev(book.end())->first : book.begin()->first;
        return true;
    }

    // The market-order conversion, re-derived independently. It must be tick arithmetic and
    // not price arithmetic, because the clamp is at the edge of the TICK band; doing it in
    // prices and clamping to max_price() would coincidentally agree here and diverge the
    // moment the band did not start at a tick boundary.
    [[nodiscard]] Status resolve_limit(const NewOrder& cmd, Price& limit) const {
        if (cmd.type == OrderType::Limit) {
            TickIndex tick = kNoTick;
            const Status st = range_.to_index(cmd.limit_price, tick);
            if (!ok(st)) {
                return st;
            }
            limit = cmd.limit_price;
            return Status::Ok;
        }
        Price touch_price = 0;
        if (!best_of(opposite(cmd.side), touch_price)) {
            return Status::NoLiquidityForMarketOrder;
        }
        TickIndex touch = kNoTick;
        if (!ok(range_.to_index(touch_price, touch))) {
            return Status::PriceOutOfBand;  // impossible: everything resting is in band
        }
        const std::uint32_t protection = cmd.protection_ticks < max_protection_ticks_
                                             ? cmd.protection_ticks
                                             : max_protection_ticks_;
        const std::uint32_t last_tick = range_.tick_count() - 1u;
        TickIndex limit_tick = 0;
        if (cmd.side == Side::Buy) {
            const std::uint64_t wide = static_cast<std::uint64_t>(touch) + protection;
            limit_tick = wide > last_tick ? last_tick : static_cast<TickIndex>(wide);
        } else {
            limit_tick = protection >= touch ? 0u : touch - protection;
        }
        limit = range_.to_price(limit_tick);
        return Status::Ok;
    }

    // The Fok feasibility pass, re-derived independently: sum the crossing levels' queues.
    // Note that this version sums ORDER BY ORDER while the engine sums cached LEVEL TOTALS.
    // That difference is deliberate - if the engine's level totals ever drifted from the sum
    // of their orders, the two would disagree here, and the differential session would catch
    // it as a Fok status mismatch even though no trade was wrong.
    [[nodiscard]] Quantity feasible(Side aggressor, Price limit, Quantity needed) const {
        Quantity available = 0;
        const std::map<Price, std::vector<Order>>& other = book_for(opposite(aggressor));
        if (aggressor == Side::Buy) {
            for (const auto& [price, queue] : other) {
                if (!crosses(aggressor, limit, price) || available >= needed) {
                    break;
                }
                for (const Order& o : queue) {
                    available += o.remaining;
                }
            }
        } else {
            for (auto it = other.rbegin(); it != other.rend(); ++it) {
                if (!crosses(aggressor, limit, it->first) || available >= needed) {
                    break;
                }
                for (const Order& o : it->second) {
                    available += o.remaining;
                }
            }
        }
        return available;
    }

    void apply(OrderId id, ClientId client, Side s, Price limit, Quantity quantity,
               TimeInForce tif, std::vector<TradeRecord>& out) {
        std::map<Price, std::vector<Order>>& other = book_for(opposite(s));
        Quantity remaining = quantity;
        while (remaining > 0 && !other.empty()) {
            const auto it = (s == Side::Buy) ? other.begin() : std::prev(other.end());
            const Price price = it->first;
            if (!crosses(s, limit, price)) {
                break;
            }
            std::vector<Order>& queue = it->second;
            Order& head = queue.front();
            const Quantity fill = head.remaining <= remaining ? head.remaining : remaining;
            head.remaining -= fill;
            remaining -= fill;
            TradeRecord record;
            record.aggressor = id;
            record.resting = head.id;
            record.price = price;
            record.quantity = fill;
            record.resting_fully_filled = head.remaining == 0;
            if (record.resting_fully_filled) {
                live_.erase(head.id);
                queue.erase(queue.begin());
            }
            out.push_back(record);
            if (queue.empty()) {
                other.erase(it);
            }
        }
        if (remaining == 0) {
            return;
        }
        if (tif != TimeInForce::Gtc) {
            return;  // Ioc (and market): the remainder simply evaporates
        }
        if (live_.size() >= max_orders_) {
            return;  // the engine's pool is exhausted here and cancels the remainder
        }
        book_for(s)[limit].push_back(Order{id, client, remaining});
        live_[id] = Live{client, s, limit};
    }

    void remove(Side s, Price price, OrderId id) {
        std::map<Price, std::vector<Order>>& book = book_for(s);
        const auto level = book.find(price);
        if (level == book.end()) {
            return;
        }
        std::vector<Order>& queue = level->second;
        for (std::size_t i = 0; i < queue.size(); ++i) {
            if (queue[i].id == id) {
                queue.erase(queue.begin() + static_cast<std::ptrdiff_t>(i));
                break;
            }
        }
        if (queue.empty()) {
            book.erase(level);
        }
    }

    [[nodiscard]] bool find_remaining(Side s, Price price, OrderId id, Quantity& out) const {
        const std::map<Price, std::vector<Order>>& book = book_for(s);
        const auto level = book.find(price);
        if (level == book.end()) {
            return false;
        }
        for (const Order& o : level->second) {
            if (o.id == id) {
                out = o.remaining;
                return true;
            }
        }
        return false;
    }

    void set_remaining(Side s, Price price, OrderId id, Quantity quantity) {
        std::vector<Order>& queue = book_for(s)[price];
        for (Order& o : queue) {
            if (o.id == id) {
                o.remaining = quantity;
                return;
            }
        }
    }

    TickRange range_;
    std::size_t max_orders_;
    std::uint32_t max_protection_ticks_;
    std::map<Price, std::vector<Order>> bids_;
    std::map<Price, std::vector<Order>> asks_;
    std::map<OrderId, Live> live_;
};

}  // namespace oracle

// =============================================================================
// SECTION 10: tests, one function per behaviour.
//
// Steps 1 to 4's cases are all reproduced, because a step that quietly stopped testing an
// earlier guarantee would be exactly how a regression gets in.
// =============================================================================
namespace {

constexpr Price kBase = 10000;
constexpr Price kTick = 5;
constexpr std::uint32_t kTicks = 200;  // 10000 .. 10995

TickRange test_range() { return TickRange(kBase, kTick, kTicks); }

// (Limit, Gtc) by default: every step 1 to 4 call site below therefore means exactly what it
// meant in step 4, which is what makes the subset claim checkable.
[[nodiscard]] NewOrder order(OrderId id, ClientId client, Side s, Price limit, Quantity qty,
                             Timestamp ts) {
    NewOrder cmd;
    cmd.id = id;
    cmd.client = client;
    cmd.side = s;
    cmd.limit_price = limit;
    cmd.quantity = qty;
    cmd.ts = ts;
    return cmd;
}

[[nodiscard]] NewOrder limit_order(OrderId id, ClientId client, Side s, Price limit, Quantity qty,
                                   TimeInForce tif, Timestamp ts) {
    NewOrder cmd = order(id, client, s, limit, qty, ts);
    cmd.tif = tif;
    return cmd;
}

[[nodiscard]] NewOrder market_order(OrderId id, ClientId client, Side s, Quantity qty,
                                    std::uint32_t protection, TimeInForce tif, Timestamp ts) {
    NewOrder cmd;
    cmd.id = id;
    cmd.client = client;
    cmd.side = s;
    cmd.type = OrderType::Market;
    cmd.tif = tif;
    cmd.quantity = qty;
    cmd.protection_ticks = protection;
    cmd.ts = ts;
    return cmd;
}

[[nodiscard]] AmendOrder amend_cmd(OrderId id, ClientId client, Price new_price,
                                   Quantity new_quantity, Timestamp ts) {
    AmendOrder cmd;
    cmd.id = id;
    cmd.client = client;
    cmd.new_price = new_price;
    cmd.new_quantity = new_quantity;
    cmd.ts = ts;
    return cmd;
}

[[nodiscard]] std::string ladder(const MatchingEngine& engine, Side s) {
    std::string out;
    const std::uint32_t count = engine.range().tick_count();
    for (std::uint32_t step = 0; step < count; ++step) {
        const TickIndex tick = (s == Side::Buy) ? (count - 1 - step) : step;
        const Level& level = engine.side(s).level_at(tick);
        if (level.empty()) {
            continue;
        }
        if (!out.empty()) {
            out += " ";
        }
        out += std::to_string(engine.range().to_price(tick));
        out += ":";
        out += std::to_string(level.total_quantity);
        out += "(";
        out += std::to_string(level.order_count);
        out += ")";
    }
    return out;
}

// The exact queue order at a level, head first. This is the only way to prove a statement
// about PRIORITY: totals cannot distinguish "reduced in place" from "removed and re-added",
// and a status code certainly cannot.
[[nodiscard]] std::string queue_at(const MatchingEngine& engine, Side s, Price price) {
    TickIndex tick = kNoTick;
    if (!ok(engine.range().to_index(price, tick))) {
        return "?";
    }
    const Level& level = engine.side(s).level_at(tick);
    std::string out;
    NodeIndex cursor = level.head;
    while (cursor != kNullNode) {
        const OrderNode& node = engine.pool()[cursor];
        if (!out.empty()) {
            out += " ";
        }
        out += std::to_string(node.id);
        out += "(";
        out += std::to_string(node.remaining);
        out += ")";
        cursor = node.next;
    }
    return out.empty() ? "-" : out;
}

void test_tick_range_conversion_and_refusals() {
    harness::section("price to index is arithmetic, and off-grid prices are REFUSED");
    const TickRange range = test_range();
    TickIndex tick = kNoTick;

    CHECK(ok(range.to_index(10000, tick)) && tick == 0);
    CHECK(ok(range.to_index(10005, tick)) && tick == 1);
    CHECK(ok(range.to_index(10500, tick)) && tick == 100);
    CHECK(ok(range.to_index(range.max_price(), tick)) && tick == kTicks - 1);
    CHECK(range.max_price() == 10995);

    bool round_trip_ok = true;
    for (TickIndex i = 0; i < kTicks; ++i) {
        TickIndex back = kNoTick;
        if (!ok(range.to_index(range.to_price(i), back)) || back != i) {
            round_trip_ok = false;
        }
    }
    CHECK(round_trip_ok);

    CHECK(range.to_index(9999, tick) == Status::PriceOutOfBand);
    CHECK(range.to_index(10996, tick) == Status::PriceOutOfBand);
    CHECK(range.to_index(10002, tick) == Status::PriceNotTickAligned);
    CHECK(range.to_index(10001, tick) == Status::PriceNotTickAligned);
    // Band check FIRST: an out-of-band and off-grid price reports out of band every time.
    CHECK(range.to_index(9998, tick) == Status::PriceOutOfBand);
}

void test_node_pool_free_list_and_reuse() {
    harness::section("the node pool: exhaustion, reuse, scrubbing, and free-list integrity");
    NodePool pool(4);
    CHECK(pool.capacity() == 4);
    CHECK(pool.free_count() == 4);
    CHECK(pool.live_count() == 0);
    CHECK(pool.audit());

    const NodeIndex a = pool.allocate();
    const NodeIndex b = pool.allocate();
    const NodeIndex c = pool.allocate();
    const NodeIndex d = pool.allocate();
    CHECK(a == 0 && b == 1 && c == 2 && d == 3);
    CHECK(pool.free_count() == 0);
    CHECK(pool.exhausted());
    CHECK(pool.audit());
    CHECK(pool.allocate() == kNullNode);
    CHECK(pool.live_count() == 4);

    pool[b].id = 42;
    pool[b].remaining = 99;
    pool.release(b);
    CHECK(pool.free_count() == 1);
    CHECK(pool.audit());
    CHECK(pool[b].id == kInvalidOrderId);
    CHECK(pool[b].remaining == 0);
    CHECK(!pool[b].live);

    const NodeIndex reused = pool.allocate();
    CHECK(reused == b);  // last released is first reused: a LIFO free list
    CHECK(pool[reused].live);
    CHECK(pool[reused].id == kInvalidOrderId);
    CHECK(pool.audit());

    pool.release(a);
    pool.release(d);
    pool.release(reused);
    pool.release(c);
    CHECK(pool.free_count() == 4);
    CHECK(pool.live_count() == 0);
    CHECK(pool.audit());
    int handed_out = 0;
    for (int i = 0; i < 4; ++i) {
        if (pool.allocate() != kNullNode) {
            ++handed_out;
        }
    }
    CHECK(handed_out == 4);
    CHECK(pool.allocate() == kNullNode);
    CHECK(pool.audit());
}

void test_order_index_probing_and_backward_shift_deletion() {
    harness::section("open addressing: forced collisions, then deletion from mid-chain");
    OrderIndex index(64);
    CHECK(index.slot_count() >= 128);
    CHECK(index.size() == 0);
    CHECK(index.audit());

    const std::uint32_t target_bucket = index.bucket_of(1);
    std::vector<OrderId> colliding;
    for (OrderId id = 1; id < 2'000'000 && colliding.size() < 4; ++id) {
        if (index.bucket_of(id) == target_bucket) {
            colliding.push_back(id);
        }
    }
    CHECK(colliding.size() == 4);

    for (std::size_t i = 0; i < colliding.size(); ++i) {
        CHECK(index.insert(colliding[i], static_cast<NodeIndex>(i)));
    }
    CHECK(index.size() == 4);
    CHECK(index.audit());
    bool all_found = true;
    for (std::size_t i = 0; i < colliding.size(); ++i) {
        if (index.find(colliding[i]) != static_cast<NodeIndex>(i)) {
            all_found = false;
        }
    }
    CHECK(all_found);

    CHECK(index.erase(colliding[0]));
    CHECK(index.size() == 3);
    CHECK(index.audit());
    CHECK(index.find(colliding[0]) == kNullNode);
    CHECK(index.find(colliding[1]) == 1);
    CHECK(index.find(colliding[2]) == 2);
    CHECK(index.find(colliding[3]) == 3);

    CHECK(index.erase(colliding[2]));
    CHECK(index.find(colliding[1]) == 1);
    CHECK(index.find(colliding[3]) == 3);
    CHECK(index.audit());
    CHECK(index.insert(colliding[2], 22));
    CHECK(index.find(colliding[2]) == 22);
    CHECK(index.audit());

    CHECK(!index.erase(999999));
    CHECK(!index.insert(colliding[1], 7));

    int audit_failures = 0;
    for (OrderId id = 100; id < 4000; ++id) {
        if (!index.insert(id, static_cast<NodeIndex>(id % 50))) {
            for (OrderId victim = 100; victim < id; victim += 2) {
                (void)index.erase(victim);
            }
        }
        if (!index.audit()) {
            ++audit_failures;
        }
    }
    CHECK(audit_failures == 0);
    CHECK(index.audit());
}

void test_level_bitmap_navigation() {
    harness::section("the two-level bitmap: navigation across word and summary boundaries");
    LevelBitmap bitmap(kTicks);
    CHECK(!bitmap.any());
    CHECK(bitmap.lowest_at_or_above(0) == kNoTick);
    CHECK(bitmap.highest_at_or_below(kTicks - 1) == kNoTick);
    CHECK(bitmap.audit());

    bitmap.set(0);
    bitmap.set(63);
    bitmap.set(64);
    bitmap.set(130);
    bitmap.set(199);
    CHECK(bitmap.any());
    CHECK(bitmap.test(0) && bitmap.test(63) && bitmap.test(64) && bitmap.test(130));
    CHECK(!bitmap.test(1) && !bitmap.test(62) && !bitmap.test(65));
    CHECK(bitmap.audit());

    CHECK(bitmap.lowest_at_or_above(0) == 0);
    CHECK(bitmap.lowest_at_or_above(1) == 63);
    CHECK(bitmap.lowest_at_or_above(63) == 63);
    CHECK(bitmap.lowest_at_or_above(64) == 64);
    CHECK(bitmap.lowest_at_or_above(65) == 130);
    CHECK(bitmap.lowest_at_or_above(131) == 199);
    CHECK(bitmap.lowest_at_or_above(199) == 199);
    CHECK(bitmap.lowest_at_or_above(kTicks) == kNoTick);

    CHECK(bitmap.highest_at_or_below(kTicks - 1) == 199);
    CHECK(bitmap.highest_at_or_below(198) == 130);
    CHECK(bitmap.highest_at_or_below(130) == 130);
    CHECK(bitmap.highest_at_or_below(129) == 64);
    CHECK(bitmap.highest_at_or_below(64) == 64);
    CHECK(bitmap.highest_at_or_below(63) == 63);
    CHECK(bitmap.highest_at_or_below(62) == 0);
    CHECK(bitmap.highest_at_or_below(0) == 0);

    bitmap.clear(63);
    CHECK(bitmap.lowest_at_or_above(1) == 64);
    CHECK(bitmap.highest_at_or_below(63) == 0);
    CHECK(bitmap.audit());
    bitmap.clear(0);
    CHECK(bitmap.lowest_at_or_above(0) == 64);
    CHECK(bitmap.audit());
    bitmap.clear(64);
    bitmap.clear(130);
    bitmap.clear(199);
    CHECK(!bitmap.any());
    CHECK(bitmap.lowest_at_or_above(0) == kNoTick);
    CHECK(bitmap.highest_at_or_below(kTicks - 1) == kNoTick);
    CHECK(bitmap.audit());

    for (TickIndex i = 0; i < kTicks; ++i) {
        bitmap.set(i);
    }
    bool forward_ok = true;
    bool backward_ok = true;
    for (TickIndex i = 0; i < kTicks; ++i) {
        if (bitmap.lowest_at_or_above(i) != i) {
            forward_ok = false;
        }
        if (bitmap.highest_at_or_below(i) != i) {
            backward_ok = false;
        }
    }
    CHECK(forward_ok);
    CHECK(backward_ok);
    CHECK(bitmap.audit());
    for (TickIndex i = 0; i + 1 < kTicks; ++i) {
        bitmap.clear(i);
    }
    CHECK(bitmap.lowest_at_or_above(0) == kTicks - 1);
    CHECK(bitmap.highest_at_or_below(kTicks - 1) == kTicks - 1);
    CHECK(bitmap.audit());
}

void test_intrusive_queue_keeps_fifo_order_through_churn() {
    harness::section("the intrusive list: FIFO order survives cancels from every position");
    RecordingSink sink;
    MatchingEngine engine(test_range(), 16, sink);
    for (OrderId id = 1; id <= 5; ++id) {
        CHECK(ok(engine.on_new_order(
            order(id, 100, Side::Buy, 10000, 10 * id, 1000 + static_cast<Timestamp>(id)))));
    }
    CHECK(queue_at(engine, Side::Buy, 10000) == "1(10) 2(20) 3(30) 4(40) 5(50)");
    CHECK(engine.audit());

    CHECK(ok(engine.on_cancel(3, 100)));
    CHECK(queue_at(engine, Side::Buy, 10000) == "1(10) 2(20) 4(40) 5(50)");
    CHECK(engine.audit());
    CHECK(ok(engine.on_cancel(1, 100)));  // the HEAD
    CHECK(queue_at(engine, Side::Buy, 10000) == "2(20) 4(40) 5(50)");
    CHECK(engine.audit());
    CHECK(ok(engine.on_cancel(5, 100)));  // the TAIL
    CHECK(queue_at(engine, Side::Buy, 10000) == "2(20) 4(40)");
    CHECK(engine.audit());

    // A new order after that churn joins at the tail, on a RECYCLED node.
    CHECK(ok(engine.on_new_order(order(6, 100, Side::Buy, 10000, 60, 2000))));
    CHECK(queue_at(engine, Side::Buy, 10000) == "2(20) 4(40) 6(60)");
    CHECK(engine.audit());

    CHECK(ok(engine.on_cancel(2, 100)));
    CHECK(ok(engine.on_cancel(4, 100)));
    CHECK(ok(engine.on_cancel(6, 100)));
    CHECK(engine.side(Side::Buy).empty());
    CHECK(engine.side(Side::Buy).best_tick() == kNoTick);
    CHECK(engine.live_orders() == 0);
    CHECK(engine.pool().live_count() == 0);
    CHECK(engine.audit());
    CHECK(ok(engine.on_new_order(order(7, 100, Side::Buy, 10000, 7, 3000))));
    CHECK(queue_at(engine, Side::Buy, 10000) == "7(7)");
    CHECK(engine.side(Side::Buy).level_at(0).total_quantity == 7);
    CHECK(engine.side(Side::Buy).level_at(0).order_count == 1);
    CHECK(engine.audit());
}

void test_cached_best_tick_tracks_the_touch() {
    harness::section("the cached best tick: maintained on insert, repaired from the bitmap");
    RecordingSink sink;
    MatchingEngine engine(test_range(), 32, sink);
    Price price = 0;

    CHECK(!engine.best_bid(price));
    CHECK(engine.side(Side::Buy).best_tick() == kNoTick);

    CHECK(ok(engine.on_new_order(order(1, 100, Side::Buy, 10050, 10, 1000))));
    CHECK(engine.best_bid(price) && price == 10050);
    CHECK(ok(engine.on_new_order(order(2, 100, Side::Buy, 10000, 10, 1001))));
    CHECK(engine.best_bid(price) && price == 10050);
    CHECK(ok(engine.on_new_order(order(3, 100, Side::Buy, 10100, 10, 1002))));
    CHECK(engine.best_bid(price) && price == 10100);
    CHECK(ladder(engine, Side::Buy) == "10100:10(1) 10050:10(1) 10000:10(1)");
    CHECK(engine.audit());

    CHECK(ok(engine.on_cancel(3, 100)));
    CHECK(engine.best_bid(price) && price == 10050);
    CHECK(engine.audit());
    CHECK(ok(engine.on_cancel(1, 100)));
    CHECK(engine.best_bid(price) && price == 10000);
    CHECK(engine.audit());
    CHECK(ok(engine.on_cancel(2, 100)));
    CHECK(!engine.best_bid(price));
    CHECK(engine.side(Side::Buy).best_tick() == kNoTick);
    CHECK(engine.audit());

    CHECK(ok(engine.on_new_order(order(4, 200, Side::Sell, 10500, 10, 2000))));
    CHECK(ok(engine.on_new_order(order(5, 200, Side::Sell, 10400, 10, 2001))));
    CHECK(ok(engine.on_new_order(order(6, 200, Side::Sell, 10600, 10, 2002))));
    CHECK(engine.best_ask(price) && price == 10400);  // LOWEST is best for an ask
    CHECK(ladder(engine, Side::Sell) == "10400:10(1) 10500:10(1) 10600:10(1)");
    CHECK(ok(engine.on_cancel(5, 200)));
    CHECK(engine.best_ask(price) && price == 10500);
    CHECK(engine.audit());
}

void test_sweep_semantics_are_unchanged_from_step_three() {
    harness::section("the same sweep behaviour as steps 3 and 4, on the new structures");
    RecordingSink sink;
    MatchingEngine engine(test_range(), 32, sink);
    CHECK(ok(engine.on_new_order(order(1, 100, Side::Sell, 10000, 10, 1000))));
    CHECK(ok(engine.on_new_order(order(2, 101, Side::Sell, 10005, 10, 1001))));
    CHECK(ok(engine.on_new_order(order(3, 102, Side::Sell, 10010, 10, 1002))));
    sink.clear();

    CHECK(ok(engine.on_new_order(order(9, 200, Side::Buy, 10010, 25, 1003))));
    CHECK(sink.count(EventKind::Trade) == 3);
    CHECK(sink.nth(EventKind::Trade, 0)->price == 10000);
    CHECK(sink.nth(EventKind::Trade, 1)->price == 10005);
    CHECK(sink.nth(EventKind::Trade, 2)->price == 10010);
    CHECK(sink.nth(EventKind::Trade, 2)->quantity == 5);
    CHECK(sink.count(EventKind::LevelUpdate) == 3);
    CHECK(sink.nth(EventKind::LevelUpdate, 0)->resting_quantity == 0);
    CHECK(sink.nth(EventKind::LevelUpdate, 2)->resting_quantity == 5);
    CHECK(ladder(engine, Side::Sell) == "10010:5(1)");
    CHECK(sink.nth(EventKind::OrderAccepted, 0)->quantity == 25);
    CHECK(sink.nth(EventKind::OrderAccepted, 0)->resting_quantity == 0);
    CHECK(engine.pool().live_count() == 1);
    CHECK(engine.index().size() == 1);
    CHECK(engine.audit());

    sink.clear();
    CHECK(ok(engine.on_new_order(order(10, 300, Side::Buy, 10005, 40, 1004))));
    CHECK(sink.count(EventKind::Trade) == 0);  // 10005 does not cross the 10010 ask
    CHECK(ladder(engine, Side::Buy) == "10005:40(1)");
    Price bid = 0;
    Price ask = 0;
    CHECK(engine.best_bid(bid) && engine.best_ask(ask) && bid < ask);
    CHECK(engine.audit());
}

void test_pool_exhaustion_is_reported_not_allocated_around() {
    harness::section("an exhausted pool cancels the remainder: bounded state, no malloc");
    RecordingSink sink;
    MatchingEngine engine(test_range(), 2, sink);
    CHECK(ok(engine.on_new_order(order(1, 100, Side::Buy, 10000, 10, 1000))));
    CHECK(ok(engine.on_new_order(order(2, 100, Side::Buy, 10005, 10, 1001))));
    CHECK(engine.pool().exhausted());
    sink.clear();

    CHECK(ok(engine.on_new_order(order(3, 100, Side::Buy, 10010, 10, 1002))));
    CHECK(sink.count(EventKind::OrderCanceled) == 1);
    CHECK(sink.nth(EventKind::OrderCanceled, 0)->reason == CancelReason::EngineCapacity);
    CHECK(sink.nth(EventKind::OrderCanceled, 0)->quantity == 10);
    CHECK(sink.nth(EventKind::OrderAccepted, 0)->quantity == 0);
    CHECK(sink.nth(EventKind::OrderAccepted, 0)->resting_quantity == 0);
    CHECK(engine.index().find(3) == kNullNode);
    CHECK(engine.index().size() == 2);
    CHECK(engine.audit());

    sink.clear();
    CHECK(ok(engine.on_new_order(order(4, 200, Side::Sell, 10005, 30, 1003))));
    CHECK(sink.count(EventKind::Trade) == 1);
    CHECK(sink.nth(EventKind::OrderAccepted, 0)->quantity == 10);
    CHECK(sink.nth(EventKind::OrderAccepted, 0)->resting_quantity == 20);
    CHECK(engine.index().find(4) != kNullNode);
    CHECK(engine.audit());
}

void test_off_grid_and_out_of_band_orders_are_refused() {
    harness::section("engine-level refusal of prices the structure cannot represent");
    RecordingSink sink;
    MatchingEngine engine(test_range(), 8, sink);
    CHECK(engine.on_new_order(order(1, 100, Side::Buy, 10002, 10, 1000)) ==
          Status::PriceNotTickAligned);
    CHECK(engine.on_new_order(order(2, 100, Side::Buy, 9995, 10, 1001)) == Status::PriceOutOfBand);
    CHECK(engine.on_new_order(order(3, 100, Side::Sell, 11000, 10, 1002)) ==
          Status::PriceOutOfBand);
    CHECK(sink.count(EventKind::OrderRejected) == 3);
    CHECK(sink.count(EventKind::LevelUpdate) == 0);
    CHECK(engine.live_orders() == 0);
    CHECK(engine.pool().live_count() == 0);
    CHECK(engine.index().size() == 0);
    CHECK(engine.audit());
    // Not bureaucracy: this refusal is the CONTRACT that makes the flat array legal.
}

// -----------------------------------------------------------------------------
// NEW BEHAVIOUR IN STEP 5, from the bottom up: navigation, then the read-only pass,
// then the three lifecycle features.
// -----------------------------------------------------------------------------

void test_next_worse_tick_navigation() {
    harness::section("worse-tick navigation: the read-only walk the feasibility pass needs");
    RecordingSink sink;
    MatchingEngine engine(test_range(), 16, sink);

    // Asks: 10200 (tick 40), 10300 (tick 60), 10500 (tick 100). Best is the LOWEST.
    CHECK(ok(engine.on_new_order(order(1, 100, Side::Sell, 10200, 10, 1000))));
    CHECK(ok(engine.on_new_order(order(2, 100, Side::Sell, 10300, 10, 1001))));
    CHECK(ok(engine.on_new_order(order(3, 100, Side::Sell, 10500, 10, 1002))));
    const FlatBookSide& asks = engine.side(Side::Sell);
    CHECK(asks.best_tick() == 40);
    CHECK(asks.next_worse_tick(40) == 60);
    CHECK(asks.next_worse_tick(60) == 100);
    CHECK(asks.next_worse_tick(100) == kNoTick);
    CHECK(asks.next_worse_tick(kNoTick) == kNoTick);

    // Bids: 10150 (tick 30), 10100 (20), 10000 (tick 0). Best is the HIGHEST, so "worse"
    // goes DOWN, and the walk must terminate at tick 0 rather than wrapping to 0xFFFFFFFF -
    // which the bitmap would clamp back to the TOP of the band, turning the walk into an
    // infinite loop that double-counts the best level. Tick 0 is in the ladder on purpose;
    // a bid ladder that stopped at tick 1 would never reach the guard.
    //
    // All three bids are below the 10200 ask touch, so none of them trades. That is checked
    // rather than assumed: if one of them had crossed, the ladder this test navigates would
    // not be the ladder it claims to navigate.
    CHECK(ok(engine.on_new_order(order(4, 100, Side::Buy, 10150, 10, 1003))));
    CHECK(ok(engine.on_new_order(order(5, 100, Side::Buy, 10100, 10, 1004))));
    CHECK(ok(engine.on_new_order(order(6, 100, Side::Buy, 10000, 10, 1005))));
    CHECK(sink.count(EventKind::Trade) == 0);
    const FlatBookSide& bids = engine.side(Side::Buy);
    CHECK(bids.best_tick() == 30);
    CHECK(bids.next_worse_tick(30) == 20);
    CHECK(bids.next_worse_tick(20) == 0);
    CHECK(bids.next_worse_tick(0) == kNoTick);
    CHECK(bids.next_worse_tick(kNoTick) == kNoTick);
    CHECK(asks.best_tick() == 40);  // untouched
    CHECK(engine.audit());
}

void test_feasible_quantity_is_read_only_and_exact() {
    harness::section("feasible_quantity: exact, limit-aware, early-exiting, and MUTATES NOTHING");
    RecordingSink sink;
    MatchingEngine engine(test_range(), 16, sink);
    CHECK(ok(engine.on_new_order(order(1, 100, Side::Sell, 10100, 10, 1000))));
    CHECK(ok(engine.on_new_order(order(2, 100, Side::Sell, 10105, 20, 1001))));
    CHECK(ok(engine.on_new_order(order(3, 100, Side::Sell, 10200, 5, 1002))));

    const std::string asks_before = ladder(engine, Side::Sell);
    const std::string bids_before = ladder(engine, Side::Buy);
    const std::uint32_t live_before = engine.pool().live_count();
    const std::uint32_t index_before = engine.index().size();
    const std::size_t events_before = sink.events.size();

    // The limit price BOUNDS the answer: only crossing levels count.
    CHECK(engine.feasible_quantity(Side::Buy, 10100, 100) == 10);
    CHECK(engine.feasible_quantity(Side::Buy, 10105, 100) == 30);
    CHECK(engine.feasible_quantity(Side::Buy, 10200, 100) == 35);
    CHECK(engine.feasible_quantity(Side::Buy, 10995, 100) == 35);
    // Below the touch: nothing crosses, so the answer is zero rather than "the whole book".
    CHECK(engine.feasible_quantity(Side::Buy, 10095, 100) == 0);
    // EARLY EXIT: asking for 12 stops as soon as the running total covers it, so the third
    // level's 5 lots are never even loaded. The answer is 30, not 35, and that is the proof
    // that the walk stopped rather than the proof of a bug.
    CHECK(engine.feasible_quantity(Side::Buy, 10995, 12) == 30);
    CHECK(engine.feasible_quantity(Side::Buy, 10995, 10) == 10);
    // The bid side is empty, so a seller can feasibly do nothing at all.
    CHECK(engine.feasible_quantity(Side::Sell, 10000, 1) == 0);

    // THE WHOLE POINT: nine calls later, nothing moved and nothing was published.
    CHECK(ladder(engine, Side::Sell) == asks_before);
    CHECK(ladder(engine, Side::Buy) == bids_before);
    CHECK(engine.pool().live_count() == live_before);
    CHECK(engine.index().size() == index_before);
    CHECK(sink.events.size() == events_before);
    CHECK(engine.audit());
}

void test_gtc_limit_behaviour_is_bit_for_bit_step_four() {
    harness::section("(Limit, Gtc) is byte-identical to step 4: the subset claim, asserted");
    // Two engines, the same command sequence, one written the step 4 way (defaults) and one
    // with the time in force spelled out. If the defaults had drifted, or if the new code
    // paths leaked into the Gtc path, these traces would differ.
    RecordingSink implicit_sink;
    RecordingSink explicit_sink;
    MatchingEngine implicit_engine(test_range(), 32, implicit_sink);
    MatchingEngine explicit_engine(test_range(), 32, explicit_sink);

    CHECK(ok(implicit_engine.on_new_order(order(1, 100, Side::Sell, 10000, 10, 1000))));
    CHECK(ok(implicit_engine.on_new_order(order(2, 101, Side::Sell, 10005, 10, 1001))));
    CHECK(ok(implicit_engine.on_new_order(order(3, 102, Side::Sell, 10010, 10, 1002))));
    CHECK(ok(implicit_engine.on_new_order(order(9, 200, Side::Buy, 10010, 25, 1003))));
    CHECK(ok(implicit_engine.on_cancel(3, 102)));

    CHECK(ok(explicit_engine.on_new_order(
        limit_order(1, 100, Side::Sell, 10000, 10, TimeInForce::Gtc, 1000))));
    CHECK(ok(explicit_engine.on_new_order(
        limit_order(2, 101, Side::Sell, 10005, 10, TimeInForce::Gtc, 1001))));
    CHECK(ok(explicit_engine.on_new_order(
        limit_order(3, 102, Side::Sell, 10010, 10, TimeInForce::Gtc, 1002))));
    CHECK(ok(explicit_engine.on_new_order(
        limit_order(9, 200, Side::Buy, 10010, 25, TimeInForce::Gtc, 1003))));
    CHECK(ok(explicit_engine.on_cancel(3, 102)));

    CHECK(implicit_sink.trace() == explicit_sink.trace());
    CHECK(!implicit_sink.trace().empty());  // non-vacuity: the traces are not both empty
    CHECK(implicit_sink.events.size() == 15);
    // And the exact step 4 framing, spelled out once, so that a future change to any
    // publication site has to come and edit this line deliberately.
    CHECK(implicit_sink.trace() ==
          "LevelUpdate(Sell:10000=10) OrderAccepted(f0/r10) "
          "LevelUpdate(Sell:10005=10) OrderAccepted(f0/r10) "
          "LevelUpdate(Sell:10010=10) OrderAccepted(f0/r10) "
          "Trade(10000x10) LevelUpdate(Sell:10000=0) "
          "Trade(10005x10) LevelUpdate(Sell:10005=0) "
          "Trade(10010x5) LevelUpdate(Sell:10010=5) OrderAccepted(f25/r0) "
          "OrderCanceled(UserRequest:5) LevelUpdate(Sell:10010=0)");
    CHECK(implicit_engine.audit() && explicit_engine.audit());
}

void test_ioc_cancels_the_remainder() {
    harness::section("Ioc: act, then discard the leftover - and the id is never consumed");
    RecordingSink sink;
    MatchingEngine engine(test_range(), 16, sink);
    CHECK(ok(engine.on_new_order(order(1, 100, Side::Sell, 10100, 10, 1000))));
    CHECK(ok(engine.on_new_order(order(2, 101, Side::Sell, 10105, 10, 1001))));
    sink.clear();

    // 25 wanted, 20 available at or below the limit: the fills are KEPT and the 5 evaporate.
    CHECK(ok(engine.on_new_order(limit_order(3, 200, Side::Buy, 10105, 25, TimeInForce::Ioc,
                                             1002))));
    CHECK(sink.trace() ==
          "Trade(10100x10) LevelUpdate(Sell:10100=0) "
          "Trade(10105x10) LevelUpdate(Sell:10105=0) "
          "OrderCanceled(IocRemainder:5) OrderAccepted(f20/r0)");
    // The cancel reason is IocRemainder and not UserRequest: the participant did not ask for
    // a cancel, the time in force did, and their order-state machine must be able to tell.
    CHECK(sink.nth(EventKind::OrderCanceled, 0)->reason == CancelReason::IocRemainder);
    CHECK(sink.nth(EventKind::OrderAccepted, 0)->quantity == 20);
    CHECK(sink.nth(EventKind::OrderAccepted, 0)->resting_quantity == 0);
    // Nothing rested, so nothing is in the index and nothing is in the pool.
    CHECK(engine.index().find(3) == kNullNode);
    CHECK(engine.live_orders() == 0);
    CHECK(engine.pool().live_count() == 0);
    CHECK(engine.audit());

    // An Ioc that crosses NOTHING is still accepted and then cancelled in full, and it
    // publishes NO LevelUpdate at all - it touched no level, so telling the market anything
    // would be telling it something false.
    sink.clear();
    CHECK(ok(engine.on_new_order(limit_order(4, 200, Side::Buy, 10000, 7, TimeInForce::Ioc,
                                             1003))));
    CHECK(sink.trace() == "OrderCanceled(IocRemainder:7) OrderAccepted(f0/r0)");
    CHECK(sink.count(EventKind::LevelUpdate) == 0);
    CHECK(engine.live_orders() == 0);

    // ID REUSE. Order id 3 was used by an Ioc that no longer exists anywhere, so it is
    // available again. This is a consequence of "duplicate detection covers LIVE ids", and
    // it is asserted rather than assumed because it is exactly the kind of property a
    // participant's sequence-number scheme depends on.
    CHECK(ok(engine.on_new_order(limit_order(3, 200, Side::Buy, 10000, 4, TimeInForce::Gtc,
                                             1004))));
    CHECK(queue_at(engine, Side::Buy, 10000) == "3(4)");
    CHECK(engine.audit());
}

void test_fok_all_or_nothing_and_the_no_mutation_property() {
    harness::section("Fok: check then act, and a reject that provably mutated NOTHING");
    RecordingSink sink;
    MatchingEngine engine(test_range(), 16, sink);
    CHECK(ok(engine.on_new_order(order(1, 100, Side::Sell, 10100, 10, 1000))));
    CHECK(ok(engine.on_new_order(order(2, 101, Side::Sell, 10105, 10, 1001))));
    sink.clear();

    // Snapshot every piece of observable state before the infeasible Fok.
    const std::string bids_before = ladder(engine, Side::Buy);
    const std::string asks_before = ladder(engine, Side::Sell);
    const std::string queue_before = queue_at(engine, Side::Sell, 10100);
    const std::uint32_t live_before = engine.pool().live_count();
    const std::uint32_t index_before = engine.index().size();

    CHECK(engine.on_new_order(limit_order(99, 200, Side::Buy, 10105, 25, TimeInForce::Fok,
                                          1002)) == Status::FillOrKillInfeasible);
    // THE NO-MUTATION PROPERTY, asserted six ways. A status code alone would not distinguish
    // "rejected before touching anything" from "traded, then rolled back badly"; these do.
    CHECK(sink.events.size() == 1);
    CHECK(sink.trace() == "OrderRejected(FillOrKillInfeasible)");
    CHECK(sink.count(EventKind::Trade) == 0);
    CHECK(sink.count(EventKind::LevelUpdate) == 0);  // the market saw NO flicker
    CHECK(ladder(engine, Side::Sell) == asks_before);
    CHECK(ladder(engine, Side::Buy) == bids_before);
    CHECK(queue_at(engine, Side::Sell, 10100) == queue_before);  // priority order intact too
    CHECK(engine.pool().live_count() == live_before);
    CHECK(engine.index().size() == index_before);
    CHECK(engine.audit());

    // THE ID WAS NOT CONSUMED. A rejected Fok is as if the command never happened, so the
    // participant may reuse the id immediately - and a venue that consumed it would force
    // every client to burn an id on every rejected Fok and then explain the gaps.
    CHECK(ok(engine.on_new_order(limit_order(99, 200, Side::Buy, 10000, 4, TimeInForce::Gtc,
                                             1003))));
    CHECK(queue_at(engine, Side::Buy, 10000) == "99(4)");
    CHECK(engine.index().find(99) != kNullNode);

    // A Fok for exactly the available quantity fills completely, and publishes NO
    // OrderCanceled: a Fok has no remainder by construction.
    sink.clear();
    CHECK(ok(engine.on_new_order(limit_order(100, 200, Side::Buy, 10105, 20, TimeInForce::Fok,
                                             1004))));
    CHECK(sink.trace() ==
          "Trade(10100x10) LevelUpdate(Sell:10100=0) "
          "Trade(10105x10) LevelUpdate(Sell:10105=0) OrderAccepted(f20/r0)");
    CHECK(sink.count(EventKind::OrderCanceled) == 0);
    CHECK(engine.side(Side::Sell).empty());
    CHECK(engine.audit());

    // The LIMIT PRICE bounds feasibility, not just the sweep: 10 lots are reachable at
    // 10100 and 20 at 10105, so a Fok for 15 at 10100 is infeasible even though the book
    // holds 20 lots in total.
    CHECK(ok(engine.on_new_order(order(5, 100, Side::Sell, 10100, 10, 1005))));
    CHECK(ok(engine.on_new_order(order(6, 101, Side::Sell, 10105, 10, 1006))));
    sink.clear();
    CHECK(engine.on_new_order(limit_order(101, 200, Side::Buy, 10100, 15, TimeInForce::Fok,
                                          1007)) == Status::FillOrKillInfeasible);
    CHECK(sink.events.size() == 1);
    CHECK(ok(engine.on_new_order(limit_order(102, 200, Side::Buy, 10100, 10, TimeInForce::Fok,
                                             1008))));
    CHECK(engine.side(Side::Sell).level_at(20).empty());
    CHECK(engine.audit());

    // A Fok that crosses nothing at all is infeasible, not "filled zero".
    sink.clear();
    CHECK(engine.on_new_order(limit_order(103, 200, Side::Buy, 10050, 1, TimeInForce::Fok,
                                          1009)) == Status::FillOrKillInfeasible);
    CHECK(sink.events.size() == 1);
    CHECK(engine.audit());
}

void test_amend_decrease_retains_priority() {
    harness::section("amend: a same-price DECREASE keeps queue position (reduce in place)");
    RecordingSink sink;
    MatchingEngine engine(test_range(), 16, sink);
    CHECK(ok(engine.on_new_order(order(1, 100, Side::Buy, 10000, 10, 1000))));
    CHECK(ok(engine.on_new_order(order(2, 100, Side::Buy, 10000, 20, 1001))));
    CHECK(ok(engine.on_new_order(order(3, 100, Side::Buy, 10000, 30, 1002))));
    CHECK(queue_at(engine, Side::Buy, 10000) == "1(10) 2(20) 3(30)");

    const NodeIndex node_before = engine.index().find(2);
    const Timestamp entry_before = engine.pool()[node_before].entry_ts;
    CHECK(entry_before == 1001);
    sink.clear();

    CHECK(ok(engine.on_amend(amend_cmd(2, 100, 10000, 5, 5000))));
    // THE PROOF OF PRIORITY RETENTION: the queue string is unchanged except for order 2's
    // quantity. Order 3 is still behind it. A cancel-plus-new implementation would produce
    // "1(10) 3(30) 2(5)" here, and nothing else in the observable state would differ - which
    // is exactly why this assertion, and not a status code, is the test.
    CHECK(queue_at(engine, Side::Buy, 10000) == "1(10) 2(5) 3(30)");
    CHECK(sink.trace() == "LevelUpdate(Buy:10000=45) OrderAmended(keep:r5)");
    CHECK(sink.nth(EventKind::OrderAmended, 0)->priority_retained);
    CHECK(sink.nth(EventKind::OrderAmended, 0)->resting_quantity == 5);
    CHECK(sink.nth(EventKind::OrderAmended, 0)->quantity == 0);  // an in-place reduce cannot fill
    // Same NODE, and the same entry timestamp: the order was never removed, so it never lost
    // its arrival time either. If entry_ts had been rewritten, any later analysis or
    // tie-break built on it would silently disagree with the queue.
    CHECK(engine.index().find(2) == node_before);
    CHECK(engine.pool()[node_before].entry_ts == entry_before);
    CHECK(engine.side(Side::Buy).level_at(0).total_quantity == 45);
    CHECK(engine.side(Side::Buy).level_at(0).order_count == 3);
    CHECK(engine.pool().live_count() == 3);
    CHECK(engine.index().size() == 3);
    CHECK(engine.audit());

    // The HEAD of the queue can be reduced too, and stays the head.
    sink.clear();
    CHECK(ok(engine.on_amend(amend_cmd(1, 100, 10000, 3, 5001))));
    CHECK(queue_at(engine, Side::Buy, 10000) == "1(3) 2(5) 3(30)");
    CHECK(sink.trace() == "LevelUpdate(Buy:10000=38) OrderAmended(keep:r3)");
    CHECK(engine.audit());
}

void test_amend_increase_and_reprice_lose_priority() {
    harness::section("amend: an INCREASE or a REPRICE goes to the back of the queue");
    RecordingSink sink;
    MatchingEngine engine(test_range(), 16, sink);
    CHECK(ok(engine.on_new_order(order(1, 100, Side::Buy, 10000, 10, 1000))));
    CHECK(ok(engine.on_new_order(order(2, 100, Side::Buy, 10000, 20, 1001))));
    CHECK(ok(engine.on_new_order(order(3, 100, Side::Buy, 10000, 30, 1002))));
    sink.clear();

    // INCREASE at the same price: order 1 was first and is now last.
    CHECK(ok(engine.on_amend(amend_cmd(1, 100, 10000, 50, 5000))));
    CHECK(queue_at(engine, Side::Buy, 10000) == "2(20) 3(30) 1(50)");
    // TWO LevelUpdates for the SAME level in one command, and that is deliberate rather
    // than a coalescing bug. The intermediate state is real - the order genuinely left the
    // queue and re-joined at the back - and both updates are ABSOLUTE snapshots, so a
    // consumer that applies both ends in the right place and a consumer that only ever
    // keeps the last one also ends in the right place. A venue optimising bandwidth could
    // suppress the first; it must not suppress the OrderCanceled, because an order-by-order
    // consumer has to delete the old node before the new one appears or it double-counts.
    CHECK(sink.trace() ==
          "OrderCanceled(AmendReplace:10) LevelUpdate(Buy:10000=50) "
          "LevelUpdate(Buy:10000=100) OrderAmended(lose:r50)");
    CHECK(!sink.nth(EventKind::OrderAmended, 0)->priority_retained);
    CHECK(sink.nth(EventKind::OrderCanceled, 0)->reason == CancelReason::AmendReplace);
    CHECK(engine.pool().live_count() == 3);
    CHECK(engine.index().size() == 3);
    CHECK(engine.audit());

    // REPRICE: order 3 joins a different queue, at the back of it, with a new arrival time.
    sink.clear();
    CHECK(ok(engine.on_amend(amend_cmd(3, 100, 10005, 30, 5001))));
    CHECK(queue_at(engine, Side::Buy, 10000) == "2(20) 1(50)");
    CHECK(queue_at(engine, Side::Buy, 10005) == "3(30)");
    CHECK(sink.trace() ==
          "OrderCanceled(AmendReplace:30) LevelUpdate(Buy:10000=70) "
          "LevelUpdate(Buy:10005=30) OrderAmended(lose:r30)");
    CHECK(engine.pool()[engine.index().find(3)].entry_ts == 5001);
    CHECK(engine.audit());

    // A DECREASE is only free at the SAME price. Decreasing while repricing still loses
    // priority, because the order is joining a queue it has no history in - the decrease is
    // irrelevant to that. Order 1 goes behind order 3 at 10005.
    sink.clear();
    CHECK(ok(engine.on_amend(amend_cmd(1, 100, 10005, 5, 5002))));
    CHECK(queue_at(engine, Side::Buy, 10005) == "3(30) 1(5)");
    CHECK(!sink.nth(EventKind::OrderAmended, 0)->priority_retained);
    CHECK(engine.audit());
}

void test_amend_across_the_spread_trades() {
    harness::section("amend: a repricing amend must be able to TRADE, or the book ends crossed");
    RecordingSink sink;
    MatchingEngine engine(test_range(), 16, sink);
    CHECK(ok(engine.on_new_order(order(1, 100, Side::Buy, 10000, 10, 1000))));
    CHECK(ok(engine.on_new_order(order(2, 200, Side::Sell, 10100, 10, 1001))));
    CHECK(ok(engine.on_new_order(order(3, 201, Side::Sell, 10105, 5, 1002))));
    sink.clear();

    // Amend the bid up THROUGH the spread. If the implementation just moved the node to the
    // new level, the book would be crossed at 10100/10105 - internally inconsistent, and
    // caught by audit(). Re-entering through the new-order path makes it trade instead.
    CHECK(ok(engine.on_amend(amend_cmd(1, 100, 10105, 12, 5000))));
    CHECK(sink.trace() ==
          "OrderCanceled(AmendReplace:10) LevelUpdate(Buy:10000=0) "
          "Trade(10100x10) LevelUpdate(Sell:10100=0) "
          "Trade(10105x2) LevelUpdate(Sell:10105=3) OrderAmended(lose:r0)");
    CHECK(sink.nth(EventKind::OrderAmended, 0)->quantity == 12);          // filled
    CHECK(sink.nth(EventKind::OrderAmended, 0)->resting_quantity == 0);   // nothing left
    CHECK(engine.side(Side::Buy).empty());
    CHECK(ladder(engine, Side::Sell) == "10105:3(1)");
    // Fully filled by the amend, so the order is gone from the index entirely.
    CHECK(engine.index().find(1) == kNullNode);
    CHECK(engine.pool().live_count() == 1);
    CHECK(engine.audit());
}

void test_amend_rejections_are_clean() {
    harness::section("amend rejections: six reasons, and not one byte of the book moves");
    RecordingSink sink;
    MatchingEngine engine(test_range(), 16, sink);
    CHECK(ok(engine.on_new_order(order(1, 100, Side::Buy, 10000, 10, 1000))));
    CHECK(ok(engine.on_new_order(order(2, 100, Side::Sell, 10500, 10, 1001))));
    sink.clear();
    const std::string bids_before = ladder(engine, Side::Buy);
    const std::string asks_before = ladder(engine, Side::Sell);

    // Unknown id: rejected, never treated as an upsert. An amend that inserted would hand a
    // participant a brand new order and a brand new position they never asked for.
    CHECK(engine.on_amend(amend_cmd(77, 100, 10000, 5, 2000)) == Status::UnknownOrderId);
    CHECK(engine.on_amend(amend_cmd(1, 999, 10000, 5, 2001)) == Status::NotOrderOwner);
    // Amend-to-zero is NOT a cancel: one intent, one message.
    CHECK(engine.on_amend(amend_cmd(1, 100, 10000, 0, 2002)) == Status::ZeroQuantity);
    CHECK(engine.on_amend(amend_cmd(1, 100, 10002, 5, 2003)) == Status::PriceNotTickAligned);
    CHECK(engine.on_amend(amend_cmd(1, 100, 9990, 5, 2004)) == Status::PriceOutOfBand);
    // A no-op is rejected rather than acked: an accepted no-op would force the spec to say
    // whether it keeps priority, and every answer is a trap for somebody.
    CHECK(engine.on_amend(amend_cmd(1, 100, 10000, 10, 2005)) == Status::AmendIsNoOp);

    CHECK(sink.events.size() == 6);  // six rejects and NOTHING else
    CHECK(sink.count(EventKind::OrderRejected) == 6);
    CHECK(sink.nth(EventKind::OrderRejected, 0)->status == Status::UnknownOrderId);
    CHECK(sink.nth(EventKind::OrderRejected, 1)->status == Status::NotOrderOwner);
    CHECK(sink.nth(EventKind::OrderRejected, 2)->status == Status::ZeroQuantity);
    CHECK(sink.nth(EventKind::OrderRejected, 3)->status == Status::PriceNotTickAligned);
    CHECK(sink.nth(EventKind::OrderRejected, 4)->status == Status::PriceOutOfBand);
    CHECK(sink.nth(EventKind::OrderRejected, 5)->status == Status::AmendIsNoOp);
    CHECK(ladder(engine, Side::Buy) == bids_before);
    CHECK(ladder(engine, Side::Sell) == asks_before);
    CHECK(queue_at(engine, Side::Buy, 10000) == "1(10)");
    CHECK(engine.pool().live_count() == 2);
    CHECK(engine.index().size() == 2);
    CHECK(engine.audit());

    // AMEND RACING A FILL: the order filled a moment ago, so the amend is UnknownOrderId.
    // Same answer as the cancel race and for the same reason - the arbitration happened
    // upstream when the sequence numbers were assigned, and the participant already has the
    // fill in their stream.
    sink.clear();
    CHECK(ok(engine.on_new_order(order(3, 200, Side::Sell, 10000, 10, 2100))));
    CHECK(engine.index().find(1) == kNullNode);
    CHECK(engine.on_amend(amend_cmd(1, 100, 10000, 5, 2101)) == Status::UnknownOrderId);
    CHECK(engine.audit());
}

void test_market_order_conversion_and_coercion() {
    harness::section("market orders: synthetic limit, Gtc coerced to Ioc, empty side refused");
    RecordingSink sink;
    MatchingEngine engine(test_range(), 16, sink);
    CHECK(engine.max_protection_ticks() == 10);  // the default is real and is read below

    // NO LIQUIDITY. A market order cannot rest, so there is nothing else to do with it.
    CHECK(engine.on_new_order(market_order(1, 200, Side::Buy, 10, 0, TimeInForce::Gtc, 1000)) ==
          Status::NoLiquidityForMarketOrder);
    CHECK(sink.events.size() == 1);
    CHECK(sink.trace() == "OrderRejected(NoLiquidityForMarketOrder)");
    CHECK(engine.live_orders() == 0);
    CHECK(engine.index().size() == 0);
    CHECK(engine.audit());

    CHECK(ok(engine.on_new_order(order(2, 100, Side::Sell, 10100, 10, 1001))));
    CHECK(ok(engine.on_new_order(order(3, 101, Side::Sell, 10105, 10, 1002))));
    sink.clear();

    // protection_ticks == 0 means "the touch level only". 15 wanted, 10 reachable.
    CHECK(ok(engine.on_new_order(market_order(4, 200, Side::Buy, 15, 0, TimeInForce::Gtc,
                                              1003))));
    CHECK(sink.trace() ==
          "Trade(10100x10) LevelUpdate(Sell:10100=0) "
          "OrderCanceled(IocRemainder:5) OrderAccepted(f10/r0)");
    // The published price is the SYNTHETIC limit, not the zero in the command. Publishing
    // the zero would publish a field the participant cannot interpret.
    CHECK(sink.nth(EventKind::OrderAccepted, 0)->price == 10100);
    // (Market, Gtc) was COERCED to Ioc, so nothing rested and no id was consumed.
    CHECK(engine.index().find(4) == kNullNode);
    CHECK(engine.live_orders() == 1);
    CHECK(engine.audit());

    // protection_ticks == 1 reaches one tick past the touch (which is now 10105).
    sink.clear();
    CHECK(ok(engine.on_new_order(market_order(5, 200, Side::Buy, 6, 1, TimeInForce::Gtc,
                                              1004))));
    CHECK(sink.trace() ==
          "Trade(10105x6) LevelUpdate(Sell:10105=4) OrderAccepted(f6/r0)");
    CHECK(sink.nth(EventKind::OrderAccepted, 0)->price == 10110);
    CHECK(sink.count(EventKind::OrderCanceled) == 0);  // fully filled: no remainder at all

    // (Market, Fok) is HONOURED as written rather than coerced: all-or-nothing is a
    // meaningful thing to ask of a market order, and only 4 lots are reachable.
    sink.clear();
    const std::string asks_before = ladder(engine, Side::Sell);
    CHECK(engine.on_new_order(market_order(6, 200, Side::Buy, 10, 5, TimeInForce::Fok, 1005)) ==
          Status::FillOrKillInfeasible);
    CHECK(sink.events.size() == 1);
    CHECK(ladder(engine, Side::Sell) == asks_before);
    sink.clear();
    CHECK(ok(engine.on_new_order(market_order(7, 200, Side::Buy, 4, 5, TimeInForce::Fok,
                                              1006))));
    CHECK(sink.trace() == "Trade(10105x4) LevelUpdate(Sell:10105=0) OrderAccepted(f4/r0)");
    CHECK(engine.side(Side::Sell).empty());

    // A market SELL into an empty bid side is refused for the same reason.
    sink.clear();
    CHECK(engine.on_new_order(market_order(8, 200, Side::Sell, 5, 0, TimeInForce::Gtc, 1007)) ==
          Status::NoLiquidityForMarketOrder);
    CHECK(sink.events.size() == 1);

    // protection_ticks on a LIMIT order is IGNORED, not validated and not applied. Asserted
    // because "ignored" is a decision, and an unasserted decision drifts.
    sink.clear();
    NewOrder stray = order(9, 100, Side::Buy, 10000, 5, 1008);
    stray.protection_ticks = 9999;
    CHECK(ok(engine.on_new_order(stray)));
    CHECK(queue_at(engine, Side::Buy, 10000) == "9(5)");
    CHECK(engine.audit());
}

void test_market_order_protection_limits_the_sweep() {
    harness::section("market protection: a thin book STOPS the sweep instead of being eaten");
    // A deliberately thin, gappy book: one lot at the touch, then a wall 80 ticks away. This
    // is the shape that turns an unprotected market order into a headline.
    RecordingSink sink;
    MatchingEngine engine(test_range(), 16, sink);
    CHECK(ok(engine.on_new_order(order(1, 100, Side::Sell, 10100, 1, 1000))));     // tick 20
    CHECK(ok(engine.on_new_order(order(2, 100, Side::Sell, 10500, 1000, 1001))));  // tick 100
    sink.clear();

    // The participant asks for 1000 ticks of protection; the VENUE cap is 10, and the cap
    // wins. min(1000, 10) = 10, so the synthetic limit is tick 30 = 10150, and the wall at
    // 10500 is unreachable.
    CHECK(ok(engine.on_new_order(market_order(3, 200, Side::Buy, 500, 1000, TimeInForce::Gtc,
                                              1002))));
    CHECK(sink.count(EventKind::Trade) == 1);
    CHECK(sink.nth(EventKind::Trade, 0)->price == 10100);
    CHECK(sink.nth(EventKind::Trade, 0)->quantity == 1);
    CHECK(sink.nth(EventKind::OrderAccepted, 0)->quantity == 1);
    CHECK(sink.nth(EventKind::OrderAccepted, 0)->price == 10150);  // touch tick 20 + cap 10
    CHECK(sink.count(EventKind::OrderCanceled) == 1);
    CHECK(sink.nth(EventKind::OrderCanceled, 0)->reason == CancelReason::IocRemainder);
    CHECK(sink.nth(EventKind::OrderCanceled, 0)->quantity == 499);
    // THE POINT: the wall was NOT touched. Without protection this order would have printed
    // 499 lots at 10500 and the venue would be deciding whether to bust them.
    CHECK(ladder(engine, Side::Sell) == "10500:1000(1)");
    CHECK(engine.audit());

    // The SAME book and the SAME command at a venue whose cap is 80: now the wall IS
    // reachable, which proves the cap is genuinely the binding constraint above rather than
    // an accident of the book's shape.
    RecordingSink wide_sink;
    MatchingEngine wide_engine(test_range(), 16, wide_sink, 80);
    CHECK(wide_engine.max_protection_ticks() == 80);
    CHECK(ok(wide_engine.on_new_order(order(1, 100, Side::Sell, 10100, 1, 1000))));
    CHECK(ok(wide_engine.on_new_order(order(2, 100, Side::Sell, 10500, 1000, 1001))));
    wide_sink.clear();
    CHECK(ok(wide_engine.on_new_order(market_order(3, 200, Side::Buy, 500, 1000,
                                                   TimeInForce::Gtc, 1002))));
    CHECK(wide_sink.count(EventKind::Trade) == 2);
    CHECK(wide_sink.nth(EventKind::Trade, 1)->price == 10500);
    CHECK(wide_sink.nth(EventKind::Trade, 1)->quantity == 499);
    CHECK(wide_sink.count(EventKind::OrderCanceled) == 0);
    CHECK(ladder(wide_engine, Side::Sell) == "10500:501(1)");
    CHECK(wide_engine.audit());

    // BAND EDGE, buy side: touch tick 198 plus 10 ticks of protection is 208, past the end
    // of the band. Clamped to the last tick. A 32-bit add that wrapped here would produce a
    // tiny tick index - a buy order with a limit far BELOW the market, filling nothing.
    RecordingSink top_sink;
    MatchingEngine top_engine(test_range(), 16, top_sink);
    CHECK(ok(top_engine.on_new_order(order(1, 100, Side::Sell, 10990, 1, 1000))));
    top_sink.clear();
    CHECK(ok(top_engine.on_new_order(market_order(2, 200, Side::Buy, 1, 10, TimeInForce::Gtc,
                                                  1001))));
    CHECK(top_sink.count(EventKind::Trade) == 1);
    CHECK(top_sink.nth(EventKind::OrderAccepted, 0)->price == 10995);  // the band edge
    CHECK(top_engine.audit());

    // BAND EDGE, sell side: the mirror image, where the danger is unsigned UNDERFLOW.
    // Touch tick 1, protection 10, so the band reaches the bottom and is clamped to tick 0.
    RecordingSink bottom_sink;
    MatchingEngine bottom_engine(test_range(), 16, bottom_sink);
    CHECK(ok(bottom_engine.on_new_order(order(1, 100, Side::Buy, 10005, 1, 1000))));
    bottom_sink.clear();
    CHECK(ok(bottom_engine.on_new_order(market_order(2, 200, Side::Sell, 1, 10,
                                                     TimeInForce::Gtc, 1001))));
    CHECK(bottom_sink.count(EventKind::Trade) == 1);
    CHECK(bottom_sink.nth(EventKind::OrderAccepted, 0)->price == 10000);
    CHECK(bottom_engine.audit());
}

// -----------------------------------------------------------------------------
// THE DIFFERENTIAL SESSION, extended to the whole lifecycle.
//
// Step 4's session drove one command shape: (Limit, Gtc) plus cancel. Step 5's drives six -
// Gtc, Ioc and Fok limits, market orders, amends and cancels - against a std::map model that
// re-derives every rule independently. What makes this worth more than the hand-written
// tests above is that it explores state COMBINATIONS nobody would think to write down: a Fok
// evaluated against a book that a previous amend repriced, a market order whose protection
// band happens to end exactly on an empty level, an amend of an order that a market order
// partially filled two commands ago.
//
// It compares three things per command:
//   1. the terminal Status, exactly;
//   2. the trade stream, element by element (counterparty, price, quantity, and whether the
//      resting order was fully consumed);
//   3. after every single command, engine.audit() - so a structural corruption is caught at
//      the command that caused it and not 4000 commands later.
// And at the end, the QUEUE ORDER at every price on both sides, which is the only check that
// can catch an amend priority rule that is subtly wrong in one implementation.
// -----------------------------------------------------------------------------

void test_differential_against_the_extended_oracle() {
    harness::section("randomised differential session: engine vs std::map oracle, full lifecycle");

    constexpr std::uint32_t kCapacity = 96;
    constexpr std::uint32_t kProtectionCap = 6;
    constexpr int kCommands = 8400;

    RecordingSink sink;
    MatchingEngine engine(test_range(), kCapacity, sink, kProtectionCap);
    oracle::Model model(test_range(), kCapacity, kProtectionCap);

    // The LCG, spelled out. Not std::mt19937 and absolutely not std::random_device: a
    // differential session whose failures cannot be replayed is a rumour, not a test.
    std::uint64_t rng = 555444333;
    const auto next_rand = [&rng]() -> std::uint32_t {
        rng = rng * 6364136223846793005ull + 1442695040888963407ull;
        return static_cast<std::uint32_t>(rng >> 33);
    };

    // What the harness remembers about an order it believes is RESTING. The price matters:
    // an amend that keeps priority must reuse the order's own price, and a harness that only
    // ever picked random prices would fire the priority-retaining branch about one time in
    // forty and then report a beautiful green test that had never executed it. Aiming the
    // generator at the interesting branch is legitimate; weakening the comparison would not
    // be. Entries can go stale (the order fills, or an amend consumes it), which is why a
    // command that comes back UnknownOrderId prunes its entry.
    struct Tracked {
        OrderId id = kInvalidOrderId;
        ClientId client = kInvalidClientId;
        Price price = 0;
    };
    std::vector<Tracked> known;
    std::vector<oracle::TradeRecord> expected;

    OrderId next_id = 1;
    int status_mismatches = 0;
    int trade_mismatches = 0;
    int audit_failures = 0;
    int queue_mismatches = 0;
    int compared_trades = 0;
    int gtc_orders = 0;
    int ioc_orders = 0;
    int ioc_remainder_cancels = 0;
    int fok_orders = 0;
    int fok_rejects = 0;
    int fok_fills = 0;
    int market_orders = 0;
    int market_no_liquidity = 0;
    int market_partials = 0;
    int amends = 0;
    int amends_kept_priority = 0;
    int amends_lost_priority = 0;
    int amend_rejects = 0;
    int cancels_ok = 0;
    int cancel_rejects = 0;
    int capacity_cancels = 0;
    int duplicate_rejects = 0;

    for (int command = 0; command < kCommands; ++command) {
        sink.clear();
        expected.clear();
        const Timestamp ts = 100000 + static_cast<Timestamp>(command);
        const std::uint32_t roll = next_rand() % 100u;

        Status engine_status = Status::Ok;
        Status model_status = Status::Ok;
        bool issued = false;

        if (roll < 52u) {
            // ---- a limit order with one of the three times in force ----
            // Buys are drawn from ticks 40..84 and sells from 55..99, so the two ranges
            // OVERLAP in the middle. That shape matters: identical ranges would make about
            // half of all orders aggressive and the book would never accumulate depth, so
            // amends and cancels would spend the whole session hitting dead ids. Disjoint
            // ranges would produce a book that never traded at all. The overlap gives a real
            // spread, real depth on both sides, and a steady stream of crossings.
            const Side s = (next_rand() % 2u == 0u) ? Side::Buy : Side::Sell;
            const TickIndex base = (s == Side::Buy) ? 40u : 55u;
            const TickIndex tick = base + static_cast<TickIndex>(next_rand() % 45u);
            const Price price = test_range().to_price(tick);
            const ClientId client = 100u + static_cast<ClientId>(next_rand() % 4u);
            const std::uint32_t tif_roll = next_rand() % 100u;
            TimeInForce tif = TimeInForce::Gtc;
            if (tif_roll >= 58u && tif_roll < 82u) {
                tif = TimeInForce::Ioc;
            } else if (tif_roll >= 82u) {
                tif = TimeInForce::Fok;
            }
            // Fok orders are sized SMALLER on purpose. A Fok for 25 lots against a book this
            // thin is almost always infeasible, and a session where every Fok is rejected
            // never executes the feasible path at all - the counters below would show it, and
            // the honest fix is to generate sizes the book can actually satisfy rather than
            // to lower the bar on the assertion.
            const Quantity qty = (tif == TimeInForce::Fok)
                                     ? 1u + static_cast<Quantity>(next_rand() % 8u)
                                     : 1u + static_cast<Quantity>(next_rand() % 25u);
            // Once in about sixteen commands, deliberately REUSE the id of an order the
            // harness believes is resting, so that duplicate detection is exercised
            // differentially rather than only in the hand-written test. When the order turns
            // out to be dead the id is legitimately free again and both sides must accept it,
            // which is the more interesting half of the case.
            OrderId id = next_id;
            if (!known.empty() && next_rand() % 16u == 0u) {
                id = known[next_rand() % known.size()].id;
            } else {
                ++next_id;
            }
            const NewOrder cmd = limit_order(id, client, s, price, qty, tif, ts);
            engine_status = engine.on_new_order(cmd);
            model_status = model.new_order(cmd, expected);
            issued = true;
            if (tif == TimeInForce::Gtc) {
                ++gtc_orders;
            } else if (tif == TimeInForce::Ioc) {
                ++ioc_orders;
            } else {
                ++fok_orders;
                if (engine_status == Status::FillOrKillInfeasible) {
                    ++fok_rejects;
                } else if (engine_status == Status::Ok) {
                    ++fok_fills;
                }
            }
            // Track it only if it actually RESTED. A fully filled Gtc, a cancelled Ioc
            // remainder and a rejected Fok all left nothing behind, and remembering them
            // would just fill the harness with ids that can only ever produce
            // UnknownOrderId.
            const Event* accepted = sink.nth(EventKind::OrderAccepted, 0);
            if (engine_status == Status::Ok && accepted != nullptr &&
                accepted->resting_quantity > 0) {
                known.push_back(Tracked{id, client, price});
            }
            if (engine_status == Status::DuplicateOrderId) {
                ++duplicate_rejects;
            }
        } else if (roll < 63u) {
            // ---- a market order, mostly Gtc (coerced to Ioc), sometimes Fok ----
            const Side s = (next_rand() % 2u == 0u) ? Side::Buy : Side::Sell;
            const Quantity qty = 1u + static_cast<Quantity>(next_rand() % 30u);
            const std::uint32_t protection = next_rand() % 9u;  // sometimes ABOVE the cap
            const ClientId client = 100u + static_cast<ClientId>(next_rand() % 4u);
            const TimeInForce tif =
                (next_rand() % 100u < 80u) ? TimeInForce::Gtc : TimeInForce::Fok;
            const OrderId id = next_id++;
            const NewOrder cmd = market_order(id, client, s, qty, protection, tif, ts);
            engine_status = engine.on_new_order(cmd);
            model_status = model.new_order(cmd, expected);
            issued = true;
            ++market_orders;
            if (engine_status == Status::NoLiquidityForMarketOrder) {
                ++market_no_liquidity;
            }
            if (engine_status == Status::FillOrKillInfeasible) {
                ++fok_rejects;
            }
            // A market order never rests, so its id is never added to `known`. That is a
            // property, not an omission: asserted below through live_orders() agreement.
        } else if (roll < 84u && !known.empty()) {
            // ---- an amend, in three deliberately different shapes ----
            const std::size_t pick = next_rand() % known.size();
            const Tracked target = known[pick];
            // Three quarters of the time use the true owner, so that most amends get past
            // authorisation and actually exercise the priority rule.
            const ClientId client =
                (next_rand() % 4u == 0u) ? (200u + static_cast<ClientId>(next_rand() % 3u))
                                         : target.client;
            const std::uint32_t shape = next_rand() % 100u;
            Price new_price = target.price;
            Quantity new_qty = 1u + static_cast<Quantity>(next_rand() % 25u);
            if (shape < 40u) {
                // Same price, minimum quantity: a DECREASE whenever the order still has more
                // than one lot left, which is the priority-retaining branch. When it has
                // exactly one lot left this is a no-op instead, and both sides must say so.
                new_qty = 1;
            } else if (shape >= 65u) {
                // A REPRICE, which loses priority and may cross the spread and trade.
                new_price = test_range().to_price(40u +
                                                  static_cast<TickIndex>(next_rand() % 60u));
            }
            const AmendOrder cmd = amend_cmd(target.id, client, new_price, new_qty, ts);
            engine_status = engine.on_amend(cmd);
            model_status = model.amend(cmd, expected);
            issued = true;
            ++amends;
            if (engine_status == Status::Ok) {
                const Event* amended = sink.nth(EventKind::OrderAmended, 0);
                if (amended != nullptr && amended->priority_retained) {
                    ++amends_kept_priority;
                } else {
                    ++amends_lost_priority;
                }
                known[pick].price = new_price;
            } else {
                ++amend_rejects;
                if (engine_status == Status::UnknownOrderId) {
                    known.erase(known.begin() + static_cast<std::ptrdiff_t>(pick));
                }
            }
        } else if (!known.empty()) {
            // ---- a cancel ----
            const std::size_t pick = next_rand() % known.size();
            const OrderId id = known[pick].id;
            const ClientId client = known[pick].client;
            known.erase(known.begin() + static_cast<std::ptrdiff_t>(pick));
            engine_status = engine.on_cancel(id, client);
            model_status = model.cancel(id, client);
            issued = true;
            if (engine_status == Status::Ok) {
                ++cancels_ok;
            } else {
                ++cancel_rejects;
            }
        }

        if (!issued) {
            continue;  // nothing to cancel or amend yet; the book is still empty
        }

        if (engine_status != model_status) {
            ++status_mismatches;
            if (status_mismatches == 1) {
                std::printf("  first status mismatch at command %d: engine=%s model=%s\n",
                            command, to_string(engine_status), to_string(model_status));
            }
        }

        // Compare the trade streams element by element. Counts alone would let a wrong price
        // or a wrong counterparty through, and the counterparty is what the clearing side
        // of the venue is actually paid to get right.
        std::size_t engine_trades = sink.count(EventKind::Trade);
        if (engine_trades != expected.size()) {
            ++trade_mismatches;
            if (trade_mismatches == 1) {
                std::printf("  first trade-count mismatch at command %d: engine=%zu model=%zu\n",
                            command, engine_trades, expected.size());
            }
        } else {
            for (std::size_t i = 0; i < engine_trades; ++i) {
                const Event* ev = sink.nth(EventKind::Trade, i);
                const oracle::TradeRecord& want = expected[i];
                const bool same = ev != nullptr && ev->counterparty_id == want.resting &&
                                  ev->price == want.price && ev->quantity == want.quantity &&
                                  ev->resting_fully_filled == want.resting_fully_filled;
                if (!same) {
                    ++trade_mismatches;
                    if (trade_mismatches == 1 && ev != nullptr) {
                        std::printf("  first trade mismatch at command %d, leg %zu: "
                                    "engine(%lld x %llu vs %llu) model(%lld x %llu vs %llu)\n",
                                    command, i, static_cast<long long>(ev->price),
                                    static_cast<unsigned long long>(ev->quantity),
                                    static_cast<unsigned long long>(ev->counterparty_id),
                                    static_cast<long long>(want.price),
                                    static_cast<unsigned long long>(want.quantity),
                                    static_cast<unsigned long long>(want.resting));
                    }
                } else {
                    ++compared_trades;
                }
            }
        }

        // Book-keeping counters that make the session's non-vacuity assertions meaningful.
        for (std::size_t i = 0; i < sink.count(EventKind::OrderCanceled); ++i) {
            const Event* ev = sink.nth(EventKind::OrderCanceled, i);
            if (ev == nullptr) {
                continue;
            }
            if (ev->reason == CancelReason::IocRemainder) {
                ++ioc_remainder_cancels;
            } else if (ev->reason == CancelReason::EngineCapacity) {
                ++capacity_cancels;
            }
        }
        if (roll >= 52u && roll < 63u && engine_status == Status::Ok && engine_trades > 0 &&
            sink.count(EventKind::OrderCanceled) > 0) {
            ++market_partials;
        }

        if (!engine.audit()) {
            ++audit_failures;
        }
    }

    // TERMINAL QUEUE-ORDER COMPARISON: every price, both sides, head-first order and
    // remaining quantity. This is the assertion that would fail if the amend priority rule
    // were implemented differently in the two models, even when every trade had matched.
    for (TickIndex tick = 0; tick < test_range().tick_count(); ++tick) {
        const Price price = test_range().to_price(tick);
        if (queue_at(engine, Side::Buy, price) != model.queue_at(Side::Buy, price)) {
            ++queue_mismatches;
        }
        if (queue_at(engine, Side::Sell, price) != model.queue_at(Side::Sell, price)) {
            ++queue_mismatches;
        }
    }

    std::printf("  commands=%d ids_issued=%llu\n", kCommands,
                static_cast<unsigned long long>(next_id - 1));
    std::printf("  limits: gtc=%d ioc=%d fok=%d (fok filled=%d, fok rejected=%d)\n", gtc_orders,
                ioc_orders, fok_orders, fok_fills, fok_rejects);
    std::printf("  market: total=%d no-liquidity=%d partial-then-cancelled=%d\n", market_orders,
                market_no_liquidity, market_partials);
    std::printf("  amends: total=%d kept-priority=%d lost-priority=%d rejected=%d\n", amends,
                amends_kept_priority, amends_lost_priority, amend_rejects);
    std::printf("  cancels: ok=%d rejected=%d ioc-remainder=%d capacity=%d duplicates=%d\n",
                cancels_ok, cancel_rejects, ioc_remainder_cancels, capacity_cancels,
                duplicate_rejects);
    std::printf("  compared: trades=%d status-mismatches=%d trade-mismatches=%d "
                "queue-mismatches=%d audit-failures=%d\n",
                compared_trades, status_mismatches, trade_mismatches, queue_mismatches,
                audit_failures);
    std::printf("  terminal: engine live=%zu model live=%zu\n", engine.live_orders(),
                model.live_count());

    // The actual assertions.
    CHECK(status_mismatches == 0);
    CHECK(trade_mismatches == 0);
    CHECK(queue_mismatches == 0);
    CHECK(audit_failures == 0);
    CHECK(engine.live_orders() == model.live_count());
    CHECK(engine.pool().live_count() == engine.index().size());
    CHECK(engine.audit());

    // NON-VACUITY. Every one of these would still be true of a session that silently did
    // nothing interesting, which is the failure mode of every randomised test ever written.
    // Each number below was read off a real run and then floored well below it.
    CHECK(compared_trades > 1500);
    CHECK(gtc_orders > 1500 && ioc_orders > 500 && fok_orders > 500);
    CHECK(fok_fills > 100);       // Fok that filled completely
    CHECK(fok_rejects > 100);     // Fok that could not, and mutated nothing
    CHECK(market_orders > 700);
    CHECK(market_no_liquidity > 10);
    CHECK(market_partials > 100);  // protection genuinely stopped a sweep short
    CHECK(ioc_remainder_cancels > 500);
    CHECK(amends > 700);
    CHECK(amends_kept_priority > 100);   // the reduce-in-place branch really ran
    CHECK(amends_lost_priority > 100);   // and so did the remove-and-re-enter branch
    CHECK(amend_rejects > 200);
    CHECK(cancels_ok > 200);
    CHECK(cancel_rejects > 20);
    CHECK(duplicate_rejects > 20);       // id reuse really collided with a live order
    CHECK(engine.live_orders() > 0);  // the session did not just empty the book and stop
}

}  // namespace

int main() {
    std::printf("=============================================================\n");
    std::printf(" STEP 5: order lifecycle semantics.\n");
    std::printf("   time in force: Gtc, Ioc, Fok\n");
    std::printf("   amend, with a priority rule that costs you nothing to\n");
    std::printf("   reduce and costs you your place to reprice or increase\n");
    std::printf("   market orders as synthetic limits with price protection\n");
    std::printf(" Learning: 'check then act' is a different CODE SHAPE from\n");
    std::printf(" 'act then undo', and queue position is economically real.\n");
    std::printf("=============================================================\n");

    // Reproduced from step 4: the data structures underneath must still hold.
    test_tick_range_conversion_and_refusals();
    test_node_pool_free_list_and_reuse();
    test_order_index_probing_and_backward_shift_deletion();
    test_level_bitmap_navigation();
    test_intrusive_queue_keeps_fifo_order_through_churn();
    test_cached_best_tick_tracks_the_touch();
    test_sweep_semantics_are_unchanged_from_step_three();
    test_pool_exhaustion_is_reported_not_allocated_around();
    test_off_grid_and_out_of_band_orders_are_refused();

    // New in step 5.
    test_next_worse_tick_navigation();
    test_feasible_quantity_is_read_only_and_exact();
    test_gtc_limit_behaviour_is_bit_for_bit_step_four();
    test_ioc_cancels_the_remainder();
    test_fok_all_or_nothing_and_the_no_mutation_property();
    test_amend_decrease_retains_priority();
    test_amend_increase_and_reprice_lose_priority();
    test_amend_across_the_spread_trades();
    test_amend_rejections_are_clean();
    test_market_order_conversion_and_coercion();
    test_market_order_protection_limits_the_sweep();

    test_differential_against_the_extended_oracle();

    const int rc = harness::report("STEP 5");
    std::printf("\nWhat step 6 must add, and why this step cannot get there:\n");
    std::printf("  This engine will happily match a participant against themselves.\n");
    std::printf("  Every venue forbids that, and 'forbid' is not one rule: cancel\n");
    std::printf("  the newest, cancel the oldest, cancel both, decrement both, or\n");
    std::printf("  skip the resting order and keep sweeping. Each policy is a\n");
    std::printf("  DIFFERENT sweep loop, and the skip policy is the one this file\n");
    std::printf("  structurally cannot express: fill_best() only knows how to take\n");
    std::printf("  the head of the best level, and skipping needs to walk PAST a\n");
    std::printf("  resting order without consuming it - which also breaks the\n");
    std::printf("  level-total shortcut that feasible_quantity() relies on, because\n");
    std::printf("  a level's total is no longer the quantity available to THIS\n");
    std::printf("  aggressor. Step 6 also owes the reader the things a real venue\n");
    std::printf("  cannot ship without and that no amount of testing here can\n");
    std::printf("  substitute for: a monotonic sequence number on every published\n");
    std::printf("  event so a gap is detectable, overflow-checked quantity and\n");
    std::printf("  notional arithmetic instead of trusting uint64 never to wrap, an\n");
    std::printf("  invariant checker that reports the NAME of the violated invariant\n");
    std::printf("  rather than a bool, and an instrument-sharded EngineSet with the\n");
    std::printf("  thread ownership written down - one engine per shard, one thread\n");
    std::printf("  per engine, no shared mutable state, which is the only\n");
    std::printf("  concurrency story that keeps determinism intact. Step 6.\n");
    return rc;
}
