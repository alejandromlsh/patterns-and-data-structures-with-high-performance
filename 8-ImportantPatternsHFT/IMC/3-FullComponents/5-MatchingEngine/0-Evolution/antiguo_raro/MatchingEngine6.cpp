// =============================================================================
// MatchingEngine6.cpp - STEP 6, the FINAL step: the correctness-and-compliance layer.
//   self-trade prevention, all five policies, selectable per command
//   a monotonic sequencer: every published event carries seq and cause_seq
//   a NAMED-violation invariant checker, plus CORRUPTION TESTS that prove it
//   overflow-checked arithmetic, including unsigned __int128 notional accumulation
//   EngineSet: one engine per shard, one thread per engine, no shared mutable state
//
// Build and run alone:
//   g++ -std=c++20 -Wall -Wextra -Werror -Wshadow -Wconversion -Wsign-conversion
//       -o step6 MatchingEngine6.cpp && ./step6
//
// -----------------------------------------------------------------------------
// WHAT PROBLEM THIS STEP SOLVES THAT STEP 5 COULD NOT
//
// Steps 1 to 5 built an engine that matches correctly and fast. Step 6 builds the layer
// that makes it DEFENSIBLE - to a regulator, to a clearing house, to an auditor
// reconstructing a trading day, and to an interviewer asking "how do you know?". Four
// things that step 5 simply does not have, each of which is a hard requirement rather than
// a refinement:
//
//   1. SELF-TRADE PREVENTION. Step 5's engine will happily match participant 100 against
//      participant 100. That is a wash trade. It creates volume that never changed anyone's
//      position, it is a market-manipulation red flag in every jurisdiction, and every real
//      venue therefore forbids it. "Forbid" is not one rule but five, and the choice between
//      them is a policy the venue and often the participant selects. All five are
//      implemented here and each is separately asserted.
//   2. SEQUENCING. Step 5 published a stream of events with no numbers on it. A consumer
//      that loses a UDP packet cannot tell. A regulator asking "show me every event caused
//      by the command that arrived at 09:31:07.123456" cannot be answered. Determinism is
//      not a nicety in this domain, it is a regulatory requirement: if the venue cannot
//      replay the day and get the same book, it cannot defend a single fill. A monotonic
//      sequence number on every event, plus the sequence number of the CAUSING command on
//      every event, is what turns a stream into a record.
//   3. AN INVARIANT CHECKER THAT NAMES THE VIOLATION. Step 5's audit() returned a bool.
//      When it returns false at three in the morning you know that something is wrong with
//      one of about twenty denormalised values, which is very nearly the same as knowing
//      nothing. This step replaces it with a checker that returns WHICH invariant broke,
//      on which side, at which tick, for which order. And then - this is the part that
//      matters - it proves the checker works by deliberately breaking each invariant, one
//      at a time, and asserting that the checker reports THAT SPECIFIC violation. A checker
//      with no corruption tests is unproven code, and unproven code in the position of
//      "the thing that tells you when everything else is broken" is worse than none,
//      because it is trusted.
//   4. OVERFLOW-CHECKED ARITHMETIC. Step 5 added quantities into uint64 level totals and
//      trusted them not to wrap. Wrapping is not hypothetical at a venue whose contracts
//      are quoted in units of one: a wrapped level total is a book that reports less
//      liquidity than it holds, and it corrupts silently, in the one direction nobody
//      audits. Notional accumulation is worse: price times quantity summed over a day does
//      not fit in 64 bits for any liquid instrument, which is why Notional is
//      unsigned __int128 here and has been since step 1's type list.
//
// WHAT THE READER IS LEARNING IN THIS STEP
//
//   1. That a policy which "just skips an order" is not a small change. Self-trade
//      prevention is the first per-order reason to treat one resting order differently
//      from another, and it therefore destroys the level-total shortcut that step 5's
//      feasibility pass was built on. Step 5 said this would happen, in a comment, before
//      it happened; this file is that prediction coming true and being paid for.
//   2. That sequence numbers must be assigned as LATE as possible, and why: a number
//      assigned at command arrival and then not used is a gap, and a gap is
//      indistinguishable from a lost message to every consumer downstream.
//   3. That an invariant checker is only as good as its corruption tests, and how to write
//      those without leaving a back door in production code.
//   4. That "checked arithmetic" means commit-on-success: a checked operation that has
//      already clobbered its output before discovering the overflow has not checked
//      anything, it has merely reported.
//   5. That some invariants are IMPLIED by others, that the implication is worth working
//      out rather than adding another check, and that an invariant which cannot be broken
//      by corrupting state is a statement about the CODE and belongs in a test instead.
//      The navigation walk is the worked example; see the long note on it below.
//
// THE FIVE SELF-TRADE PREVENTION POLICIES, AND WHO PICKS WHICH
//
// The unit of "self" here is the ClientId, which this series has carried since step 1 for
// exactly this moment. A real venue matches on a self-match-prevention identifier that is
// usually coarser than a session and finer than a firm - a trading group, a desk, a
// CME "Self-Match Prevention ID" - because the thing being prevented is one DECISION MAKER
// trading with itself, and a firm's two independent desks trading with each other is a
// genuine transfer of risk that the venue should not block. That distinction is a field
// change here and a policy conversation there; the mechanism is identical, so this file
// uses ClientId and says so rather than pretending the field name is the interesting part.
//
//   None - allow it. Not a joke and not a placeholder: some venues permit self-matching
//     for specific participants (a designated market maker unwinding across its own quotes,
//     a give-up structure where the two sides really are different legal entities), and
//     some non-equity markets have no prohibition at all. It is also the honest baseline
//     that makes the other four measurable, and it is what steps 1 to 5 did. Kept, named,
//     reachable and tested rather than removed, because "the old behaviour" must remain
//     expressible for a regression comparison to mean anything.
//
//   CancelNewest (cancel the aggressor) - the incoming order's remainder is cancelled the
//     moment it meets its own resting order; the resting order is untouched. This is the
//     default at most equity venues (Nasdaq, Cboe and the CME's "cancel newest" all behave
//     this way) and the reason is queue fairness: the resting order EARNED its position by
//     being early and by carrying execution risk while it waited, so the participant who
//     just arrived is the one who pays for the collision. It is also the cheapest to
//     implement correctly - the sweep stops - which is not a coincidence: venues converge
//     on rules that are cheap to specify exactly.
//
//   CancelOldest (cancel the resting order) - the resting order is pulled out of the book
//     and the aggressor CONTINUES SWEEPING. This is the policy a participant wants when the
//     aggressive order is the important one: a hedge that must go on now, an unwind at the
//     close. Its cost is that it lets a participant remove their own queue position by
//     accident, and its structural cost inside the engine is the interesting one: the sweep
//     must be able to walk PAST a resting order it did not consume, which step 5's
//     fill_best()-only loop could not express at all.
//
//   CancelBoth - both orders leave. Chosen by venues that want the collision to be
//     maximally visible and maximally discouraging, and by risk systems that treat any
//     self-collision as evidence of a broken strategy: if two of your own algorithms are
//     fighting each other, the right answer is to stop both and page a human, not to pick
//     a winner. It is the only policy that is symmetric, which makes it the easiest to
//     defend to a regulator asking whether the venue advantaged anybody.
//
//   DecrementAndCancel - the FAIREST and the HARDEST. The smaller of the two quantities is
//     decremented from BOTH orders, no trade is printed, the order that reaches zero is
//     cancelled, and the survivor stays where it is with its quantity reduced. This is
//     CME's "Decrement and Cancel" (policy "N") and it is the fairest because it is the
//     only policy in which neither side is arbitrarily destroyed: the collision removes
//     exactly the overlap and nothing else, so a 1000-lot resting order that meets a 10-lot
//     self-aggressor keeps 990 lots AND its queue position, which under any of the other
//     policies it would have lost entirely or would have forced the aggressor to lose.
//
//     It is the hardest for four separate reasons, all of them visible in the code below:
//       (a) the resting order must be REDUCED IN PLACE, keeping priority, which is step 5's
//           amend machinery reused in a completely different context;
//       (b) the aggressor's quantity is consumed WITHOUT a trade, so "filled" and "gone"
//           stop being the same number and the accounting
//           quantity = filled + self-cancelled + rested + remainder-cancelled
//           has to be maintained and proved;
//       (c) the sweep must continue past the collision when the resting order was the
//           smaller one, which means the loop cannot assume that each iteration either
//           trades or terminates;
//       (d) feasibility for a fill-or-kill order stops being a sum. Under decrement, a
//           quantity that would be eaten by a self-collision is quantity that CANNOT fill,
//           so the read-only pass has to simulate the policy order by order rather than
//           add up level totals.
//
// WHY THE FEASIBILITY PASS HAD TO CHANGE SHAPE (the prediction from step 5, paid)
//
// Step 5's feasible_quantity() summed the cached total of each crossing level: one load per
// level, exact, and provably read-only. The comment there said, in as many words, that
// self-trade prevention would introduce the first per-order reason to skip an order and
// would force the function down to per-order granularity. It does. Under CancelNewest the
// available quantity ends at the first own order; under CancelOldest own orders contribute
// nothing but the walk continues; under DecrementAndCancel own orders CONSUME aggressor
// quantity without contributing fills. None of those three can be expressed as a sum of
// level totals, because the answer now depends on the ORDER of the queue and on the
// aggressor's identity. So the pass became a strict simulation of the sweep that returns
// the quantity that WOULD FILL - still const, still noexcept, still early-exiting, and now
// O(orders crossed) instead of O(levels crossed). That is a real cost, it is the price of
// the semantics, and the honest way to describe the change is "the shortcut was valid
// exactly as long as all resting orders were interchangeable, and they no longer are".
//
// WAS STEP 5's APPROACH WRONG, OR MERELY NARROWER?
//
//   For self-trade prevention: step 5 was WRONG, and this is the first step in the series
//   where that is the answer. Not wrong in the sense of "computes a different number than
//   intended" - step 5 does exactly what its specification says - but wrong in the sense
//   that MATTERS for a venue: an engine that prints a trade between a participant and
//   themselves has published a fact that is illegal in most markets and that no downstream
//   system can correct. It is not a subset of step 6's behaviour that a participant simply
//   could not ask for; it is behaviour that would have to be undone. Contrast every earlier
//   transition: 1->2 and 2->3 were narrower, 3->4 was neither (same semantics, different
//   non-functional scope), 4->5 was narrower with step 4's semantics a proper closed subset
//   of step 5's. Here, step 5's default is preserved ONLY because it has a name now,
//   SelfTradePolicy::None, and is a deliberate per-command choice rather than the absence
//   of a rule. The distinction between "no policy" and "the None policy" is the whole
//   difference between an oversight and a decision.
//
//   For the other three additions: step 5 was merely NARROWER, and precisely so.
//   Sequencing, a named-violation checker and checked arithmetic add no participant-visible
//   matching behaviour at all - a (Limit, Gtc) order still trades identically, which the
//   step-4-equivalence test in this file still asserts. They add observability,
//   diagnosability and a guarantee against a silent arithmetic failure mode. Step 5's
//   answers stay correct; they were simply not defensible, and "correct but undefensible"
//   is a scope statement rather than a bug.
//
// THREAD OWNERSHIP, STATED EXPLICITLY (and repeated at every mutable member below)
//
//   ONE ENGINE PER SHARD. ONE THREAD PER ENGINE. NO SHARED MUTABLE STATE.
//
// Every mutable object in this file - the node pool, the id index, both book sides, the
// per-engine Sequencer, the per-engine accumulators - is owned by exactly one engine
// instance, and that engine instance is touched by exactly one thread for the whole life of
// the process. There is no mutex in this file and there must never be one on the matching
// path, because a mutex on the matching path is a queue, and a queue is a latency
// distribution with a tail that you cannot see in a benchmark and cannot explain to a
// customer. Concretely:
//
//   * A gateway thread parses the wire, validates syntax, and writes commands into a
//     single-producer single-consumer ring per shard. It never touches the book.
//   * The engine thread for shard k pops commands in ring order and applies them. It is the
//     only writer AND the only reader of everything inside its MatchingEngine objects.
//   * Events are written into an outbound ring and drained by a publisher thread. The
//     EventSink reference the engine holds is a handle to that ring; the engine never
//     blocks on it and never allocates for it.
//   * The engine never reads a clock (timestamps arrive stamped on the command) and never
//     allocates after construction. Both are ownership statements as much as latency ones:
//     a clock read and an allocation are both calls into shared, lock-taking machinery.
//   * The SEQUENCER IS PER ENGINE, deliberately. A single global sequencer across shards
//     would be shared mutable state - a contended atomic on the hot path - and would
//     destroy the property that shard k can be replayed alone. So each instrument stream
//     carries its own gapless sequence, and a consumer detects loss per instrument. The
//     cost is that there is no total order across instruments; that is the right trade,
//     because no participant can act on a cross-instrument order they cannot receive
//     atomically anyway.
//   * EngineSet's routing table is immutable after construction: built once, read by all
//     threads, never written. Immutable shared state is not shared MUTABLE state, and that
//     distinction is what makes lock-free routing legal.
//
// WHAT IS DELIBERATELY STILL MISSING (printed again at the end of the run, honestly, as
// remaining scope rather than as a to-do list pretending to be done)
//
//   - Persistence and replay, drop-copy, sessions and auctions, pre-trade risk, market-data
//     publication proper, and high availability. Each is named and sized in the closing
//     paragraph of main(). None of them is started here. An engine that matches correctly
//     is perhaps a third of a venue.
//   - Post-only, stop and iceberg orders, and self-match-limit accounting (as opposed to
//     prevention) remain out of scope for the whole series.
//   - Nothing in this file measures latency, and no latency number appears anywhere in it,
//     because none was measured.
// =============================================================================

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <map>
#include <memory>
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
// SECTION 1: types (reproduced from steps 1 to 5, plus this step's additions).
// =============================================================================
using Price = std::int64_t;
using Quantity = std::uint64_t;
using OrderId = std::uint64_t;
using ClientId = std::uint32_t;
using Timestamp = std::int64_t;

// NEW IN STEP 6, though it has been in the committed type list since step 1: the accumulator
// type for price * quantity sums. 128 bits is not paranoia. A single liquid future at a
// price of 5,000,000 ticks trading 200,000,000 lots in a day is 10^15, which fits; the same
// arithmetic on an instrument quoted in millionths, or a month of days, or a venue-wide
// total, does not. 64 bits is one busy day away from wrapping, and a wrapped notional is a
// regulatory report that is wrong by 2^64.
using Notional = unsigned __int128;

// NEW IN STEP 6: sequence numbers. A separate name from Timestamp because they answer
// different questions - "in what order did this happen" versus "when" - and because a
// venue's sequence numbers must be gapless while its timestamps may repeat.
using SeqNum = std::uint64_t;

// NEW IN STEP 6: instrument identity, for EngineSet.
using InstrumentId = std::uint32_t;

// Indices, not pointers: smaller, relocatable, bounds-checkable, serialisable. The four
// reasons are argued in full in step 4 and are unchanged here.
using NodeIndex = std::uint32_t;
using TickIndex = std::uint32_t;

constexpr OrderId kInvalidOrderId = 0;
constexpr ClientId kInvalidClientId = 0;
constexpr NodeIndex kNullNode = static_cast<NodeIndex>(-1);
constexpr TickIndex kNoTick = static_cast<TickIndex>(-1);
// A sequence number of zero is "not assigned yet", which is why the sequencer starts at 1.
// Zero as a sentinel costs nothing here and makes an unassigned event detectable rather
// than plausible.
constexpr SeqNum kNoSeq = 0;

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

// -----------------------------------------------------------------------------
// CHECKED ARITHMETIC. NEW IN STEP 6.
//
// THE CONTRACT, and it is the whole point: on failure the `out` parameter is left
// UNTOUCHED. Commit on success only. A "checked" add that writes the wrapped value and then
// returns false has not checked anything - it has merely reported, after the fact, that the
// caller's variable is now garbage. Every caller would then have to keep its own copy of
// the previous value, which is exactly the bookkeeping the function was supposed to remove.
// So each function computes into a local, and assigns only when the local is known good.
//
// Implemented on __builtin_*_overflow rather than by hand because the hand-written version
// is where the bugs are: the signed cases have to be written in terms of limits without
// ever performing the operation that would be undefined behaviour, and the compiler
// builtins both get that right and lower to a single instruction plus a flag test. They
// work on unsigned __int128 as well, which a hand-rolled version using <limits> would not
// without a specialisation, since std::numeric_limits<unsigned __int128> is not guaranteed
// to be specialised in a strict -std=c++20 mode.
//
// These are function templates, not overloads on fixed types, so that the SAME code path is
// tested at the uint64 boundary, the int64 boundary and the unsigned __int128 boundary. A
// version that only existed for Quantity would leave the 128-bit accumulation - the only
// place where the arithmetic is genuinely load-bearing - untested.
// -----------------------------------------------------------------------------
template <typename T>
[[nodiscard]] constexpr bool checked_add(T a, T b, T& out) noexcept {
    T tmp{};
    if (__builtin_add_overflow(a, b, &tmp)) {
        return false;  // out deliberately NOT written
    }
    out = tmp;
    return true;
}

template <typename T>
[[nodiscard]] constexpr bool checked_sub(T a, T b, T& out) noexcept {
    T tmp{};
    if (__builtin_sub_overflow(a, b, &tmp)) {
        return false;
    }
    out = tmp;
    return true;
}

template <typename T>
[[nodiscard]] constexpr bool checked_mul(T a, T b, T& out) noexcept {
    T tmp{};
    if (__builtin_mul_overflow(a, b, &tmp)) {
        return false;
    }
    out = tmp;
    return true;
}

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
    Gtc = 0,  // good til canceled: the unfilled remainder rests
    Ioc = 1,  // immediate or cancel: "act, then discard the leftover"
    Fok = 2,  // fill or kill: "check, then act" - a read-only pass BEFORE any mutation
};

[[nodiscard]] constexpr const char* to_string(TimeInForce tif) noexcept {
    switch (tif) {
        case TimeInForce::Gtc: return "Gtc";
        case TimeInForce::Ioc: return "Ioc";
        case TimeInForce::Fok: return "Fok";
    }
    return "??";
}

// NEW IN STEP 6 -------------------------------------------------------------------
//
// The five policies, in the order in which they escalate. Selectable PER COMMAND because
// that is how real venues expose it (CME carries the instruction on the order, Eurex ties
// it to the entity, Nasdaq gives a session default plus a per-order override) and because a
// per-command field is the only version that can be tested exhaustively in one process.
enum class SelfTradePolicy : std::uint8_t {
    // Allow the self-match. Steps 1 to 5 did this without having a name for it.
    None = 0,
    // Cancel the AGGRESSOR's remainder; the resting order keeps its place. The common
    // default, because the resting order earned its queue position.
    CancelNewest = 1,
    // Cancel the RESTING order; the aggressor keeps sweeping past it.
    CancelOldest = 2,
    // Cancel both. Symmetric, maximally discouraging, easiest to defend as impartial.
    CancelBoth = 3,
    // Decrement both by the overlap, cancel whichever reaches zero, print no trade.
    // The fairest and by a distance the hardest; see the header note.
    DecrementAndCancel = 4,
};

[[nodiscard]] constexpr const char* to_string(SelfTradePolicy p) noexcept {
    switch (p) {
        case SelfTradePolicy::None: return "None";
        case SelfTradePolicy::CancelNewest: return "CancelNewest";
        case SelfTradePolicy::CancelOldest: return "CancelOldest";
        case SelfTradePolicy::CancelBoth: return "CancelBoth";
        case SelfTradePolicy::DecrementAndCancel: return "DecrementAndCancel";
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
    FillOrKillInfeasible,       // Fok could not be filled in full: nothing was mutated
    NoLiquidityForMarketOrder,  // market order with an empty opposite side
    AmendIsNoOp,                // amend that changes neither price nor quantity
    // NEW IN STEP 6.
    QuantityOverflow,           // resting this order would overflow a level or side total
    UnknownInstrument,          // EngineSet routing found no engine for the instrument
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
        case Status::QuantityOverflow: return "QuantityOverflow";
        case Status::UnknownInstrument: return "UnknownInstrument";
    }
    return "??";
}

enum class CancelReason : std::uint8_t {
    UserRequest = 0,
    EngineCapacity,
    IocRemainder,
    AmendReplace,
    // NEW IN STEP 6. A distinct reason is mandatory rather than cosmetic: a participant
    // whose order was pulled by self-trade prevention has a BUG (two of their strategies
    // are crossing), and telling them "UserRequest" would send them looking for a cancel
    // they never sent. Compliance also reports on these separately.
    SelfTradePrevention,
};

[[nodiscard]] constexpr const char* to_string(CancelReason r) noexcept {
    switch (r) {
        case CancelReason::UserRequest: return "UserRequest";
        case CancelReason::EngineCapacity: return "EngineCapacity";
        case CancelReason::IocRemainder: return "IocRemainder";
        case CancelReason::AmendReplace: return "AmendReplace";
        case CancelReason::SelfTradePrevention: return "Stp";
    }
    return "??";
}

// NEW IN STEP 6: the named invariant violations.
//
// WHY AN ENUM AND NOT A BOOL. A bool tells the operator that one of two dozen denormalised
// values disagrees with the structure it summarises. That is nearly the same as telling them
// nothing: they still have to bisect the engine by hand, in production, with the book
// already wrong. A named violation plus a location (side, tick, order) turns a three-hour
// investigation into a one-line log message that points at the offending code path. It is
// also what makes the CORRUPTION TESTS below possible at all: a test can only assert that
// the checker detected the right thing if the checker says what it detected.
//
// WHY NOT A STRING. The checker runs in a debug build after every command in the
// differential session, and it may be compiled into production behind a flag for a canary
// shard. Returning an enum plus three integers is a trivially copyable 16-byte struct with
// no allocation; a std::string return would allocate on the path whose entire job is to be
// safe to run often. to_string() gives the human-readable form at the log site, where an
// allocation is free.
//
// THE ORDER OF THIS ENUM IS THE ORDER THE CHECKS RUN IN, and that is load-bearing: the
// checker returns the FIRST violation it finds, so each corruption test below must break
// exactly one invariant in a way that no earlier check would notice. Working that out for
// every case is most of the work of writing the corruption tests, and it is also how you
// discover which invariants IMPLY which - see NavigationInconsistent's absence, argued at
// FlatBookSide::navigation_matches_occupancy().
enum class Invariant : std::uint8_t {
    None = 0,
    // ---- per side: the occupancy bitmap ----
    BitmapSummaryStale,       // a level-1 summary bit disagrees with its level-0 word
    BitmapOccupancyMismatch,  // the bitmap and the level's emptiness disagree
    // ---- per side: level contents ----
    EmptyLevelNotClean,   // an empty level still carries a tail, a total or a count
    DeadNodeInQueue,      // a node in a live queue is not marked live
    ZeroQuantityResting,  // a resting order with zero remaining quantity: a phantom
    NodeSideMismatch,     // the node disagrees with the side that holds it
    NodeTickMismatch,     // the node disagrees with the level that holds it
    QueueLinkBroken,      // prev/next do not agree in both directions
    QueueTailMismatch,    // the level's tail is not the last node of its queue
    LevelTotalMismatch,   // the level total is not the sum of its queue
    LevelCountMismatch,   // the level count is not the length of its queue
    // ---- per side: aggregates ----
    SideTotalMismatch,       // the side total is not the sum of its levels
    SideOrderCountMismatch,  // the side order count is not the sum of its levels
    CachedBestTickWrong,     // the cached best tick is not what a fresh search finds
    // ---- the node pool ----
    FreeListCorrupt,           // out of range, or a cycle
    FreeListHoldsLiveNode,     // the free list and the live nodes are not disjoint
    FreeListCountMismatch,     // free_count does not match the length of the free list
    PoolLiveFlagCountMismatch, // the live flags do not match capacity minus free
    // ---- the id index ----
    IndexProbeChainBroken,  // an entry is not reachable by probing from its home bucket
    IndexSizeMismatch,      // the occupied slot count is not the recorded size
    IndexMissingLiveOrder,  // a live order is not in the index at all
    IndexPointsToWrongNode, // the index maps an id to a different node than the one holding it
    IndexPointsToDeadNode,  // an index entry points at a node that is not live with that id
    // ---- cross-structure ----
    LiveOrderCountMismatch,  // the pool's live count is not the book's live count
    // AccumulatorOverflowed is checked BEFORE QuantityNotConserved, and deliberately: a
    // checked accumulation that failed left its accumulator UNTOUCHED, so the conservation
    // identity is then guaranteed to fail too. Reporting the poisoning first names the cause
    // instead of the symptom, and the corruption tests below prove that ordering.
    AccumulatorOverflowed,   // a checked accumulation failed: the statistics are poisoned
    QuantityNotConserved,    // entered - filled - removed is not what is resting
    BookCrossed,             // the best bid is at or above the best ask
};

[[nodiscard]] constexpr const char* to_string(Invariant v) noexcept {
    switch (v) {
        case Invariant::None: return "None";
        case Invariant::BitmapSummaryStale: return "BitmapSummaryStale";
        case Invariant::BitmapOccupancyMismatch: return "BitmapOccupancyMismatch";
        case Invariant::EmptyLevelNotClean: return "EmptyLevelNotClean";
        case Invariant::DeadNodeInQueue: return "DeadNodeInQueue";
        case Invariant::ZeroQuantityResting: return "ZeroQuantityResting";
        case Invariant::NodeSideMismatch: return "NodeSideMismatch";
        case Invariant::NodeTickMismatch: return "NodeTickMismatch";
        case Invariant::QueueLinkBroken: return "QueueLinkBroken";
        case Invariant::QueueTailMismatch: return "QueueTailMismatch";
        case Invariant::LevelTotalMismatch: return "LevelTotalMismatch";
        case Invariant::LevelCountMismatch: return "LevelCountMismatch";
        case Invariant::SideTotalMismatch: return "SideTotalMismatch";
        case Invariant::SideOrderCountMismatch: return "SideOrderCountMismatch";
        case Invariant::CachedBestTickWrong: return "CachedBestTickWrong";
        case Invariant::FreeListCorrupt: return "FreeListCorrupt";
        case Invariant::FreeListHoldsLiveNode: return "FreeListHoldsLiveNode";
        case Invariant::FreeListCountMismatch: return "FreeListCountMismatch";
        case Invariant::PoolLiveFlagCountMismatch: return "PoolLiveFlagCountMismatch";
        case Invariant::IndexProbeChainBroken: return "IndexProbeChainBroken";
        case Invariant::IndexSizeMismatch: return "IndexSizeMismatch";
        case Invariant::IndexMissingLiveOrder: return "IndexMissingLiveOrder";
        case Invariant::IndexPointsToWrongNode: return "IndexPointsToWrongNode";
        case Invariant::IndexPointsToDeadNode: return "IndexPointsToDeadNode";
        case Invariant::LiveOrderCountMismatch: return "LiveOrderCountMismatch";
        case Invariant::AccumulatorOverflowed: return "AccumulatorOverflowed";
        case Invariant::QuantityNotConserved: return "QuantityNotConserved";
        case Invariant::BookCrossed: return "BookCrossed";
    }
    return "??";
}

// The checker's return value: the violation plus enough location to act on it. Trivially
// copyable, 24 bytes, no allocation - so it is safe to call after every command.
struct Violation {
    Invariant code = Invariant::None;
    Side side = Side::Buy;
    TickIndex tick = kNoTick;
    OrderId order = kInvalidOrderId;
    NodeIndex node = kNullNode;

    [[nodiscard]] bool clean() const noexcept { return code == Invariant::None; }
};

struct NewOrder {
    OrderId id = kInvalidOrderId;
    ClientId client = kInvalidClientId;
    Side side = Side::Buy;
    OrderType type = OrderType::Limit;
    TimeInForce tif = TimeInForce::Gtc;
    Price limit_price = 0;  // ignored when type == Market
    Quantity quantity = 0;
    std::uint32_t protection_ticks = 0;  // market orders only
    // NEW IN STEP 6. Defaulted to None so that every step 1 to 5 call site in this file
    // means exactly what it meant before, which is what keeps the step-4-equivalence test
    // meaningful. That default is a DELIBERATE choice for this study file and the WRONG
    // default for a venue, where the safe default is CancelNewest and None must be an
    // explicit, entitled, audited opt-in. Said out loud here rather than discovered later.
    SelfTradePolicy stp = SelfTradePolicy::None;
    Timestamp ts = 0;
};

struct AmendOrder {
    OrderId id = kInvalidOrderId;
    ClientId client = kInvalidClientId;
    Price new_price = 0;
    // The new REMAINING quantity, not the new original quantity. The full argument for that
    // convention is in step 5; the short version is that "new original quantity" is
    // ambiguous for an order that has already partially filled, and real venues disagree
    // about which way to resolve it.
    Quantity new_quantity = 0;
    // NEW IN STEP 6, and not optional: an amend that reprices ACROSS the spread re-enters
    // through the ordinary aggressive path, so it can meet the participant's own resting
    // orders. Without this field the losing-priority branch would be a self-trade prevention
    // hole big enough to drive a strategy through - amend into your own book and the rule
    // does not apply. Same default and same warning as NewOrder::stp.
    SelfTradePolicy stp = SelfTradePolicy::None;
    Timestamp ts = 0;
};

// =============================================================================
// SECTION 2: the sequencer, events, and the sink.
//
// EVENT FRAMING PER COMMAND, unchanged from step 3 and extended twice:
//   per-level Trade events, then ONE coalesced absolute LevelUpdate per touched level,
//   then the self-trade-prevention cancel of the aggressor's own quantity if any, then the
//   remainder's rest-or-cancel, then EXACTLY ONE terminal event.
// The terminal event is OrderAccepted or OrderRejected for an order entry, OrderCanceled or
// OrderRejected for a cancel, and OrderAmended or OrderRejected for an amend.
// =============================================================================

// -----------------------------------------------------------------------------
// THE SEQUENCER. NEW IN STEP 6.
//
// Starts at 1, never repeats, never skips. One instance per engine - see the thread
// ownership note at the top of the file for why a global sequencer would be both a
// contended atomic and a replayability bug.
//
// WHY ASSIGNMENT MUST HAPPEN AS LATE AS POSSIBLE, which is the single most important
// sentence in this section:
//
//   A consumer of an event stream detects loss by watching for a GAP. That is the only
//   mechanism it has - it cannot ask, it cannot wait, and on a multicast feed it cannot even
//   know how many events it should have seen. So a sequence number that is allocated and
//   then not published is indistinguishable, downstream, from a message that was lost in the
//   network. The consumer will stop, request a retransmission that does not exist, or fail
//   over to a backup feed that has the same hole.
//
//   That rules out the obvious implementation: "take a number when the command arrives".
//   Commands are rejected all the time - unknown order id, off-grid price, an infeasible
//   Fok, an unknown instrument - and a rejected command that had already burned a number
//   would punch a hole in the published stream. It also rules out "take a number per
//   command and a sub-number per event", which trades one hole for a two-dimensional
//   sequence space that every consumer then has to implement correctly.
//
//   So: NOTHING is allocated until an event is actually about to be handed to the sink. The
//   first event of a command allocates the number that becomes that command's cause_seq;
//   every later event of the same command allocates its own seq and repeats that cause_seq.
//   A command that publishes nothing at all consumes nothing at all - which is exactly what
//   EngineSet does for an unknown instrument, and it is asserted below.
//
// WHY cause_seq AT ALL, when the events of a command are contiguous. Because contiguity is
// an accident of this implementation, not a contract: the moment a venue interleaves an
// unsolicited event (a mass-cancel on disconnect, an end-of-session purge, a risk-triggered
// pull) the "just look at the neighbours" heuristic breaks. cause_seq makes causality
// explicit and machine-checkable, which is what a regulator's question - "show me every
// event caused by command 41,209" - actually needs. It also lets a drop-copy consumer
// reconstruct per-command atomicity without parsing the semantics of each event kind.
// -----------------------------------------------------------------------------
class Sequencer {
public:
    // The next number that assign() will return. Reading it is how the publishing wrapper
    // learns a command's cause_seq WITHOUT consuming anything - the number is still
    // unallocated until the very next line assigns it.
    [[nodiscard]] SeqNum peek() const noexcept { return next_; }

    [[nodiscard]] SeqNum assign() noexcept { return next_++; }

    // How many numbers have ever been handed out. Used by the tests to prove that a rejected
    // command consumed exactly one and an unrouted command consumed exactly zero.
    [[nodiscard]] SeqNum issued() const noexcept { return next_ - 1; }

private:
    // Owned by the engine that owns this sequencer, which is owned by one thread. No atomic,
    // deliberately: an atomic here would be a shared-state admission.
    SeqNum next_ = 1;
};

enum class EventKind : std::uint8_t {
    OrderAccepted = 0,
    OrderRejected,
    OrderCanceled,
    OrderAmended,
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
    // NEW IN STEP 6. seq is this event's own number; cause_seq is the number of the first
    // event published by the command that caused it, which is that command's identity in the
    // stream. For the first event of a command they are equal, and that is not a bug: the
    // command's identity IS the first number it caused to be published, because assigning
    // one earlier would have risked a gap.
    SeqNum seq = kNoSeq;
    SeqNum cause_seq = kNoSeq;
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
    // multiplicity of events - and not merely their contents. Deliberately IDENTICAL in
    // format to step 5's, sequence numbers excluded, so that every expected trace string
    // reproduced from step 5 still means exactly what it meant there. Sequence numbers get
    // their own trace below rather than being smuggled into this one; a format change here
    // would have silently invalidated eight reproduced assertions.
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

    // NEW IN STEP 6: the sequence framing as one line, "seq/cause_seq" per event in
    // publication order. A separate trace because it answers a different question, and
    // because asserting an exact string here is the only way to prove the LATE-assignment
    // rule: the numbers themselves are the behaviour under test.
    [[nodiscard]] std::string seq_trace() const {
        std::string out;
        for (const Event& e : events) {
            if (!out.empty()) {
                out += " ";
            }
            out += std::to_string(e.seq);
            out += "/";
            out += std::to_string(e.cause_seq);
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
// =============================================================================
class TickRange {
public:
    TickRange(Price base_price, Price tick_size, std::uint32_t tick_count)
        : base_(base_price), tick_(tick_size), count_(tick_count) {
        // A CONFIGURATION error detected at startup, not a per-command outcome. Nothing on
        // the hot path can reach it, so aborting here costs nothing and makes the invalid
        // object unrepresentable.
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
// NEW IN STEP 6: two corruption hooks at the bottom. They exist ONLY so that the corruption
// tests can prove the invariant checker detects a stale summary bit and a bitmap that
// disagrees with the levels. They are named corrupt_* so that no reader and no reviewer can
// mistake them for API, and each one is called by exactly one test. The alternative -
// friending a test class, or #ifdef-ing them out - was rejected: a hook that is compiled out
// of the build you actually ship is a hook whose behaviour you have never verified in that
// build, and a `friend` declaration hides the same power behind a keyword instead of a name.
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
        // is a silent bug: correct answers, slowly, degrading over time.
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

    // Re-derive the summary from level 0 and compare, plus the tail-mask check that catches
    // a bit set past the end of the band. Returns a NAMED violation now rather than a bool.
    [[nodiscard]] Invariant check() const noexcept {
        for (std::size_t w = 0; w < l0_.size(); ++w) {
            const bool summary_bit = (l1_[w / 64] & (1ull << (w % 64))) != 0;
            if (summary_bit != (l0_[w] != 0)) {
                return Invariant::BitmapSummaryStale;
            }
        }
        if (bit_count_ % 64 != 0 && !l0_.empty()) {
            const std::uint64_t tail_mask = ~0ull << (bit_count_ % 64);
            if ((l0_[(bit_count_ - 1) / 64] & tail_mask) != 0) {
                return Invariant::BitmapSummaryStale;
            }
        }
        return Invariant::None;
    }

    // The step 5 spelling, kept so that every step 5 assertion still compiles and still
    // means what it meant. It is now a thin wrapper over the NAMED result: the name is
    // strictly more information, and throwing it away at the call site is the caller's
    // choice rather than the checker's limitation.
    [[nodiscard]] bool audit() const { return check() == Invariant::None; }

    // ---- corruption hooks: TEST ONLY. See the class comment. ----
    // Set a summary bit for a level-0 word that is empty. Breaks the summary invariant
    // WITHOUT touching level 0, so no other check can see it first.
    void corrupt_set_summary_bit(std::uint32_t word_index) noexcept {
        l1_[word_index / 64] |= (1ull << (word_index % 64));
    }
    // Clear one level-0 bit without touching the summary. Safe to use only on a word that
    // keeps other bits set, or the summary check fires first instead of the intended one.
    void corrupt_clear_level0_bit(TickIndex i) noexcept {
        l0_[i / 64] &= ~(1ull << (i % 64));
    }

private:
    std::uint32_t bit_count_;
    std::vector<std::uint64_t> l0_;
    std::vector<std::uint64_t> l1_;
};

// =============================================================================
// SECTION 5: the order node and the NodePool (reproduced, plus named-violation checking).
//
// Intrusive links inside the order record: no allocation to link or unlink, one cache line
// per order instead of two, and O(1) removal from anywhere given only the index. A
// fixed-capacity pool with the free list threaded through the unused nodes' `next` field,
// which costs zero extra memory because that field is meaningless while a node is free.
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

    // The four pool invariants, in the order that makes each independently detectable:
    // structural integrity of the list, DISJOINTNESS from the live nodes, the free count,
    // and finally the live flags. Disjointness is the one that matters most and the one a
    // bool audit hid: a node on the free list AND in a queue will be handed to a second
    // order while the first is still trading against it, and the resulting book is not
    // wrong in a way anyone can reconstruct.
    [[nodiscard]] Violation check() const {
        Violation bad;
        std::uint32_t seen = 0;
        std::vector<bool> visited(nodes_.size(), false);
        NodeIndex cursor = free_head_;
        while (cursor != kNullNode) {
            if (cursor >= nodes_.size() || visited[cursor]) {
                bad.code = Invariant::FreeListCorrupt;  // out of range, or a cycle
                bad.node = cursor;
                return bad;
            }
            if (nodes_[cursor].live) {
                bad.code = Invariant::FreeListHoldsLiveNode;
                bad.node = cursor;
                bad.order = nodes_[cursor].id;
                return bad;
            }
            visited[cursor] = true;
            ++seen;
            if (seen > nodes_.size()) {
                bad.code = Invariant::FreeListCorrupt;
                return bad;
            }
            cursor = nodes_[cursor].next;
        }
        if (seen != free_count_) {
            bad.code = Invariant::FreeListCountMismatch;
            return bad;
        }
        std::uint32_t live = 0;
        for (const OrderNode& node : nodes_) {
            if (node.live) {
                ++live;
            }
        }
        if (live != live_count()) {
            bad.code = Invariant::PoolLiveFlagCountMismatch;
            return bad;
        }
        return bad;
    }

    // The step 5 spelling, preserved: see the note on LevelBitmap::audit().
    [[nodiscard]] bool audit() const { return check().clean(); }

    // ---- corruption hooks: TEST ONLY ----
    // Make the free list eat its own tail.
    void corrupt_cycle_free_list() noexcept {
        if (free_head_ != kNullNode) {
            nodes_[free_head_].next = free_head_;
        }
    }
    // Push a node onto the free list while leaving it marked live: the disjointness break.
    // The count is bumped too, so that the count check cannot fire first and mask it.
    void corrupt_push_onto_free_list(NodeIndex index) noexcept {
        nodes_[index].next = free_head_;
        free_head_ = index;
        ++free_count_;
    }
    // Claim one more free node than the list actually contains.
    void corrupt_bump_free_count() noexcept { ++free_count_; }
    // Unlink the free head and drop it on the floor: still not live, no longer free. The
    // list and free_count_ stay consistent with each other, so only the live-flag count can
    // notice - which is precisely the invariant this proves.
    void corrupt_orphan_free_head() noexcept {
        if (free_head_ != kNullNode) {
            free_head_ = nodes_[free_head_].next;
            --free_count_;
        }
    }
    // Take a node the honest way but leave it out of every queue and out of the index.
    [[nodiscard]] NodeIndex corrupt_allocate_unlinked() noexcept { return allocate(); }

private:
    // Owned by one engine, therefore by one thread. No synchronisation, by design.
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
// NEW IN STEP 6: slot inspection (slot_count / slot_occupied / slot_id / slot_node) so that
// the invariant checker can walk the table in the OTHER direction - from every entry to the
// node it claims - and prove the mapping is a bijection with the live orders. Step 5's audit
// only checked that entries were reachable, which cannot catch an entry pointing at a
// released node.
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

    [[nodiscard]] bool slot_occupied(std::uint32_t i) const noexcept { return slots_[i].occupied; }
    [[nodiscard]] OrderId slot_id(std::uint32_t i) const noexcept { return slots_[i].id; }
    [[nodiscard]] NodeIndex slot_node(std::uint32_t i) const noexcept { return slots_[i].node; }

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

    // Reachability FIRST, then the count. That order is not arbitrary: a corrupted slot
    // written outside any probe chain breaks reachability and also inflates the occupied
    // count, so checking the count first would report the less specific of the two.
    [[nodiscard]] Invariant check() const {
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
                return Invariant::IndexProbeChainBroken;
            }
        }
        if (occupied != size_) {
            return Invariant::IndexSizeMismatch;
        }
        return Invariant::None;
    }

    // The step 5 spelling, preserved: see the note on LevelBitmap::audit().
    [[nodiscard]] bool audit() const { return check() == Invariant::None; }

    // ---- corruption hooks: TEST ONLY ----
    // Write an entry at a slot chosen by the caller, bypassing probing. Used to place an
    // entry outside its own probe chain.
    void corrupt_write_slot(std::uint32_t slot, OrderId id, NodeIndex node) noexcept {
        slots_[slot].occupied = true;
        slots_[slot].id = id;
        slots_[slot].node = node;
    }
    // Claim one more entry than the table holds.
    void corrupt_bump_size() noexcept { ++size_; }
    // Repoint an existing id at a different node, keeping the table structurally perfect.
    void corrupt_repoint(OrderId id, NodeIndex node) noexcept {
        std::uint32_t i = bucket_of(id);
        while (slots_[i].occupied) {
            if (slots_[i].id == id) {
                slots_[i].node = node;
                return;
            }
            i = (i + 1) & mask_;
        }
    }
    // A structurally correct insert, used to point a fresh id at a node that is not live.
    void corrupt_insert(OrderId id, NodeIndex node) noexcept {
        std::uint32_t i = bucket_of(id);
        while (slots_[i].occupied) {
            i = (i + 1) & mask_;
        }
        slots_[i].occupied = true;
        slots_[i].id = id;
        slots_[i].node = node;
        ++size_;
    }
    // A structurally correct erase of a live order's entry.
    void corrupt_erase(OrderId id) noexcept { (void)erase(id); }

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

    // Owned by one engine, therefore by one thread.
    std::vector<Slot> slots_;
    std::uint32_t mask_ = 0;
    std::uint32_t size_ = 0;
};

// =============================================================================
// SECTION 7: the flat book side (reproduced from step 5, plus named-violation checking).
//
// A Level is 24 bytes: head index, tail index, total quantity, order count. Head AND tail
// are stored because fills happen at the head and new orders join at the tail, and both must
// be O(1).
//
// Carried over from step 5 and still load-bearing in step 6:
//   reduce(node, delta)   - shrink a resting order IN PLACE without unlinking it. This one
//                           method is the entire mechanical content of "amend retains queue
//                           priority", and NEW IN STEP 6 it is also the entire mechanical
//                           content of the decrement half of DecrementAndCancel.
//   next_worse_tick(tick) - the next occupied level further from the touch, for the
//                           read-only feasibility pass, which must walk crossing liquidity
//                           without consuming it and therefore cannot use fill_best().
//
// WHAT IS NEW IN STEP 6 HERE:
//   check()                        - returns a NAMED Violation instead of a bool.
//   navigation_matches_occupancy() - the walk property, split out of the old audit; see the
//                                    argument at its definition for why it is deliberately
//                                    NOT one of the named invariants.
//   would_overflow_on_rest()       - the level-total and side-total overflow guard, so the
//                                    engine can reject before mutating rather than after.
//   corrupt_*                      - the hooks the corruption tests need.
//
// THREAD OWNERSHIP: one FlatBookSide belongs to one MatchingEngine, which belongs to one
// thread. Nothing here is atomic, nothing here is locked, and that is the design, not an
// omission - see the header comment.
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

    // The next occupied level WORSE than `tick` for this side: lower for a bid, higher for
    // an ask. kNoTick when there is none.
    //
    // The underflow guard is not decoration. On the bid side, highest_at_or_below(tick - 1)
    // with tick == 0 wraps to 0xFFFFFFFF, which the bitmap clamps back to the TOP of the
    // band, so the walk would jump from the worst bid to the BEST bid and count the same
    // liquidity twice in a loop that never terminates.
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

    // NEW IN STEP 6. Would adding `quantity` at `tick` overflow either the level total or
    // the side total? Asked BEFORE any mutation, because the alternative - rest the order,
    // discover the wrap, then try to undo it - means the wrapped value has already been
    // published in a LevelUpdate. Both accumulators are Quantity (uint64), and both are
    // checked: a level total can only overflow if the side total does, but they are checked
    // separately anyway because the implication is a property of TODAY's types, and someone
    // will eventually make one of them narrower.
    [[nodiscard]] bool would_overflow_on_rest(TickIndex tick, Quantity quantity) const noexcept {
        Quantity scratch = 0;
        if (!checked_add<Quantity>(levels_[tick].total_quantity, quantity, scratch)) {
            return true;
        }
        return !checked_add<Quantity>(total_quantity_, quantity, scratch);
        // NOT checked here: the level's uint32 order_count. It cannot overflow before the
        // pool does, because the pool's capacity is a uint32 and every counted order holds a
        // pool node. A defensive branch for it would be a branch no test could ever reach,
        // which this series treats as worse than no branch at all.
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

    // Shrink a resting order in place by `delta`, keeping its queue position.
    //
    // delta == remaining is REFUSED rather than treated as a cancel: an order with zero
    // remaining resting in the book is a phantom that the checker rejects (ZeroQuantityResting)
    // and that no downstream consumer can interpret. Both callers - amend-decrease and the
    // decrement half of DecrementAndCancel - handle the "reaches zero" case by removing the
    // order outright, so this is the structural backstop rather than the normal path.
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
        // list IS the definition of "priority retained".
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

    // -------------------------------------------------------------------------
    // NEW IN STEP 6: the per-side half of the invariant checker.
    //
    // Re-derive EVERYTHING denormalised - level totals and counts, side aggregates, the
    // occupancy bitmap, the cached best tick, and the queue structure in BOTH directions -
    // and name the first thing that disagrees, with its location.
    //
    // The check ORDER matters and follows the Invariant enum: bitmap, then per-level queue
    // walk, then side aggregates, then the cached best tick. The reason is that a corruption
    // low in the stack usually shows up as several violations at once, and the operator
    // wants the MOST SPECIFIC one. Clearing a level-0 occupancy bit, for instance, breaks
    // both BitmapSummaryStale (if it emptied the word) and BitmapOccupancyMismatch; the
    // corruption tests below are written to isolate one at a time, which is the part that
    // proves the ordering is what this comment claims.
    // -------------------------------------------------------------------------
    [[nodiscard]] Violation check() const {
        Violation bad;
        bad.side = side_;

        const Invariant bitmap_result = occupancy_.check();
        if (bitmap_result != Invariant::None) {
            bad.code = bitmap_result;
            return bad;
        }

        Quantity total = 0;
        std::size_t orders = 0;
        for (TickIndex tick = 0; tick < range_.tick_count(); ++tick) {
            const Level& level = levels_[tick];
            bad.tick = tick;
            if (occupancy_.test(tick) != !level.empty()) {
                bad.code = Invariant::BitmapOccupancyMismatch;
                return bad;
            }
            if (level.empty()) {
                if (level.tail != kNullNode || level.total_quantity != 0 ||
                    level.order_count != 0) {
                    bad.code = Invariant::EmptyLevelNotClean;
                    return bad;
                }
                continue;
            }
            Quantity level_total = 0;
            std::uint32_t count = 0;
            NodeIndex cursor = level.head;
            NodeIndex previous = kNullNode;
            while (cursor != kNullNode) {
                const OrderNode& node = pool_[cursor];
                bad.node = cursor;
                bad.order = node.id;
                if (!node.live) {
                    bad.code = Invariant::DeadNodeInQueue;
                    return bad;
                }
                if (node.remaining == 0) {
                    bad.code = Invariant::ZeroQuantityResting;
                    return bad;
                }
                if (node.side != side_) {
                    bad.code = Invariant::NodeSideMismatch;
                    return bad;
                }
                if (node.tick != tick) {
                    bad.code = Invariant::NodeTickMismatch;
                    return bad;
                }
                if (node.prev != previous) {
                    bad.code = Invariant::QueueLinkBroken;
                    return bad;
                }
                level_total += node.remaining;
                ++count;
                if (count > pool_.capacity()) {
                    bad.code = Invariant::QueueLinkBroken;  // a cycle in the list
                    return bad;
                }
                previous = cursor;
                cursor = node.next;
            }
            bad.node = kNullNode;
            bad.order = kInvalidOrderId;
            if (previous != level.tail) {
                bad.code = Invariant::QueueTailMismatch;
                return bad;
            }
            if (level_total != level.total_quantity) {
                bad.code = Invariant::LevelTotalMismatch;
                return bad;
            }
            if (count != level.order_count) {
                bad.code = Invariant::LevelCountMismatch;
                return bad;
            }
            total += level_total;
            orders += count;
        }
        bad.tick = kNoTick;
        if (total != total_quantity_) {
            bad.code = Invariant::SideTotalMismatch;
            return bad;
        }
        if (orders != live_orders_) {
            bad.code = Invariant::SideOrderCountMismatch;
            return bad;
        }
        if (best_tick_ != search_best_tick()) {
            bad.code = Invariant::CachedBestTickWrong;
            bad.tick = best_tick_;
            return bad;
        }
        return bad;
    }

    // -------------------------------------------------------------------------
    // The worse-tick walk must visit exactly the occupied levels, strictly monotonically,
    // starting from the touch. Carried over from step 5's audit, where it was one of the
    // return-false branches.
    //
    // WHY THIS IS NOT A NAMED INVARIANT, which is worth saying out loud because a reader
    // will ask. Every other named violation is a statement about the ENGINE'S STATE, and
    // each one can be produced by a minimal corruption of that state - which is what makes
    // the corruption tests possible. This one is a statement about the CODE: given a
    // bitmap that agrees with the levels and a correct cached best tick, the walk visiting
    // exactly the occupied levels in order is a property of LevelBitmap's scan logic, and
    // there is no minimal state corruption that breaks it WITHOUT first breaking either
    // BitmapOccupancyMismatch or CachedBestTickWrong - which the checker reports first, and
    // more usefully.
    //
    // Adding a NavigationInconsistent code would therefore have given us an enumerator that
    // no corruption test could reach in isolation, which is exactly the "unprovable feature"
    // that the conventions for this series forbid. So the property keeps its own predicate,
    // gets its own dedicated test, and is asserted after every command of the randomised
    // differential session - where a genuine bitmap-scan bug at a band edge would show up as
    // this predicate failing while check() stays clean.
    // -------------------------------------------------------------------------
    [[nodiscard]] bool navigation_matches_occupancy() const {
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
        return walked == occupied_levels;
    }

    // Kept so that every assertion reproduced from step 5 still reads the way it did there.
    [[nodiscard]] bool audit() const { return check().clean() && navigation_matches_occupancy(); }

    // ---- corruption hooks: TEST ONLY. Each is called by exactly one corruption test. ----
    void corrupt_set_bitmap_summary_bit(std::uint32_t word_index) noexcept {
        occupancy_.corrupt_set_summary_bit(word_index);
    }
    void corrupt_clear_bitmap_bit(TickIndex tick) noexcept {
        occupancy_.corrupt_clear_level0_bit(tick);
    }
    void corrupt_level_total(TickIndex tick, Quantity delta) noexcept {
        levels_[tick].total_quantity += delta;
    }
    void corrupt_level_count(TickIndex tick, std::uint32_t delta) noexcept {
        levels_[tick].order_count += delta;
    }
    void corrupt_level_tail(TickIndex tick, NodeIndex tail) noexcept { levels_[tick].tail = tail; }
    void corrupt_side_total(Quantity delta) noexcept { total_quantity_ += delta; }
    void corrupt_side_order_count(std::size_t delta) noexcept { live_orders_ += delta; }
    void corrupt_best_tick(TickIndex tick) noexcept { best_tick_ = tick; }
    // Mutable access to a queued node, so a test can break a field the honest API protects.
    [[nodiscard]] OrderNode& corrupt_node(NodeIndex index) noexcept { return pool_[index]; }
    [[nodiscard]] NodeIndex corrupt_head(TickIndex tick) const noexcept {
        return levels_[tick].head;
    }
    // Rest a node without any of the engine's bookkeeping, for the crossed-book test.
    void corrupt_rest(TickIndex tick, NodeIndex node) noexcept { rest(tick, node); }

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
// SECTION 8: the engine. Same structures and same matching semantics as step 5, plus the
// four things that make it defensible: self-trade prevention, sequencing, a named invariant
// checker, and checked arithmetic.
//
// THREAD OWNERSHIP, stated once, completely, because every claim below depends on it:
//
//   ONE ENGINE PER SHARD. ONE THREAD PER ENGINE. NO SHARED MUTABLE STATE.
//
//   Everything a MatchingEngine owns - the node pool, the id index, both book sides, the
//   sequencer, the ledger accumulators, the sink reference - is reachable from exactly one
//   thread, and no other thread reads or writes any of it. There is no mutex, no atomic and
//   no volatile in this file, and adding one would be a design regression rather than a
//   hardening: a lock on the matching path is a queue, and a queue is a latency distribution
//   with a tail that you do not control.
//
//   Commands reach the engine thread through a single-producer single-consumer ring written
//   by ONE gateway thread; events leave through the sink into another such ring, drained by
//   a publisher thread. The rings are the only cross-thread objects in the system, and they
//   are the only place a memory ordering argument is needed. Ownership of a command's memory
//   transfers with the ring slot; the engine never shares a pointer back.
//
//   The engine never calls a clock (timestamps arrive stamped by the gateway, which is also
//   what makes replay possible), never allocates after construction, never throws, and never
//   blocks. Instruments are partitioned across engines by EngineSet, which means two
//   instruments never contend and one instrument is never processed by two threads - so the
//   sequencer needs no atomic, and per-instrument determinism is structural rather than
//   promised.
//
//   WHY NOT ONE GLOBAL SEQUENCER ACROSS SHARDS. It would be a contended atomic on every
//   published event, and worse, it would make each shard's output depend on the interleaving
//   of the others - so a replay of one instrument would no longer reproduce its numbers, and
//   determinism is precisely what step 6 exists to defend. Per-engine sequence spaces are
//   independent, which is what a consumer of one instrument's feed actually wants.
//
// THE STRUCTURAL CHANGE CARRIED OVER FROM STEP 5: sweep() and apply_aggressive() are
// separate functions because amend's lose-priority path must re-enter through EXACTLY the
// code a new order takes, including the sweep and now including self-trade prevention.
// =============================================================================
class MatchingEngine {
public:
    MatchingEngine(const TickRange& range, std::uint32_t order_capacity, EventSink& sink,
                   std::uint32_t max_protection_ticks = 10)
        : range_(range), pool_(order_capacity), index_(order_capacity),
          bids_(Side::Buy, range, pool_), asks_(Side::Sell, range, pool_), sink_(sink),
          max_protection_ticks_(max_protection_ticks) {
        if (max_protection_ticks_ >= range.tick_count()) {
            std::printf("FATAL: max_protection_ticks must be < tick_count\n");
            std::abort();
        }
        // NEW IN STEP 6, and a real restriction rather than a formality: the traded-notional
        // accumulator is UNSIGNED 128-bit, so a negative price would have to be either
        // rejected here or mis-accumulated later. Negative prices genuinely exist - calendar
        // spreads, some power and gas contracts - and a venue that lists them must accumulate
        // a SIGNED notional. Refusing the configuration at startup is the honest version of
        // "this engine does not support that", and it keeps the per-trade accumulation
        // branch-free on the hot path.
        if (range.base_price() < 0) {
            std::printf("FATAL: negative prices need a signed notional accumulator\n");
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

    // NEW IN STEP 6: the observable half of the ledger and the sequencer, so that the tests
    // can assert on them instead of trusting a comment.
    [[nodiscard]] SeqNum sequence_issued() const noexcept { return sequencer_.issued(); }
    [[nodiscard]] SeqNum next_sequence() const noexcept { return sequencer_.peek(); }
    [[nodiscard]] Notional traded_notional() const noexcept { return traded_notional_; }
    [[nodiscard]] Notional entered_quantity() const noexcept { return entered_; }
    [[nodiscard]] Notional filled_quantity() const noexcept { return filled_; }
    [[nodiscard]] Notional removed_quantity() const noexcept { return removed_; }
    [[nodiscard]] bool accumulator_overflow() const noexcept { return accumulator_overflow_; }

    // -------------------------------------------------------------------------
    // THE READ-ONLY FEASIBILITY PASS, now self-trade aware.
    //
    // `const` and `noexcept` are load-bearing, not decorative: `const` is the compiler
    // CHECKING the property the whole Fok design rests on - answering the question cannot
    // change the answer. A maintainer who "optimises" this into consuming as it goes breaks
    // the build rather than the market.
    //
    // WHY THE SHAPE HAD TO CHANGE IN STEP 6, which step 5 predicted in this exact comment:
    // with no per-order reason to skip an order, the sum of the crossing levels' CACHED
    // TOTALS is the available liquidity, at one load per level. Self-trade prevention
    // introduces the first per-order reason to skip - a resting order belonging to the
    // aggressor contributes nothing, or contributes a decrement, depending on policy - so
    // under any policy other than None this must descend to per-ORDER granularity. That is a
    // genuine cost: O(orders crossed) instead of O(levels crossed). It is unavoidable, and
    // saying so is more useful than hiding it: the policy chosen by the participant changes
    // the complexity class of their own Fok validation.
    //
    // TWO RETURN CONVENTIONS, and the difference is deliberate:
    //   policy == None : the step 5 behaviour, byte for byte - whole level totals summed
    //                    until the running total covers `needed`, so the answer may EXCEED
    //                    `needed` (asking for 12 into levels of 10 and 20 returns 30). That
    //                    is the proof the walk stopped early rather than a bug, and step 5's
    //                    assertions on those exact numbers are reproduced unchanged.
    //   otherwise      : the quantity that would ACTUALLY FILL, capped at `needed`, because
    //                    the per-order simulation has to track the aggressor's remaining
    //                    quantity anyway in order to model a decrement.
    // Both conventions answer the only question the caller asks - `available < needed` - and
    // both are asserted with exact expected values in the tests.
    // -------------------------------------------------------------------------
    [[nodiscard]] Quantity feasible_quantity(
        Side aggressor, Price limit, Quantity needed, ClientId client = kInvalidClientId,
        SelfTradePolicy policy = SelfTradePolicy::None) const noexcept {
        const FlatBookSide& other = side(opposite(aggressor));
        if (policy == SelfTradePolicy::None) {
            Quantity available = 0;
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
        Quantity filled = 0;
        Quantity remaining = needed;
        TickIndex tick = other.best_tick();
        while (tick != kNoTick && remaining > 0) {
            if (!crosses(aggressor, limit, range_.to_price(tick))) {
                break;
            }
            NodeIndex cursor = other.level_at(tick).head;
            while (cursor != kNullNode && remaining > 0) {
                const OrderNode& node = pool_[cursor];
                const NodeIndex next = node.next;
                if (node.client == client) {
                    if (policy == SelfTradePolicy::CancelNewest ||
                        policy == SelfTradePolicy::CancelBoth) {
                        // The sweep stops dead at the first collision, so nothing beyond this
                        // order can ever fill.
                        return filled;
                    }
                    if (policy == SelfTradePolicy::DecrementAndCancel) {
                        // The overlap is consumed on BOTH sides and prints no trade, so it
                        // reduces what the aggressor can still fill without adding to it.
                        const Quantity overlap =
                            remaining < node.remaining ? remaining : node.remaining;
                        remaining -= overlap;
                    }
                    // CancelOldest: the resting order is removed without filling. Skipped.
                } else {
                    const Quantity take = remaining < node.remaining ? remaining : node.remaining;
                    filled += take;
                    remaining -= take;
                }
                cursor = next;
            }
            tick = other.next_worse_tick(tick);
        }
        return filled;
    }

    [[nodiscard]] Status on_new_order(const NewOrder& cmd) {
        begin_command();
        // VALIDATION ORDER IS PART OF THE CONTRACT. When an order is bad in two ways at
        // once, the reason the participant gets back is observable, so it must be decided
        // rather than incidental. Cheapest and most fundamental first.
        TickIndex limit_tick = kNoTick;
        const Status validation = validate(cmd, limit_tick);
        if (!ok(validation)) {
            emit_rejected(cmd, validation);
            return validation;
        }

        // (Market, Gtc) -> Ioc. A market order that rested would rest at the synthetic
        // protection price, which is a price the participant never named. Documented and
        // asserted, never silent.
        TimeInForce effective_tif = cmd.tif;
        if (cmd.type == OrderType::Market && cmd.tif == TimeInForce::Gtc) {
            effective_tif = TimeInForce::Ioc;
        }

        const Price effective_limit = range_.to_price(limit_tick);

        if (effective_tif == TimeInForce::Fok) {
            // CHECK, THEN ACT. Nothing below this branch has been touched yet: not the book,
            // not the pool, not the index, not the sequencer. The Fok test asserts every one
            // of those separately rather than trusting the status code - including, NEW IN
            // STEP 6, that a rejected Fok consumed exactly one sequence number, the one its
            // own rejection was published with.
            const Quantity available =
                feasible_quantity(cmd.side, effective_limit, cmd.quantity, cmd.client, cmd.stp);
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
    // unlink, one release, one index erase. The cancel-versus-fill race was already
    // arbitrated upstream when the commands were sequenced, so a cancel for an order that
    // just filled is UnknownOrderId and the participant already has the fill.
    [[nodiscard]] Status on_cancel(OrderId id, ClientId client) {
        begin_command();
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
        account_removed(removed);
        emit_canceled(id, client, s, price, removed, CancelReason::UserRequest);
        emit_level_update(s, price);
        return Status::Ok;
    }

    // -------------------------------------------------------------------------
    // AMEND. An amend is NOT an upsert: an amend for an unknown id is rejected, never turned
    // into an insert, or a participant whose order filled a microsecond earlier would
    // silently acquire a brand new order and a brand new position.
    // -------------------------------------------------------------------------
    [[nodiscard]] Status on_amend(const AmendOrder& cmd) {
        begin_command();
        const NodeIndex node = index_.find(cmd.id);
        if (node == kNullNode) {
            emit_simple_reject(cmd.id, cmd.client, Status::UnknownOrderId);
            return Status::UnknownOrderId;
        }
        {
            const OrderNode& resting = pool_[node];
            if (resting.client != cmd.client) {
                // Authorisation before mutation, exactly as in cancel. Without it an order id
                // is a capability and anyone who can guess one can reprice a competitor.
                emit_simple_reject(cmd.id, cmd.client, Status::NotOrderOwner);
                return Status::NotOrderOwner;
            }
        }
        if (cmd.new_quantity == 0) {
            // Amend-to-zero is NOT accepted as a cancel: one intent, one message.
            emit_simple_reject(cmd.id, cmd.client, Status::ZeroQuantity);
            return Status::ZeroQuantity;
        }
        TickIndex new_tick = kNoTick;
        const Status resolved = range_.to_index(cmd.new_price, new_tick);
        if (!ok(resolved)) {
            emit_simple_reject(cmd.id, cmd.client, resolved);
            return resolved;
        }

        // Snapshot by value BEFORE any mutation. Reading these out of the node after it has
        // been released would be reading a scrubbed node; holding a reference across the
        // release would be a dangling reference. Copying three scalars removes the question.
        const Side amend_side = pool_[node].side;
        const TickIndex old_tick = pool_[node].tick;
        const Quantity old_quantity = pool_[node].remaining;

        if (new_tick == old_tick && cmd.new_quantity == old_quantity) {
            // A no-op amend is REJECTED rather than acked, because an accepted no-op forces
            // the spec to answer "does it keep priority?" for a change that does not exist.
            emit_simple_reject(cmd.id, cmd.client, Status::AmendIsNoOp);
            return Status::AmendIsNoOp;
        }

        if (new_tick == old_tick && cmd.new_quantity < old_quantity) {
            // ---- RETAIN PRIORITY --------------------------------------------------
            const Quantity delta = old_quantity - cmd.new_quantity;
            const Status reduced = side_mut(amend_side).reduce(node, delta);
            if (!ok(reduced)) {
                // Unreachable while new_quantity is in (0, old_quantity), which the branches
                // above guarantee. Reported rather than ignored so a future change to
                // reduce()'s preconditions cannot silently turn an amend into an acked no-op.
                emit_simple_reject(cmd.id, cmd.client, reduced);
                return reduced;
            }
            account_removed(delta);
            emit_level_update(amend_side, cmd.new_price);
            emit_amended(cmd, amend_side, cmd.new_quantity, 0, true);
            return Status::Ok;
        }

        // ---- LOSE PRIORITY ------------------------------------------------------
        // A price change, or a quantity increase. The removal is PUBLISHED (OrderCanceled
        // with reason AmendReplace, then the old level's update) because a consumer
        // maintaining an order-by-order book must delete the old node before the new one
        // appears, or it double-counts.
        //
        // NEW IN STEP 6: an increase can now be refused. An amend that raises the resting
        // quantity is an entry of new quantity into the book, so it is subject to the same
        // level-total and side-total overflow guard as a new order - and it must be refused
        // BEFORE the removal is published, or the participant loses their order to a
        // rejection. The guard is asked here, against the state as it stands WITH the old
        // order still resting, which is conservative in the right direction.
        if (side(amend_side).would_overflow_on_rest(new_tick, cmd.new_quantity)) {
            emit_simple_reject(cmd.id, cmd.client, Status::QuantityOverflow);
            return Status::QuantityOverflow;
        }

        side_mut(amend_side).unlink_node(node);
        pool_.release(node);
        if (!index_.erase(cmd.id)) {
            std::printf("FATAL: amend could not erase from index\n");
            std::abort();
        }
        account_removed(old_quantity);
        const Price old_price = range_.to_price(old_tick);
        emit_canceled(cmd.id, cmd.client, amend_side, old_price, old_quantity,
                      CancelReason::AmendReplace);
        emit_level_update(amend_side, old_price);

        // Re-enter through the SAME path a new order takes, so that an amend which reprices
        // ACROSS THE SPREAD trades instead of leaving the book crossed.
        //
        // Gtc and Limit unconditionally: an amend operates on a resting order, so Gtc is the
        // only time in force it can have. NEW IN STEP 6 and NOT optional: cmd.stp is carried
        // through. Without it, "amend across the spread" would be a self-trade prevention
        // hole big enough to drive a strategy through.
        NewOrder replacement;
        replacement.id = cmd.id;
        replacement.client = cmd.client;
        replacement.side = amend_side;
        replacement.type = OrderType::Limit;
        replacement.tif = TimeInForce::Gtc;
        replacement.limit_price = cmd.new_price;
        replacement.quantity = cmd.new_quantity;
        replacement.stp = cmd.stp;
        // The NEW timestamp, not the old entry time: the order has genuinely lost its place
        // in time. The retain branch above leaves entry_ts alone; both halves of that claim
        // are asserted through pool()[index().find(id)].entry_ts.
        replacement.ts = cmd.ts;

        const ApplyResult applied = apply_aggressive(replacement, new_tick, TimeInForce::Gtc);
        emit_amended(cmd, amend_side, applied.rested, applied.filled, false);
        return Status::Ok;
    }

    [[nodiscard]] std::size_t live_orders() const noexcept {
        return bids_.live_orders() + asks_.live_orders();
    }

    // -------------------------------------------------------------------------
    // THE INVARIANT CHECKER. NEW IN STEP 6, and the single most valuable thing in this file.
    //
    // WHY IT BEATS A PILE OF EXAMPLE TESTS. An example test proves that ONE input sequence
    // produces ONE expected output. This proves a STRUCTURAL PROPERTY of every reachable
    // state, so it holds for inputs nobody thought of - and it is called after every one of
    // the ~8400 randomised commands below, which is where the inputs nobody thought of
    // actually come from. Example tests find the bugs you predicted; a checker plus a fuzzer
    // finds the bugs you did not.
    //
    // WHY IT RETURNS A NAME AND A LOCATION. Because at 03:00 the only question is "what
    // broke, and where", and a bool answers neither. And because a checker with no
    // corruption tests is UNPROVEN: the only way to test a detector is to give it something
    // to detect, and the only way to assert it detected the right thing is for it to say
    // what it detected. The corruption tests below break each of these invariants one at a
    // time and assert the specific name that comes back.
    //
    // THE ORDER OF THE CHECKS IS THE ORDER OF THE Invariant ENUM: both book sides, then the
    // pool, then the index, then the cross-structure identities. Where one corruption
    // implies several violations, the earlier check wins, and the corruption tests are
    // written to isolate exactly one each - which is the work that proves this ordering is
    // real and not just documented.
    // -------------------------------------------------------------------------
    [[nodiscard]] Violation check_invariants() const {
        Violation bad = bids_.check();
        if (!bad.clean()) {
            return bad;
        }
        bad = asks_.check();
        if (!bad.clean()) {
            return bad;
        }
        bad = pool_.check();
        if (!bad.clean()) {
            return bad;
        }

        // The index, in three passes that catch three genuinely different failures.
        const Invariant index_structure = index_.check();
        if (index_structure != Invariant::None) {
            bad.code = index_structure;
            return bad;
        }
        // Pass 2: every LIVE order is in the index, mapped to the node that holds it. This is
        // the direction that catches a leak - an order the participant can no longer cancel.
        for (NodeIndex i = 0; i < pool_.capacity(); ++i) {
            const OrderNode& node = pool_[i];
            if (!node.live) {
                continue;
            }
            const NodeIndex found = index_.find(node.id);
            if (found == kNullNode) {
                bad.code = Invariant::IndexMissingLiveOrder;
                bad.order = node.id;
                bad.node = i;
                return bad;
            }
            if (found != i) {
                bad.code = Invariant::IndexPointsToWrongNode;
                bad.order = node.id;
                bad.node = i;
                return bad;
            }
        }
        // Pass 3: every index ENTRY points at a node that is live and carries that id. This
        // is the direction that catches a dangling entry - a cancel that would unlink
        // somebody else's order.
        for (std::uint32_t slot = 0; slot < index_.slot_count(); ++slot) {
            if (!index_.slot_occupied(slot)) {
                continue;
            }
            const NodeIndex target = index_.slot_node(slot);
            if (target == kNullNode || target >= pool_.capacity()) {
                bad.code = Invariant::IndexPointsToDeadNode;
                bad.order = index_.slot_id(slot);
                bad.node = target;
                return bad;
            }
            const OrderNode& node = pool_[target];
            if (!node.live || node.id != index_.slot_id(slot)) {
                bad.code = Invariant::IndexPointsToDeadNode;
                bad.order = index_.slot_id(slot);
                bad.node = target;
                return bad;
            }
        }

        // Two independent counts of the same thing. Amend is the command most likely to leak
        // one, because it is the only command that both removes and adds.
        if (pool_.live_count() != bids_.live_orders() + asks_.live_orders()) {
            bad.code = Invariant::LiveOrderCountMismatch;
            return bad;
        }

        // A failed checked accumulation left its accumulator untouched, so it is now behind
        // reality and the conservation identity below cannot hold. Report the cause.
        if (accumulator_overflow_) {
            bad.code = Invariant::AccumulatorOverflowed;
            return bad;
        }

        // QUANTITY CONSERVATION: everything that entered the book either filled, was removed,
        // or is still resting. Nothing else can have happened to it. This is the one check
        // that spans the entire lifetime of the process rather than the current state, and it
        // is the one that catches a quantity leak in a code path nobody audited - including,
        // specifically, the four new ways step 6 can take quantity out of the book.
        //
        // Computed with checked_sub in Notional so that an under-count cannot wrap into a
        // plausible-looking number: a wrap here would report conservation success on a
        // corrupt engine, which is worse than any false alarm.
        Notional net = 0;
        if (!checked_sub<Notional>(entered_, filled_, net)) {
            bad.code = Invariant::QuantityNotConserved;
            return bad;
        }
        if (!checked_sub<Notional>(net, removed_, net)) {
            bad.code = Invariant::QuantityNotConserved;
            return bad;
        }
        const Notional resting = static_cast<Notional>(bids_.total_quantity()) +
                                 static_cast<Notional>(asks_.total_quantity());
        if (net != resting) {
            bad.code = Invariant::QuantityNotConserved;
            return bad;
        }

        // Not crossed, and not locked either: equal prices must have traded.
        Price bid = 0;
        Price ask = 0;
        if (bids_.best_price(bid) && asks_.best_price(ask) && bid >= ask) {
            bad.code = Invariant::BookCrossed;
            return bad;
        }
        return bad;
    }

    // Kept so that every assertion reproduced from steps 1 to 5 still reads as it did there.
    // The navigation property is deliberately outside check_invariants(); the argument is at
    // FlatBookSide::navigation_matches_occupancy().
    [[nodiscard]] bool audit() const {
        return check_invariants().clean() && bids_.navigation_matches_occupancy() &&
               asks_.navigation_matches_occupancy();
    }

    // ---- corruption hooks: TEST ONLY -----------------------------------------
    // These exist so that the corruption tests can reach past the API and break exactly one
    // invariant at a time. Each is exercised by at least one corruption test. They are named
    // corrupt_* or *_for_corruption so no reader can mistake them for engine API, and they are NOT
    // compiled out of the build under test, because a hook that only exists in a debug build
    // is a hook whose behaviour in the shipped build has never been verified.
    [[nodiscard]] FlatBookSide& mutable_side_for_corruption(Side s) noexcept {
        return side_mut(s);
    }
    [[nodiscard]] NodePool& mutable_pool_for_corruption() noexcept { return pool_; }
    [[nodiscard]] OrderIndex& mutable_index_for_corruption() noexcept { return index_; }
    void corrupt_bump_filled(Quantity delta) noexcept {
        filled_ += static_cast<Notional>(delta);
    }
    void corrupt_preset_traded_notional(Notional value) noexcept { traded_notional_ = value; }
    // Rest an order WITHOUT matching it, so that it can be placed on the wrong side of the
    // spread. The ledger is updated honestly, so that only BookCrossed can fire.
    void corrupt_rest_without_matching(const NewOrder& cmd) {
        TickIndex tick = kNoTick;
        if (!ok(range_.to_index(cmd.limit_price, tick))) {
            std::printf("FATAL: corrupt_rest_without_matching got an invalid price\n");
            std::abort();
        }
        const NodeIndex node = pool_.allocate();
        if (node == kNullNode) {
            std::printf("FATAL: corrupt_rest_without_matching exhausted the pool\n");
            std::abort();
        }
        OrderNode& n = pool_[node];
        n.id = cmd.id;
        n.client = cmd.client;
        n.remaining = cmd.quantity;
        n.entry_ts = cmd.ts;
        if (!index_.insert(cmd.id, node)) {
            std::printf("FATAL: corrupt_rest_without_matching could not index\n");
            std::abort();
        }
        side_mut(cmd.side).rest(tick, node);
        account_entered(cmd.quantity);
    }
    // Allocate and index an order but never rest it: live in the pool, invisible to the book.
    void corrupt_orphan_live_indexed_node(OrderId id, Quantity quantity) {
        const NodeIndex node = pool_.allocate();
        if (node == kNullNode) {
            std::printf("FATAL: corrupt_orphan_live_indexed_node exhausted the pool\n");
            std::abort();
        }
        OrderNode& n = pool_[node];
        n.id = id;
        n.remaining = quantity;
        if (!index_.insert(id, node)) {
            std::printf("FATAL: corrupt_orphan_live_indexed_node could not index\n");
            std::abort();
        }
    }
    // Push the entered-quantity accumulator to within `headroom` of wrapping, so that the
    // NEXT rest of more than `headroom` fails its checked_add and poisons the ledger.
    void corrupt_saturate_entered(Notional headroom) noexcept {
        const Notional max = ~static_cast<Notional>(0);
        entered_ = max - headroom;
        // The conservation identity is deliberately left consistent by moving `removed_` by
        // the same amount, so that the corruption test observes AccumulatorOverflowed rather
        // than a conservation failure caused by the setup itself.
        removed_ = entered_;
    }

private:
    struct ApplyResult {
        Quantity filled = 0;
        Quantity rested = 0;
        Quantity canceled = 0;
        Quantity stp_canceled = 0;
    };

    struct SweepResult {
        Quantity filled = 0;
        Quantity remaining = 0;
        // The aggressor's own quantity killed by self-trade prevention. Accumulated across
        // the whole sweep and published ONCE, for the same reason level updates are
        // coalesced: one command, one statement per fact.
        Quantity self_canceled = 0;
    };

    [[nodiscard]] FlatBookSide& side_mut(Side s) noexcept {
        return s == Side::Buy ? bids_ : asks_;
    }

    // NEW IN STEP 6. Called at the top of every public command entry point. Resetting
    // cause_seq_ to kNoSeq is what makes the LATE assignment rule work: the first event this
    // command publishes will find it unset, and will adopt its own number as the command's
    // identity. A command that publishes nothing leaves it unset and consumes nothing.
    void begin_command() noexcept { cause_seq_ = kNoSeq; }

    // The single point at which an event acquires its numbers and leaves the engine. There
    // is exactly one, so the "assign as late as possible" rule is structural rather than a
    // discipline every emit_* helper has to remember.
    void publish(Event& ev) {
        if (cause_seq_ == kNoSeq) {
            cause_seq_ = sequencer_.peek();  // peek: still not consumed
        }
        ev.cause_seq = cause_seq_;
        ev.seq = sequencer_.assign();
        sink_.publish(ev);
    }

    // ---- the ledger -----------------------------------------------------------
    // Three running totals in 128-bit unsigned arithmetic, accumulated with checked_add so
    // that a wrap is DETECTED rather than silently reported as conservation success. A wrap
    // is not hypothetical over a long-lived process: entered_ grows monotonically for the
    // life of the engine and never decreases.
    void account_entered(Quantity quantity) noexcept {
        if (!checked_add<Notional>(entered_, static_cast<Notional>(quantity), entered_)) {
            accumulator_overflow_ = true;
        }
    }
    void account_filled(Quantity quantity) noexcept {
        if (!checked_add<Notional>(filled_, static_cast<Notional>(quantity), filled_)) {
            accumulator_overflow_ = true;
        }
    }
    void account_removed(Quantity quantity) noexcept {
        if (!checked_add<Notional>(removed_, static_cast<Notional>(quantity), removed_)) {
            accumulator_overflow_ = true;
        }
    }
    // price * quantity, in 128 bits, checked twice: once for the product and once for the
    // running sum. Two separate failures with one consequence, which is why the sticky flag
    // is a flag and not a counter.
    void account_notional(Price price, Quantity quantity) noexcept {
        Notional product = 0;
        if (!checked_mul<Notional>(static_cast<Notional>(static_cast<std::uint64_t>(price)),
                                   static_cast<Notional>(quantity), product)) {
            accumulator_overflow_ = true;
            return;
        }
        if (!checked_add<Notional>(traded_notional_, product, traded_notional_)) {
            accumulator_overflow_ = true;
        }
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
        // Duplicate detection covers only LIVE ids, which is the right definition: an Ioc or
        // Fok order never rests, so its id never enters the index and is reusable at once.
        if (index_.find(cmd.id) != kNullNode) {
            return Status::DuplicateOrderId;
        }
        const Status resolved = resolve_limit_tick(cmd, tick);
        if (!ok(resolved)) {
            return resolved;
        }
        // NEW IN STEP 6: the overflow guard, BEFORE any mutation.
        //
        // Only orders that CAN rest are guarded, which is why the condition names both the
        // type and the time in force: a market order never rests (it is coerced to Ioc) and
        // an Ioc or Fok order never rests, so neither can grow a level total.
        //
        // The bound used is cmd.quantity, the whole order, even though part of it may fill
        // before the remainder rests. That is CONSERVATIVE: it can reject an order that
        // would in fact have fitted. The alternative - sweep first, then discover on the way
        // to resting that the total would wrap - means the fills have already been published
        // and the only remaining options are to cancel a remainder the participant did not
        // ask to cancel, or to publish a wrapped level total. Rejecting a cleanly-refusable
        // order beats both. A venue whose level totals are within 2^64 of wrapping has a
        // position-limit problem, not an arithmetic problem.
        if (cmd.type == OrderType::Limit && cmd.tif == TimeInForce::Gtc &&
            side(cmd.side).would_overflow_on_rest(tick, cmd.quantity)) {
            return Status::QuantityOverflow;
        }
        return Status::Ok;
    }

    // MARKET ORDER CONVERSION. The only place in the engine that knows market orders exist;
    // everything downstream sees a limit order, which is why the sweep has no market branch.
    [[nodiscard]] Status resolve_limit_tick(const NewOrder& cmd, TickIndex& limit_tick) const {
        if (cmd.type == OrderType::Limit) {
            // protection_ticks is deliberately IGNORED for a limit order rather than
            // validated: rejecting a limit order that carries a stray value would punish a
            // client library for filling in a struct field. Asserted so it cannot drift.
            return range_.to_index(cmd.limit_price, limit_tick);
        }
        const FlatBookSide& other = side(opposite(cmd.side));
        const TickIndex touch = other.best_tick();
        if (touch == kNoTick) {
            // A market order cannot rest, because it has no price of its own. Rejecting is
            // the only answer that does not leave the participant believing it might fill.
            return Status::NoLiquidityForMarketOrder;
        }
        const std::uint32_t protection = cmd.protection_ticks < max_protection_ticks_
                                             ? cmd.protection_ticks
                                             : max_protection_ticks_;
        const std::uint32_t last_tick = range_.tick_count() - 1u;
        if (cmd.side == Side::Buy) {
            // Widened to 64 bits before the add: a 32-bit add that wrapped would produce a
            // tiny tick index, i.e. a buy order with a limit BELOW the market, which would
            // silently fill nothing.
            const std::uint64_t wide = static_cast<std::uint64_t>(touch) + protection;
            limit_tick = wide > last_tick ? last_tick : static_cast<TickIndex>(wide);
        } else {
            // The mirror image; the guard is against unsigned underflow rather than overflow.
            limit_tick = protection >= touch ? 0u : touch - protection;
        }
        return Status::Ok;
    }

    // -------------------------------------------------------------------------
    // Remove a RESTING order because self-trade prevention says it must go. Publishes the
    // cancel; the level update is left to the sweep's coalescing, exactly as for a fill.
    // -------------------------------------------------------------------------
    void stp_remove_resting(FlatBookSide& other, NodeIndex node, OrderId id, ClientId client,
                            Price price, Quantity quantity) {
        other.unlink_node(node);
        pool_.release(node);
        if (!index_.erase(id)) {
            std::printf("FATAL: stp could not erase the resting order from the index\n");
            std::abort();
        }
        account_removed(quantity);
        emit_canceled(id, client, other.side(), price, quantity,
                      CancelReason::SelfTradePrevention);
    }

    // -------------------------------------------------------------------------
    // THE SWEEP, now self-trade aware.
    //
    // It holds NO iterator and NO reference across a mutation: every iteration re-reads the
    // best price, which is a cached integer, so the iterator-invalidation bug is
    // unrepresentable rather than merely avoided.
    //
    // THE KEY INSIGHT THAT KEEPS THIS LOOP SIMPLE, and it is worth stating because the
    // obvious implementation is much worse. The hard case is the aggressor meeting its OWN
    // resting order in the MIDDLE of a sweep - other, own, other at the same price, or own
    // orders scattered across several levels - and having to continue past it correctly. A
    // naive implementation reaches for a cursor that can step over an order, which means the
    // sweep can no longer use fill_best() and has to walk the queue itself, duplicating
    // every piece of level and side bookkeeping fill_best() does.
    //
    // It is unnecessary, because after handling a collision at the HEAD, every policy leaves
    // the loop in a state where the head is once again fillable:
    //   CancelNewest, CancelBoth : the sweep STOPS. There is no next iteration.
    //   CancelOldest             : the own order has been REMOVED from the book, so the next
    //                              order in the queue is now the head.
    //   DecrementAndCancel       : either the own order was fully consumed and removed - new
    //                              head - or the aggressor is exhausted and the sweep stops.
    // So the engine only ever needs to look at the HEAD, and head-based fill_best() survives
    // untouched. The "continue past your own order" behaviour falls out of removing it,
    // rather than out of a cursor that skips it.
    //
    // THE ONE PLACE THAT IS GENUINELY DELICATE: the level-update coalescing. level_open is
    // now set only when the level was actually MODIFIED, so a CancelNewest collision that
    // touches nothing publishes no update for that level. Under None nothing about this
    // changes, which is what keeps every trace reproduced from step 5 byte-identical.
    // -------------------------------------------------------------------------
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
                level_open = false;
            }

            // Peek at the head WITHOUT consuming it: the self-trade decision has to be taken
            // before any quantity moves, because under DecrementAndCancel no trade may print
            // at all and a trade is not retractable.
            const TickIndex head_tick = other.best_tick();
            const NodeIndex head = other.level_at(head_tick).head;
            const OrderNode& resting = pool_[head];
            const bool self_match =
                cmd.stp != SelfTradePolicy::None && resting.client == cmd.client;

            if (self_match) {
                const OrderId resting_id = resting.id;
                const Quantity resting_remaining = resting.remaining;
                bool stop = false;
                switch (cmd.stp) {
                    case SelfTradePolicy::CancelNewest:
                        // The resting order earned its queue position and keeps it; the
                        // aggressor's whole remainder dies. Nothing at this level changed.
                        out.self_canceled += out.remaining;
                        out.remaining = 0;
                        stop = true;
                        break;
                    case SelfTradePolicy::CancelOldest:
                        level_price = best_other_price;
                        level_open = true;
                        stp_remove_resting(other, head, resting_id, cmd.client,
                                           best_other_price, resting_remaining);
                        break;  // and CONTINUE sweeping: the next order is now the head
                    case SelfTradePolicy::CancelBoth:
                        level_price = best_other_price;
                        level_open = true;
                        stp_remove_resting(other, head, resting_id, cmd.client,
                                           best_other_price, resting_remaining);
                        out.self_canceled += out.remaining;
                        out.remaining = 0;
                        stop = true;
                        break;
                    case SelfTradePolicy::DecrementAndCancel: {
                        // The overlap is removed from BOTH orders and NO trade prints. That
                        // is the whole idea: the participant is not allowed to trade with
                        // themselves, but nor is either side unfairly destroyed - each loses
                        // exactly the quantity that overlapped, and whichever order has
                        // quantity left keeps it, with its priority.
                        const Quantity overlap = out.remaining < resting_remaining
                                                     ? out.remaining
                                                     : resting_remaining;
                        level_price = best_other_price;
                        level_open = true;
                        if (overlap == resting_remaining) {
                            stp_remove_resting(other, head, resting_id, cmd.client,
                                               best_other_price, resting_remaining);
                        } else {
                            const Status reduced = other.reduce(head, overlap);
                            if (!ok(reduced)) {
                                std::printf("FATAL: stp decrement could not reduce\n");
                                std::abort();
                            }
                            account_removed(overlap);
                            // The survivor is reported with its remaining quantity, so the
                            // participant can see that the order is still working. reduce()
                            // touched no link, so its priority is intact - which the test
                            // proves with a queue-order string, not with this comment.
                            Event ev;
                            ev.kind = EventKind::OrderCanceled;
                            ev.order_id = resting_id;
                            ev.client = cmd.client;
                            ev.side = other.side();
                            ev.price = best_other_price;
                            ev.quantity = overlap;
                            ev.resting_quantity = resting_remaining - overlap;
                            ev.reason = CancelReason::SelfTradePrevention;
                            publish(ev);
                        }
                        out.remaining -= overlap;
                        out.self_canceled += overlap;
                        stop = (out.remaining == 0);
                        break;
                    }
                    case SelfTradePolicy::None:
                        break;  // unreachable: self_match required stp != None
                }
                if (stop) {
                    break;
                }
                continue;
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
            account_filled(fill.filled);
            account_notional(fill.price, fill.filled);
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

    // REMAINDER DISPOSITION - the functional difference between Gtc and Ioc in one branch,
    // plus, NEW IN STEP 6, the ONE coalesced publication of the aggressor's self-trade
    // cancel.
    //
    // THE ACCOUNTING LAW this function is responsible for, asserted directly in the tests:
    //   cmd.quantity == filled + stp_canceled + rested + canceled
    // Every lot of the incoming order ends in exactly one of those four buckets. There is no
    // fifth outcome, and an order whose four buckets do not add up has lost quantity.
    [[nodiscard]] ApplyResult apply_aggressive(const NewOrder& cmd, TickIndex limit_tick,
                                               TimeInForce effective_tif) {
        const Price limit = range_.to_price(limit_tick);
        const SweepResult swept = sweep(cmd, limit);
        ApplyResult out;
        out.filled = swept.filled;
        out.stp_canceled = swept.self_canceled;

        if (swept.self_canceled > 0) {
            // Published AFTER the level updates and BEFORE the remainder disposition, so the
            // stream reads in causal order: here is what traded, here is what the book now
            // looks like, here is what your own order took out of your own hands, here is
            // what happened to the rest. One event for the whole sweep, because "your order
            // was reduced by self-trade prevention" is one fact.
            emit_canceled(cmd.id, cmd.client, cmd.side, limit, swept.self_canceled,
                          CancelReason::SelfTradePrevention);
        }

        if (swept.remaining == 0) {
            return out;  // fully filled, or fully prevented: nothing left to place
        }

        if (effective_tif != TimeInForce::Gtc) {
            // Ioc, and a market order which was coerced to Ioc: the fills already happened
            // and are KEPT; only the leftover is discarded. "Act, then discard."
            //
            // A Fok order cannot reach here with a remainder, because feasibility was
            // verified before any mutation. If a future change breaks that guarantee, this
            // line cancels the remainder rather than resting a Fok order, which is the safe
            // direction to fail.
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
        account_entered(swept.remaining);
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
        publish(ev);
    }

    void emit_simple_reject(OrderId id, ClientId client, Status status) {
        Event ev;
        ev.kind = EventKind::OrderRejected;
        ev.order_id = id;
        ev.client = client;
        ev.status = status;
        publish(ev);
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
        publish(ev);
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
        publish(ev);
    }

    void emit_accepted(const NewOrder& cmd, Price effective_price, Quantity filled,
                       Quantity rested) {
        Event ev;
        ev.kind = EventKind::OrderAccepted;
        ev.order_id = cmd.id;
        ev.client = cmd.client;
        ev.side = cmd.side;
        // The EFFECTIVE price, which for a market order is the synthetic protection limit
        // rather than the zero in the command.
        ev.price = effective_price;
        ev.quantity = filled;
        ev.resting_quantity = rested;
        publish(ev);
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
        publish(ev);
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
        publish(ev);
    }

    // Every field below is owned by the single thread that owns this engine.
    TickRange range_;
    NodePool pool_;
    OrderIndex index_;
    FlatBookSide bids_;
    FlatBookSide asks_;
    EventSink& sink_;
    std::uint32_t max_protection_ticks_;
    // NEW IN STEP 6.
    Sequencer sequencer_;
    SeqNum cause_seq_ = kNoSeq;
    Notional entered_ = 0;
    Notional filled_ = 0;
    Notional removed_ = 0;
    Notional traded_notional_ = 0;
    bool accumulator_overflow_ = false;
};

// =============================================================================
// SECTION 9: EngineSet - instrument routing, and where the threads actually are.
//
// A MatchingEngine matches ONE instrument. A venue lists thousands. EngineSet is the routing
// layer, and it is in this file for one reason: the thread-ownership story is not credible
// without it. "One thread per engine, no shared mutable state" is only a design if something
// decides which engine an incoming command belongs to, and does so WITHOUT taking a lock.
//
// THE ROUTING TABLE IS IMMUTABLE AFTER CONSTRUCTION. That is the whole trick. A table that
// never changes can be read concurrently by every gateway thread with no synchronisation at
// all - not a reader-writer lock, not a hazard pointer, not an RCU epoch - because there is
// no writer. Listing a new instrument means building a new EngineSet and swapping it in at a
// session boundary, which is exactly when a venue does that anyway. The alternative, a
// mutable concurrent hash map, would put a synchronised structure in front of every single
// command for the sake of an operation that happens overnight.
//
// SORTED VECTOR PLUS BINARY SEARCH, not a hash map:
//   - The table is built once and read billions of times, so build cost is irrelevant and
//     LOOKUP cost is everything. A sorted vector of 4-byte keys puts many keys per cache
//     line, so a binary search over a few thousand instruments touches a handful of lines
//     that stay resident. A hash map's single probe is one cache miss with no locality, and
//     its collision chains have a tail.
//   - It is ORDERED, which a hash map is not, so iteration over instruments is deterministic
//     - and determinism is the property this whole step exists to defend.
//   - It has no rehash, no load factor and no allocation after construction.
// The keys are stored in their OWN vector, separate from the engine pointers, so that the
// binary search walks a dense array of InstrumentId and never loads a pointer it will not
// use. That is the same "split the hot field out" reasoning as the level bitmap.
//
// WHY unique_ptr<MatchingEngine> AND NOT MatchingEngine BY VALUE. MatchingEngine has its
// copy and move constructors deleted, deliberately: it owns a FlatBookSide that holds a
// REFERENCE to its own NodePool, so a moved engine would have book sides pointing at the
// corpse of the old pool - a bug that compiles, passes a smoke test, and corrupts the book
// under load. Deleting the move is how that is made unrepresentable, and the consequence is
// that a std::vector<MatchingEngine> cannot exist. Indirection is the price of the safety,
// and it is paid once per command at the routing step, not per fill.
//
// SHARDING. shard_of(instrument) = instrument % shard_count is deliberately the simplest
// possible mapping, and its properties are worth naming: it is stateless, it needs no lookup,
// every gateway thread computes the same answer without communicating, and a replay computes
// the same answer years later. Its weakness is equally clear - it takes no account of how
// BUSY an instrument is, so one hot future can dominate its shard while another shard idles.
// A real venue uses a measured, operator-controlled assignment table for exactly that reason.
// Modulo is right for an interview and for this file, because it is checkable in one line;
// it is wrong for production, because load is never uniform.
// =============================================================================
class EngineSet {
public:
    EngineSet(const std::vector<InstrumentId>& instruments, const TickRange& range,
              std::uint32_t order_capacity, EventSink& sink, std::uint32_t shard_count,
              std::uint32_t max_protection_ticks = 10)
        : shard_count_(shard_count) {
        if (shard_count_ == 0) {
            std::printf("FATAL: EngineSet needs at least one shard\n");
            std::abort();
        }
        std::vector<InstrumentId> sorted = instruments;
        std::sort(sorted.begin(), sorted.end());
        for (std::size_t i = 1; i < sorted.size(); ++i) {
            if (sorted[i] == sorted[i - 1]) {
                // A duplicated instrument would give one instrument two engines and two
                // sequence spaces, which is the exact failure the whole design forbids.
                // Startup configuration, so aborting is correct and costs nothing later.
                std::printf("FATAL: duplicate instrument in EngineSet\n");
                std::abort();
            }
        }
        ids_ = sorted;
        engines_.reserve(ids_.size());
        for (std::size_t i = 0; i < ids_.size(); ++i) {
            engines_.push_back(std::make_unique<MatchingEngine>(range, order_capacity, sink,
                                                                max_protection_ticks));
        }
    }

    EngineSet(const EngineSet&) = delete;
    EngineSet& operator=(const EngineSet&) = delete;

    [[nodiscard]] std::uint32_t shard_count() const noexcept { return shard_count_; }
    [[nodiscard]] std::size_t instrument_count() const noexcept { return ids_.size(); }
    [[nodiscard]] std::uint32_t shard_of(InstrumentId instrument) const noexcept {
        return instrument % shard_count_;
    }
    [[nodiscard]] InstrumentId instrument_at(std::size_t i) const noexcept { return ids_[i]; }

    [[nodiscard]] const MatchingEngine* find(InstrumentId instrument) const noexcept {
        const auto it = std::lower_bound(ids_.begin(), ids_.end(), instrument);
        if (it == ids_.end() || *it != instrument) {
            return nullptr;
        }
        return engines_[static_cast<std::size_t>(it - ids_.begin())].get();
    }

    [[nodiscard]] MatchingEngine* find_mut(InstrumentId instrument) noexcept {
        const auto it = std::lower_bound(ids_.begin(), ids_.end(), instrument);
        if (it == ids_.end() || *it != instrument) {
            return nullptr;
        }
        return engines_[static_cast<std::size_t>(it - ids_.begin())].get();
    }

    // AN UNKNOWN INSTRUMENT PUBLISHES NOTHING, and that is a decision rather than an
    // oversight. There is no engine, so there is no sequencer, so there is no number that
    // could be attached to a rejection without inventing a shared sequence space for
    // messages that belong to no instrument - which would reintroduce exactly the global
    // contended counter that the per-engine design removed. The caller gets
    // Status::UnknownInstrument synchronously and answers the participant over the SESSION
    // channel, which is where a message that does not belong to any book belongs. The test
    // asserts both halves: no event, and no sequence number consumed anywhere.
    [[nodiscard]] Status on_new_order(InstrumentId instrument, const NewOrder& cmd) {
        MatchingEngine* engine = find_mut(instrument);
        if (engine == nullptr) {
            return Status::UnknownInstrument;
        }
        return engine->on_new_order(cmd);
    }

    [[nodiscard]] Status on_cancel(InstrumentId instrument, OrderId id, ClientId client) {
        MatchingEngine* engine = find_mut(instrument);
        if (engine == nullptr) {
            return Status::UnknownInstrument;
        }
        return engine->on_cancel(id, client);
    }

    [[nodiscard]] Status on_amend(InstrumentId instrument, const AmendOrder& cmd) {
        MatchingEngine* engine = find_mut(instrument);
        if (engine == nullptr) {
            return Status::UnknownInstrument;
        }
        return engine->on_amend(cmd);
    }

    [[nodiscard]] bool audit() const {
        for (const auto& engine : engines_) {
            if (!engine->audit()) {
                return false;
            }
        }
        return true;
    }

private:
    std::uint32_t shard_count_;
    // Two parallel vectors, hot keys separate from cold pointers, sorted and then frozen.
    std::vector<InstrumentId> ids_;
    std::vector<std::unique_ptr<MatchingEngine>> engines_;
};

// =============================================================================
// SECTION 10: the reference model, kept and EXTENDED again as an ORACLE.
//
// std::map of levels, std::vector of orders per level. It allocates, it chases pointers, and
// it does not care, because it never runs in production. Its only job is to be OBVIOUSLY
// CORRECT and to disagree loudly when the fast engine is wrong.
//
// WHAT STEP 6 ADDED TO IT, AND WHY IT HAD TO
//
// An oracle that did not model self-trade prevention would be worse than no oracle: the
// randomised session would either have to avoid the four new policies, testing nothing new,
// or the model would "skip" those commands while the summary line still claimed 8000
// compared. A partial oracle is a false-negative generator, and the summary line makes it a
// confident one.
//
// So the model now re-derives, INDEPENDENTLY of the engine:
//   - all five self-trade policies, expressed in terms of vector operations (erase the
//     element, edit the element in place, stop the loop) rather than of links and pools;
//   - the self-trade-aware Fok feasibility pass;
//   - the level-total and side-total overflow guard, computed by SUMMING the queues rather
//     than by reading a cached total - so a drifted cached total in the engine shows up here
//     as a status mismatch;
//   - the STP quantity counters, so the session can assert that each policy actually FIRED
//     and fired for the same quantity on both sides.
//
// It still returns a Status rather than a bool, because with three time-in-force values, a
// rejecting amend, an overflow rejection and five policies there are now ten distinct
// terminal outcomes, and "both sides said no" is not strong enough: they must say no for the
// SAME REASON, or the participant-visible contract has diverged even though the book has not.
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
        // that validated differently would report spurious mismatches on commands that are
        // bad in two ways at once - and the investigation would waste an hour before
        // concluding the model was wrong.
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

        // NEW IN STEP 6, and in the same position in the sequence as the engine's guard.
        if (cmd.type == OrderType::Limit && cmd.tif == TimeInForce::Gtc &&
            would_overflow(cmd.side, limit, cmd.quantity)) {
            return Status::QuantityOverflow;
        }

        TimeInForce tif = cmd.tif;
        if (cmd.type == OrderType::Market && cmd.tif == TimeInForce::Gtc) {
            tif = TimeInForce::Ioc;
        }
        if (tif == TimeInForce::Fok &&
            feasible(cmd.side, limit, cmd.quantity, cmd.client, cmd.stp) < cmd.quantity) {
            return Status::FillOrKillInfeasible;
        }

        apply(cmd.id, cmd.client, cmd.side, limit, cmd.quantity, tif, cmd.stp, out);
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
        const Side amend_side = it->second.side;
        const Price old_price = it->second.price;
        Quantity old_quantity = 0;
        if (!find_remaining(amend_side, old_price, cmd.id, old_quantity)) {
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
            set_remaining(amend_side, old_price, cmd.id, cmd.new_quantity);
            return Status::Ok;
        }
        // NEW IN STEP 6: the same overflow guard the engine applies, in the same place -
        // after the no-op and retain branches, before the order is removed. Asking before the
        // removal is what lets the amend be REFUSED without the participant losing the order
        // they already had.
        if (would_overflow(amend_side, cmd.new_price, cmd.new_quantity)) {
            return Status::QuantityOverflow;
        }
        // LOSE PRIORITY: erase, then re-enter through the same path a new order takes -
        // including the sweep and including self-trade prevention, so that a repricing amend
        // can both trade and be prevented.
        remove(amend_side, old_price, cmd.id);
        live_.erase(cmd.id);
        apply(cmd.id, cmd.client, amend_side, cmd.new_price, cmd.new_quantity, TimeInForce::Gtc,
              cmd.stp, out);
        return Status::Ok;
    }

    [[nodiscard]] std::size_t live_count() const noexcept { return live_.size(); }

    // NEW IN STEP 6: the two halves of the self-trade prevention bill, tracked separately so
    // that the session can prove each policy fired AND that both engines agree on how much
    // quantity each half destroyed. Summed over the life of the model.
    [[nodiscard]] Quantity stp_aggressor_canceled() const noexcept {
        return stp_aggressor_canceled_;
    }
    [[nodiscard]] Quantity stp_resting_removed() const noexcept { return stp_resting_removed_; }

    // The model's own queue string, in the same format as the engine's, so that a test can
    // compare PRIORITY and not just totals.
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
        // Highest bid, lowest ask. Explicit iterators so the ordering is visible in the model
        // rather than hidden in a comparator.
        out = (s == Side::Buy) ? std::prev(book.end())->first : book.begin()->first;
        return true;
    }

    // The market-order conversion, re-derived independently. It must be TICK arithmetic and
    // not price arithmetic, because the clamp is at the edge of the tick band.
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

    // NEW IN STEP 6. The overflow guard, computed by SUMMING the queues rather than by
    // reading a cached total. That difference is the point: if the engine's cached level or
    // side total ever drifted, the two would disagree here and the session would report it as
    // a status mismatch even before the invariant checker got to it.
    [[nodiscard]] bool would_overflow(Side s, Price price, Quantity quantity) const {
        const std::map<Price, std::vector<Order>>& book = book_for(s);
        Quantity level_total = 0;
        const auto level = book.find(price);
        if (level != book.end()) {
            for (const Order& o : level->second) {
                level_total += o.remaining;
            }
        }
        Quantity scratch = 0;
        if (!checked_add<Quantity>(level_total, quantity, scratch)) {
            return true;
        }
        Quantity side_total = 0;
        for (const auto& [level_price, queue] : book) {
            (void)level_price;
            for (const Order& o : queue) {
                side_total += o.remaining;
            }
        }
        return !checked_add<Quantity>(side_total, quantity, scratch);
    }

    // The Fok feasibility pass, re-derived independently and now self-trade aware. Under
    // SelfTradePolicy::None it sums ORDER BY ORDER while the engine sums cached LEVEL TOTALS,
    // which is deliberate: a drifted level total shows up here as a Fok status mismatch even
    // though no trade was wrong.
    [[nodiscard]] Quantity feasible(Side aggressor, Price limit, Quantity needed,
                                    ClientId client, SelfTradePolicy policy) const {
        const std::map<Price, std::vector<Order>>& other = book_for(opposite(aggressor));
        // The crossing levels, best first, collected once so that the two policy shapes below
        // share one traversal and neither can accidentally walk in the wrong direction.
        std::vector<const std::vector<Order>*> queues;
        if (aggressor == Side::Buy) {
            for (const auto& [price, queue] : other) {
                if (!crosses(aggressor, limit, price)) {
                    break;
                }
                queues.push_back(&queue);
            }
        } else {
            for (auto it = other.rbegin(); it != other.rend(); ++it) {
                if (!crosses(aggressor, limit, it->first)) {
                    break;
                }
                queues.push_back(&it->second);
            }
        }
        if (policy == SelfTradePolicy::None) {
            Quantity available = 0;
            for (const std::vector<Order>* queue : queues) {
                if (available >= needed) {
                    break;
                }
                for (const Order& o : *queue) {
                    available += o.remaining;
                }
            }
            return available;
        }
        Quantity filled = 0;
        Quantity remaining = needed;
        for (const std::vector<Order>* queue : queues) {
            if (remaining == 0) {
                break;
            }
            for (const Order& o : *queue) {
                if (remaining == 0) {
                    break;
                }
                if (o.client == client) {
                    if (policy == SelfTradePolicy::CancelNewest ||
                        policy == SelfTradePolicy::CancelBoth) {
                        return filled;  // the sweep stops dead at the first collision
                    }
                    if (policy == SelfTradePolicy::DecrementAndCancel) {
                        const Quantity overlap = remaining < o.remaining ? remaining : o.remaining;
                        remaining -= overlap;
                    }
                    continue;  // CancelOldest: removed without filling
                }
                const Quantity take = remaining < o.remaining ? remaining : o.remaining;
                filled += take;
                remaining -= take;
            }
        }
        return filled;
    }

    // The sweep, re-derived. The self-trade branches are expressed as vector operations, so
    // that they cannot share a bug with the engine's link surgery.
    void apply(OrderId id, ClientId client, Side s, Price limit, Quantity quantity,
               TimeInForce tif, SelfTradePolicy policy, std::vector<TradeRecord>& out) {
        std::map<Price, std::vector<Order>>& other = book_for(opposite(s));
        Quantity remaining = quantity;
        Quantity self_canceled = 0;
        while (remaining > 0 && !other.empty()) {
            const auto it = (s == Side::Buy) ? other.begin() : std::prev(other.end());
            const Price price = it->first;
            if (!crosses(s, limit, price)) {
                break;
            }
            std::vector<Order>& queue = it->second;
            Order& head = queue.front();
            if (policy != SelfTradePolicy::None && head.client == client) {
                bool stop = false;
                switch (policy) {
                    case SelfTradePolicy::CancelNewest:
                        self_canceled += remaining;
                        remaining = 0;
                        stop = true;
                        break;
                    case SelfTradePolicy::CancelOldest:
                        stp_resting_removed_ += head.remaining;
                        live_.erase(head.id);
                        queue.erase(queue.begin());
                        break;
                    case SelfTradePolicy::CancelBoth:
                        stp_resting_removed_ += head.remaining;
                        live_.erase(head.id);
                        queue.erase(queue.begin());
                        self_canceled += remaining;
                        remaining = 0;
                        stop = true;
                        break;
                    case SelfTradePolicy::DecrementAndCancel: {
                        const Quantity overlap =
                            remaining < head.remaining ? remaining : head.remaining;
                        stp_resting_removed_ += overlap;
                        if (overlap == head.remaining) {
                            live_.erase(head.id);
                            queue.erase(queue.begin());
                        } else {
                            head.remaining -= overlap;  // in place: priority retained
                        }
                        remaining -= overlap;
                        self_canceled += overlap;
                        stop = (remaining == 0);
                        break;
                    }
                    case SelfTradePolicy::None:
                        break;  // unreachable
                }
                if (queue.empty()) {
                    other.erase(it);
                }
                if (stop) {
                    break;
                }
                continue;
            }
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
        stp_aggressor_canceled_ += self_canceled;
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
    Quantity stp_aggressor_canceled_ = 0;
    Quantity stp_resting_removed_ = 0;
};

}  // namespace oracle

// =============================================================================
// SECTION 11: tests, one function per behaviour.
//
// Steps 1 to 5's cases are all reproduced, because a step that quietly stopped testing an
// earlier guarantee would be exactly how a regression gets in. Part A below is step 5's
// suite, unchanged except where step 6 genuinely widened a signature; part B is the new
// material - the five self-trade policies, sequencing, checked arithmetic, the corruption
// tests that prove the invariant checker, and instrument sharding.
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
// STEP 5 BEHAVIOUR, from the bottom up: navigation, then the read-only pass,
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

    // NEW IN STEP 6: a THIRD engine, driven with SelfTradePolicy::None spelled out. This is
    // the assertion behind the claim that step 6's self-trade machinery is a strict
    // extension - a participant who does not opt in gets step 5's engine, byte for byte,
    // including the framing and the ordering of every event.
    RecordingSink policy_sink;
    MatchingEngine policy_engine(test_range(), 32, policy_sink);
    {
        NewOrder a = limit_order(1, 100, Side::Sell, 10000, 10, TimeInForce::Gtc, 1000);
        NewOrder b = limit_order(2, 101, Side::Sell, 10005, 10, TimeInForce::Gtc, 1001);
        NewOrder c = limit_order(3, 102, Side::Sell, 10010, 10, TimeInForce::Gtc, 1002);
        NewOrder d = limit_order(9, 200, Side::Buy, 10010, 25, TimeInForce::Gtc, 1003);
        a.stp = SelfTradePolicy::None;
        b.stp = SelfTradePolicy::None;
        c.stp = SelfTradePolicy::None;
        d.stp = SelfTradePolicy::None;
        CHECK(ok(policy_engine.on_new_order(a)));
        CHECK(ok(policy_engine.on_new_order(b)));
        CHECK(ok(policy_engine.on_new_order(c)));
        CHECK(ok(policy_engine.on_new_order(d)));
        CHECK(ok(policy_engine.on_cancel(3, 102)));
    }

    CHECK(implicit_sink.trace() == explicit_sink.trace());
    CHECK(implicit_sink.trace() == policy_sink.trace());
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
    CHECK(implicit_engine.audit() && explicit_engine.audit() && policy_engine.audit());
    // And the sequence numbers agree too, which is the cheapest possible proof that the
    // three engines published the same NUMBER of events in the same order.
    CHECK(implicit_engine.sequence_issued() == 15);
    CHECK(implicit_engine.sequence_issued() == policy_engine.sequence_issued());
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
// PART B: STEP 6'S NEW BEHAVIOUR.
//
// Order of business, deliberately bottom-up again:
//   1. the five self-trade policies, one test each, then the mid-sweep case;
//   2. self-trade prevention's effect on FEASIBILITY, which is where Fok meets it;
//   3. sequencing: exact seq/cause_seq strings, and what a rejection consumes;
//   4. checked arithmetic, at the real boundaries of uint64, int64 and unsigned __int128;
//   5. the corruption tests, which are the only thing that makes the invariant checker
//      more than a comment;
//   6. instrument sharding.
// -----------------------------------------------------------------------------

// A (Limit, Gtc) order with a self-trade policy attached. Separate from order() so that
// every step-5 call site above provably still means "no policy".
[[nodiscard]] NewOrder stp_order(OrderId id, ClientId client, Side s, Price limit, Quantity qty,
                                 SelfTradePolicy policy, Timestamp ts) {
    NewOrder cmd = order(id, client, s, limit, qty, ts);
    cmd.stp = policy;
    return cmd;
}

[[nodiscard]] NewOrder stp_limit_order(OrderId id, ClientId client, Side s, Price limit,
                                       Quantity qty, TimeInForce tif, SelfTradePolicy policy,
                                       Timestamp ts) {
    NewOrder cmd = limit_order(id, client, s, limit, qty, tif, ts);
    cmd.stp = policy;
    return cmd;
}

[[nodiscard]] AmendOrder stp_amend(OrderId id, ClientId client, Price new_price,
                                   Quantity new_quantity, SelfTradePolicy policy, Timestamp ts) {
    AmendOrder cmd = amend_cmd(id, client, new_price, new_quantity, ts);
    cmd.stp = policy;
    return cmd;
}

// THE ACCOUNTING LAW, read off the published stream rather than off the engine's internals:
//   cmd.quantity == filled + rested + (every cancel published for the aggressor's own id)
// The engine computes the same identity internally in ApplyResult; asserting it from OUTSIDE
// is the version that would catch a bug in the internal bookkeeping too.
[[nodiscard]] Quantity aggressor_accounted(const RecordingSink& sink, OrderId aggressor) {
    Quantity total = 0;
    const Event* accepted = sink.nth(EventKind::OrderAccepted, 0);
    if (accepted != nullptr) {
        total += accepted->quantity;          // filled
        total += accepted->resting_quantity;  // rested
    }
    for (std::size_t i = 0; i < sink.count(EventKind::OrderCanceled); ++i) {
        const Event* ev = sink.nth(EventKind::OrderCanceled, i);
        if (ev != nullptr && ev->order_id == aggressor) {
            total += ev->quantity;
        }
    }
    return total;
}

void test_self_trade_none_is_a_deliberate_choice_with_a_name() {
    harness::section("Stp None: the self-trade STILL PRINTS, and now it has a name");
    RecordingSink sink;
    MatchingEngine engine(test_range(), 16, sink);
    CHECK(ok(engine.on_new_order(order(1, 100, Side::Sell, 10100, 10, 1000))));
    sink.clear();

    // The same client on both sides, and SelfTradePolicy::None spelled out. Step 5's engine
    // did exactly this and had no vocabulary for it; step 6 does the same thing on purpose.
    // Preserving the behaviour is defensible; being unable to name it was not.
    CHECK(ok(engine.on_new_order(
        stp_order(2, 100, Side::Buy, 10100, 10, SelfTradePolicy::None, 1001))));
    CHECK(sink.trace() == "Trade(10100x10) LevelUpdate(Sell:10100=0) OrderAccepted(f10/r0)");
    const Event* trade = sink.nth(EventKind::Trade, 0);
    CHECK(trade != nullptr);
    // THE PROOF that this is genuinely a self-trade and not two clients that happen to look
    // alike: both legs carry the same ClientId.
    CHECK(trade->client == 100 && trade->counterparty_client == 100);
    CHECK(to_string(SelfTradePolicy::None) != nullptr);
    CHECK(aggressor_accounted(sink, 2) == 10);
    CHECK(engine.audit());
}

void test_self_trade_cancel_newest_kills_the_aggressor() {
    harness::section("Stp CancelNewest: the resting order keeps its place, the aggressor dies");
    RecordingSink sink;
    MatchingEngine engine(test_range(), 16, sink);
    CHECK(ok(engine.on_new_order(order(1, 100, Side::Sell, 10100, 10, 1000))));
    sink.clear();

    CHECK(ok(engine.on_new_order(
        stp_order(2, 100, Side::Buy, 10100, 10, SelfTradePolicy::CancelNewest, 1001))));
    // NO trade, and - the subtle part - NO LevelUpdate either. The resting order was not
    // touched, so there is nothing to tell the market about that level. A venue that
    // published an update here would publish a flicker that never happened.
    CHECK(sink.trace() == "OrderCanceled(Stp:10) OrderAccepted(f0/r0)");
    CHECK(sink.count(EventKind::Trade) == 0);
    CHECK(sink.count(EventKind::LevelUpdate) == 0);
    CHECK(sink.nth(EventKind::OrderCanceled, 0)->reason == CancelReason::SelfTradePrevention);
    CHECK(sink.nth(EventKind::OrderCanceled, 0)->order_id == 2);
    CHECK(queue_at(engine, Side::Sell, 10100) == "1(10)");  // untouched, priority intact
    CHECK(engine.index().find(2) == kNullNode);              // and the id was not consumed
    CHECK(aggressor_accounted(sink, 2) == 10);
    CHECK(engine.audit());

    // THE MID-SWEEP VERSION, which is the case that actually matters: the aggressor trades
    // with somebody else first and only then meets itself. The fills are KEPT - they are
    // facts - and only the remainder dies. A LevelUpdate IS published here, because this
    // time the level really did change.
    RecordingSink mid_sink;
    MatchingEngine mid(test_range(), 16, mid_sink);
    CHECK(ok(mid.on_new_order(order(1, 200, Side::Sell, 10100, 5, 1000))));
    CHECK(ok(mid.on_new_order(order(2, 100, Side::Sell, 10100, 5, 1001))));
    mid_sink.clear();
    CHECK(ok(mid.on_new_order(
        stp_order(9, 100, Side::Buy, 10100, 15, SelfTradePolicy::CancelNewest, 1002))));
    CHECK(mid_sink.trace() ==
          "Trade(10100x5) LevelUpdate(Sell:10100=5) OrderCanceled(Stp:10) OrderAccepted(f5/r0)");
    CHECK(queue_at(mid, Side::Sell, 10100) == "2(5)");
    CHECK(aggressor_accounted(mid_sink, 9) == 15);
    CHECK(mid.audit());
}

void test_self_trade_cancel_oldest_removes_the_resting_order_and_continues() {
    harness::section("Stp CancelOldest: the resting order goes, and the sweep CONTINUES");
    RecordingSink sink;
    MatchingEngine engine(test_range(), 16, sink);
    // Two asks at the SAME price: the aggressor's own order at the head, somebody else's
    // behind it. This is the shape that proves the sweep continues past its own order,
    // because the order behind it can only fill if the sweep kept going.
    CHECK(ok(engine.on_new_order(order(1, 100, Side::Sell, 10100, 10, 1000))));
    CHECK(ok(engine.on_new_order(order(3, 200, Side::Sell, 10100, 5, 1001))));
    sink.clear();

    CHECK(ok(engine.on_new_order(
        stp_order(2, 100, Side::Buy, 10100, 12, SelfTradePolicy::CancelOldest, 1002))));
    CHECK(sink.trace() ==
          "OrderCanceled(Stp:10) Trade(10100x5) LevelUpdate(Sell:10100=0) "
          "LevelUpdate(Buy:10100=7) OrderAccepted(f5/r7)");
    // ONE LevelUpdate for the ask level even though it changed twice inside the sweep: the
    // coalescing rule from step 4 still holds, and the removal and the fill are reported as
    // one absolute snapshot.
    CHECK(sink.count(EventKind::LevelUpdate) == 2);
    CHECK(sink.nth(EventKind::OrderCanceled, 0)->order_id == 1);  // the RESTING order's id
    CHECK(sink.nth(EventKind::OrderCanceled, 0)->side == Side::Sell);
    CHECK(sink.nth(EventKind::OrderCanceled, 0)->reason == CancelReason::SelfTradePrevention);
    // The aggressor itself was NOT cancelled at all: its remainder rested normally.
    CHECK(sink.count(EventKind::OrderCanceled) == 1);
    CHECK(engine.side(Side::Sell).empty());
    CHECK(queue_at(engine, Side::Buy, 10100) == "2(7)");
    CHECK(engine.index().find(1) == kNullNode);
    CHECK(aggressor_accounted(sink, 2) == 12);  // 5 filled + 7 rested
    CHECK(engine.audit());
}

void test_self_trade_cancel_both_destroys_two_orders() {
    harness::section("Stp CancelBoth: both sides die, and the sweep stops there");
    RecordingSink sink;
    MatchingEngine engine(test_range(), 16, sink);
    CHECK(ok(engine.on_new_order(order(1, 100, Side::Sell, 10100, 10, 1000))));
    CHECK(ok(engine.on_new_order(order(3, 200, Side::Sell, 10100, 5, 1001))));
    sink.clear();

    CHECK(ok(engine.on_new_order(
        stp_order(2, 100, Side::Buy, 10100, 12, SelfTradePolicy::CancelBoth, 1002))));
    // Order 3, sitting BEHIND the collision at the same price, is untouched: CancelBoth stops
    // the sweep, so the queue behind the removed order never gets a chance to fill. That is
    // the difference from CancelOldest above, on the same book with the same command, and it
    // is the reason the two policies are not interchangeable.
    CHECK(sink.trace() ==
          "OrderCanceled(Stp:10) LevelUpdate(Sell:10100=5) OrderCanceled(Stp:12) "
          "OrderAccepted(f0/r0)");
    CHECK(sink.count(EventKind::Trade) == 0);
    CHECK(sink.nth(EventKind::OrderCanceled, 0)->order_id == 1);  // the resting order
    CHECK(sink.nth(EventKind::OrderCanceled, 1)->order_id == 2);  // the aggressor
    CHECK(sink.nth(EventKind::OrderCanceled, 1)->quantity == 12);
    CHECK(queue_at(engine, Side::Sell, 10100) == "3(5)");
    CHECK(engine.live_orders() == 1);
    CHECK(aggressor_accounted(sink, 2) == 12);
    CHECK(engine.audit());
}

void test_self_trade_decrement_and_cancel_is_the_fair_one() {
    harness::section("Stp DecrementAndCancel: both sides lose the OVERLAP, and nothing more");
    // Case 1: the resting order is BIGGER. It survives, reduced, WITH ITS PRIORITY, and the
    // aggressor is fully consumed. No trade prints.
    RecordingSink sink;
    MatchingEngine engine(test_range(), 16, sink);
    CHECK(ok(engine.on_new_order(order(1, 100, Side::Sell, 10100, 10, 1000))));
    CHECK(ok(engine.on_new_order(order(3, 100, Side::Sell, 10100, 7, 1001))));
    sink.clear();

    CHECK(ok(engine.on_new_order(
        stp_order(2, 100, Side::Buy, 10100, 4, SelfTradePolicy::DecrementAndCancel, 1002))));
    CHECK(sink.trace() ==
          "OrderCanceled(Stp:4) LevelUpdate(Sell:10100=13) OrderCanceled(Stp:4) "
          "OrderAccepted(f0/r0)");
    CHECK(sink.count(EventKind::Trade) == 0);
    // The survivor is reported with the quantity it has LEFT, so the participant can see the
    // order is still working. And it is still the HEAD, ahead of order 3: reduce() touched
    // no link. A cancel-and-replace implementation would print "3(7) 1(6)" here.
    CHECK(sink.nth(EventKind::OrderCanceled, 0)->order_id == 1);
    CHECK(sink.nth(EventKind::OrderCanceled, 0)->quantity == 4);
    CHECK(sink.nth(EventKind::OrderCanceled, 0)->resting_quantity == 6);
    CHECK(queue_at(engine, Side::Sell, 10100) == "1(6) 3(7)");
    CHECK(engine.index().find(1) != kNullNode);
    CHECK(aggressor_accounted(sink, 2) == 4);
    CHECK(engine.audit());

    // Case 2: the AGGRESSOR is bigger. Its own order is fully consumed and removed, and then
    // the sweep CONTINUES into the next order in the book, which belongs to somebody else
    // and therefore trades normally. This is the case that a "stop at the first collision"
    // implementation gets wrong.
    RecordingSink big_sink;
    MatchingEngine big(test_range(), 16, big_sink);
    CHECK(ok(big.on_new_order(order(1, 100, Side::Sell, 10100, 4, 1000))));
    CHECK(ok(big.on_new_order(order(3, 200, Side::Sell, 10100, 6, 1001))));
    big_sink.clear();
    CHECK(ok(big.on_new_order(
        stp_order(2, 100, Side::Buy, 10100, 10, SelfTradePolicy::DecrementAndCancel, 1002))));
    CHECK(big_sink.trace() ==
          "OrderCanceled(Stp:4) Trade(10100x6) LevelUpdate(Sell:10100=0) OrderCanceled(Stp:4) "
          "OrderAccepted(f6/r0)");
    CHECK(big.side(Side::Sell).empty());
    CHECK(big.live_orders() == 0);
    CHECK(aggressor_accounted(big_sink, 2) == 10);  // 6 filled + 4 prevented
    CHECK(big.audit());

    // Case 3: EXACT overlap. Both orders vanish, one cancel each, and no trade. The boundary
    // between case 1 and case 2, which is exactly where an off-by-one lives.
    RecordingSink exact_sink;
    MatchingEngine exact(test_range(), 16, exact_sink);
    CHECK(ok(exact.on_new_order(order(1, 100, Side::Sell, 10100, 5, 1000))));
    exact_sink.clear();
    CHECK(ok(exact.on_new_order(
        stp_order(2, 100, Side::Buy, 10100, 5, SelfTradePolicy::DecrementAndCancel, 1001))));
    CHECK(exact_sink.trace() ==
          "OrderCanceled(Stp:5) LevelUpdate(Sell:10100=0) OrderCanceled(Stp:5) "
          "OrderAccepted(f0/r0)");
    CHECK(exact.live_orders() == 0);
    CHECK(exact.side(Side::Sell).empty());
    CHECK(aggressor_accounted(exact_sink, 2) == 5);
    CHECK(exact.audit());
}

void test_self_trade_mid_sweep_continuation_is_the_hard_case() {
    harness::section("the hard case: other, OWN, other at one price - and across levels");
    // ---- one level, three orders, the aggressor's own in the MIDDLE ----
    RecordingSink sink;
    MatchingEngine engine(test_range(), 16, sink);
    CHECK(ok(engine.on_new_order(order(1, 200, Side::Sell, 10100, 5, 1000))));  // other
    CHECK(ok(engine.on_new_order(order(2, 100, Side::Sell, 10100, 5, 1001))));  // OWN
    CHECK(ok(engine.on_new_order(order(3, 201, Side::Sell, 10100, 5, 1002))));  // other
    sink.clear();

    CHECK(ok(engine.on_new_order(
        stp_order(9, 100, Side::Buy, 10100, 15, SelfTradePolicy::CancelOldest, 1003))));
    // Trade, prevention, trade - in that order, at the same price. Order 3 filling is the
    // proof that the sweep walked PAST the aggressor's own order rather than stopping at it,
    // and it is why the engine can keep using head-only fill_best(): the own order was
    // removed, so order 3 BECAME the head.
    CHECK(sink.trace() ==
          "Trade(10100x5) OrderCanceled(Stp:5) Trade(10100x5) LevelUpdate(Sell:10100=0) "
          "LevelUpdate(Buy:10100=5) OrderAccepted(f10/r5)");
    CHECK(sink.count(EventKind::Trade) == 2);
    CHECK(sink.nth(EventKind::Trade, 0)->counterparty_id == 1);
    CHECK(sink.nth(EventKind::Trade, 1)->counterparty_id == 3);
    CHECK(engine.side(Side::Sell).empty());
    CHECK(aggressor_accounted(sink, 9) == 15);
    CHECK(engine.audit());

    // ---- three levels: own, other, own, under DecrementAndCancel ----
    // Every level boundary is also a level-update boundary, so this is simultaneously a test
    // of the coalescing rule under prevention.
    RecordingSink deep_sink;
    MatchingEngine deep(test_range(), 16, deep_sink);
    CHECK(ok(deep.on_new_order(order(1, 100, Side::Sell, 10100, 5, 1000))));  // OWN
    CHECK(ok(deep.on_new_order(order(2, 200, Side::Sell, 10105, 5, 1001))));  // other
    CHECK(ok(deep.on_new_order(order(3, 100, Side::Sell, 10110, 5, 1002))));  // OWN
    deep_sink.clear();
    CHECK(ok(deep.on_new_order(stp_order(9, 100, Side::Buy, 10110, 20,
                                         SelfTradePolicy::DecrementAndCancel, 1003))));
    CHECK(deep_sink.trace() ==
          "OrderCanceled(Stp:5) LevelUpdate(Sell:10100=0) "
          "Trade(10105x5) LevelUpdate(Sell:10105=0) "
          "OrderCanceled(Stp:5) LevelUpdate(Sell:10110=0) "
          "OrderCanceled(Stp:10) LevelUpdate(Buy:10110=5) OrderAccepted(f5/r5)");
    // 5 traded against the stranger, 10 decremented away by prevention, 5 left resting: the
    // accounting law cmd.quantity == filled + stp_canceled + rested + canceled holds across a
    // sweep that mixed prevention and trading at three different prices.
    CHECK(aggressor_accounted(deep_sink, 9) == 20);
    CHECK(deep.side(Side::Sell).empty());
    CHECK(queue_at(deep, Side::Buy, 10110) == "9(5)");
    CHECK(deep.live_orders() == 1);
    CHECK(deep.audit());
}

void test_self_trade_prevention_changes_feasibility() {
    harness::section("feasibility is POLICY-DEPENDENT, and Fok is where that becomes visible");
    RecordingSink sink;
    MatchingEngine engine(test_range(), 16, sink);
    CHECK(ok(engine.on_new_order(order(1, 100, Side::Sell, 10100, 10, 1000))));  // OWN
    CHECK(ok(engine.on_new_order(order(2, 200, Side::Sell, 10105, 20, 1001))));  // other
    sink.clear();

    // The step 5 convention, unchanged: level totals, may exceed `needed`.
    CHECK(engine.feasible_quantity(Side::Buy, 10105, 100) == 30);
    CHECK(engine.feasible_quantity(Side::Buy, 10105, 12) == 30);
    // Client 300 has nothing resting, so no policy changes anything for them EXCEPT the
    // return convention: the per-order walk caps at `needed`, while the level-total walk does
    // not. Both numbers are correct answers to different questions, which is precisely why
    // the two conventions have to be stated rather than assumed.
    CHECK(engine.feasible_quantity(Side::Buy, 10105, 100, 300, SelfTradePolicy::CancelOldest) ==
          30);
    CHECK(engine.feasible_quantity(Side::Buy, 10105, 12, 300, SelfTradePolicy::CancelOldest) ==
          12);
    // Client 200 owns the 10105 order, so for THEM the reachable quantity is only the 10 at
    // the touch: their own 20 is removed by the policy rather than filled.
    CHECK(engine.feasible_quantity(Side::Buy, 10105, 100, 200, SelfTradePolicy::CancelOldest) ==
          10);
    // Client 100 owns the touch. Now the policy is the whole answer:
    //   CancelNewest / CancelBoth : the sweep stops dead at the collision, so ZERO fills.
    //   CancelOldest              : the own order is removed and the sweep continues, so the
    //                               20 behind it is reachable.
    //   DecrementAndCancel        : the overlap is consumed from the aggressor without
    //                               filling, so 10 of the 100 evaporate and 20 fills.
    CHECK(engine.feasible_quantity(Side::Buy, 10105, 100, 100, SelfTradePolicy::CancelNewest) ==
          0);
    CHECK(engine.feasible_quantity(Side::Buy, 10105, 100, 100, SelfTradePolicy::CancelBoth) == 0);
    CHECK(engine.feasible_quantity(Side::Buy, 10105, 100, 100, SelfTradePolicy::CancelOldest) ==
          20);
    CHECK(engine.feasible_quantity(Side::Buy, 10105, 100, 100,
                                   SelfTradePolicy::DecrementAndCancel) == 20);
    // A small DecrementAndCancel order is entirely eaten by its own resting order and fills
    // NOTHING, even though the book holds 30 lots that cross.
    CHECK(engine.feasible_quantity(Side::Buy, 10105, 5, 100,
                                   SelfTradePolicy::DecrementAndCancel) == 0);
    // And still read-only, after ten calls with four different policies.
    CHECK(sink.events.empty());
    CHECK(engine.live_orders() == 2);
    CHECK(engine.audit());

    // A Fok that is INFEASIBLE only because of the policy. Nothing mutates, and exactly one
    // sequence number is consumed - the rejection's own.
    const SeqNum before = engine.sequence_issued();
    CHECK(engine.on_new_order(stp_limit_order(9, 100, Side::Buy, 10105, 25, TimeInForce::Fok,
                                              SelfTradePolicy::CancelNewest, 1002)) ==
          Status::FillOrKillInfeasible);
    CHECK(sink.trace() == "OrderRejected(FillOrKillInfeasible)");
    CHECK(engine.sequence_issued() == before + 1);
    CHECK(queue_at(engine, Side::Sell, 10100) == "1(10)");
    CHECK(engine.live_orders() == 2);
    CHECK(engine.audit());

    // THE MIRROR IMAGE, and the nicest consequence in this file: a Fok for 20 that step 5
    // would have filled by trading with itself is now filled by REMOVING the blocker and
    // trading with the order behind it. Same book, same size, feasible under CancelOldest.
    sink.clear();
    CHECK(ok(engine.on_new_order(stp_limit_order(10, 100, Side::Buy, 10105, 20,
                                                TimeInForce::Fok,
                                                SelfTradePolicy::CancelOldest, 1003))));
    CHECK(sink.trace() ==
          "OrderCanceled(Stp:10) LevelUpdate(Sell:10100=0) "
          "Trade(10105x20) LevelUpdate(Sell:10105=0) OrderAccepted(f20/r0)");
    CHECK(engine.live_orders() == 0);
    CHECK(engine.audit());
}

void test_self_trade_policy_survives_an_amend() {
    harness::section("an amend that reprices across the spread carries its policy with it");
    // The hole this closes: an amend re-enters through the new-order path, so if the policy
    // were dropped on the way, "amend up through your own offer" would be a self-trade
    // machine that no participant could be blamed for using.
    RecordingSink sink;
    MatchingEngine engine(test_range(), 16, sink);
    CHECK(ok(engine.on_new_order(order(1, 100, Side::Buy, 10000, 10, 1000))));
    CHECK(ok(engine.on_new_order(order(2, 100, Side::Sell, 10100, 10, 1001))));
    sink.clear();

    CHECK(ok(engine.on_amend(
        stp_amend(1, 100, 10100, 10, SelfTradePolicy::CancelOldest, 5000))));
    CHECK(sink.trace() ==
          "OrderCanceled(AmendReplace:10) LevelUpdate(Buy:10000=0) "
          "OrderCanceled(Stp:10) LevelUpdate(Sell:10100=0) "
          "LevelUpdate(Buy:10100=10) OrderAmended(lose:r10)");
    CHECK(sink.count(EventKind::Trade) == 0);
    CHECK(queue_at(engine, Side::Buy, 10100) == "1(10)");
    CHECK(engine.side(Side::Sell).empty());
    CHECK(engine.audit());

    // The SAME amend with no policy: it trades with itself, exactly as step 5 did. Asserting
    // both halves is what makes the claim above a claim about the policy and not about the
    // book's shape.
    RecordingSink none_sink;
    MatchingEngine none_engine(test_range(), 16, none_sink);
    CHECK(ok(none_engine.on_new_order(order(1, 100, Side::Buy, 10000, 10, 1000))));
    CHECK(ok(none_engine.on_new_order(order(2, 100, Side::Sell, 10100, 10, 1001))));
    none_sink.clear();
    CHECK(ok(none_engine.on_amend(amend_cmd(1, 100, 10100, 10, 5000))));
    CHECK(none_sink.count(EventKind::Trade) == 1);
    CHECK(none_sink.nth(EventKind::Trade, 0)->client == 100);
    CHECK(none_sink.nth(EventKind::Trade, 0)->counterparty_client == 100);
    CHECK(none_engine.audit());

    // A PRIORITY-RETAINING amend cannot trade and therefore cannot self-trade, so the policy
    // is irrelevant on that path. Asserted rather than argued, because "irrelevant" is the
    // kind of claim that stops being true.
    RecordingSink keep_sink;
    MatchingEngine keep_engine(test_range(), 16, keep_sink);
    CHECK(ok(keep_engine.on_new_order(order(1, 100, Side::Buy, 10000, 10, 1000))));
    CHECK(ok(keep_engine.on_new_order(order(2, 100, Side::Sell, 10100, 10, 1001))));
    keep_sink.clear();
    CHECK(ok(keep_engine.on_amend(
        stp_amend(1, 100, 10000, 4, SelfTradePolicy::CancelBoth, 5000))));
    CHECK(keep_sink.trace() == "LevelUpdate(Buy:10000=4) OrderAmended(keep:r4)");
    CHECK(keep_engine.audit());
}

void test_sequencing_is_monotonic_and_causally_tagged() {
    harness::section("seq and cause_seq: exact numbers through a three-trade sweep");
    RecordingSink sink;
    MatchingEngine engine(test_range(), 16, sink);
    // Nothing published yet, so nothing consumed. The sequencer starts at 1 because zero is
    // reserved as kNoSeq: a consumer that sees seq == 0 is looking at an uninitialised field,
    // not at the first message, and that distinction is worth one integer.
    CHECK(engine.sequence_issued() == 0);
    CHECK(engine.next_sequence() == 1);
    CHECK(kNoSeq == 0);

    CHECK(ok(engine.on_new_order(order(1, 100, Side::Sell, 10000, 10, 1000))));
    CHECK(ok(engine.on_new_order(order(2, 101, Side::Sell, 10005, 10, 1001))));
    CHECK(ok(engine.on_new_order(order(3, 102, Side::Sell, 10010, 10, 1002))));
    CHECK(ok(engine.on_new_order(order(9, 200, Side::Buy, 10010, 25, 1003))));

    // THE ASSERTION THIS WHOLE MECHANISM EXISTS FOR. seq is a gapless run of integers, so a
    // consumer can detect a lost message; cause_seq is CONSTANT within a command, so a
    // consumer can group the seven events of the sweep as one atomic action, and the first
    // event of each command satisfies seq == cause_seq.
    CHECK(sink.seq_trace() ==
          "1/1 2/1 3/3 4/3 5/5 6/5 7/7 8/7 9/7 10/7 11/7 12/7 13/7");
    CHECK(engine.sequence_issued() == 13);
    CHECK(engine.next_sequence() == 14);

    // Gaplessness and monotonicity, checked structurally rather than by reading the string.
    bool monotonic = true;
    for (std::size_t i = 0; i < sink.events.size(); ++i) {
        if (sink.events[i].seq != static_cast<SeqNum>(i) + 1) {
            monotonic = false;
        }
        if (sink.events[i].cause_seq > sink.events[i].seq) {
            monotonic = false;  // an effect can never be numbered before its cause
        }
    }
    CHECK(monotonic);
    CHECK(sink.events.size() == 13);
    // The sweep's seven events all carry the aggressor's command identity.
    CHECK(sink.events[6].seq == sink.events[6].cause_seq);
    CHECK(sink.events[12].cause_seq == 7);
    CHECK(engine.audit());
}

void test_sequencing_of_rejections_and_of_commands_that_publish_nothing() {
    harness::section("a rejected command consumes EXACTLY ONE number, and never more");
    RecordingSink sink;
    MatchingEngine engine(test_range(), 4, sink);
    CHECK(ok(engine.on_new_order(order(1, 100, Side::Sell, 10100, 10, 1000))));
    CHECK(engine.sequence_issued() == 2);  // one LevelUpdate, one OrderAccepted

    // Six different rejections, each one event, each exactly one number. The reason this is
    // worth asserting: the natural way to write a sequencer is to take a number at the TOP of
    // the command, and then every rejected command burns one anyway - which is harmless - but
    // so does every command that publishes several events, which then no longer agree.
    struct Case {
        Status expected;
        NewOrder cmd;
    };
    const Case cases[] = {
        {Status::ZeroQuantity, order(50, 100, Side::Buy, 10000, 0, 2000)},
        {Status::DuplicateOrderId, order(1, 100, Side::Buy, 10000, 5, 2001)},
        {Status::PriceNotTickAligned, order(51, 100, Side::Buy, 10002, 5, 2002)},
        {Status::PriceOutOfBand, order(52, 100, Side::Buy, 9990, 5, 2003)},
        {Status::NotOrderOwner, order(53, kInvalidClientId, Side::Buy, 10000, 5, 2004)},
        {Status::UnknownOrderId, order(kInvalidOrderId, 100, Side::Buy, 10000, 5, 2005)},
    };
    for (const Case& c : cases) {
        sink.clear();
        const SeqNum before = engine.sequence_issued();
        CHECK(engine.on_new_order(c.cmd) == c.expected);
        CHECK(sink.events.size() == 1);
        CHECK(sink.events[0].kind == EventKind::OrderRejected);
        CHECK(sink.events[0].seq == before + 1);
        CHECK(sink.events[0].cause_seq == sink.events[0].seq);
        CHECK(engine.sequence_issued() == before + 1);
    }

    // A rejected Fok: the interesting one, because it runs a whole read-only feasibility pass
    // before rejecting and could easily have taken a number for a trade it then did not do.
    sink.clear();
    SeqNum before = engine.sequence_issued();
    CHECK(engine.on_new_order(limit_order(60, 100, Side::Buy, 10100, 999, TimeInForce::Fok,
                                          3000)) == Status::FillOrKillInfeasible);
    CHECK(engine.sequence_issued() == before + 1);

    // A rejected amend, and a rejected cancel.
    sink.clear();
    before = engine.sequence_issued();
    CHECK(engine.on_amend(amend_cmd(999, 100, 10000, 5, 3001)) == Status::UnknownOrderId);
    CHECK(engine.sequence_issued() == before + 1);
    before = engine.sequence_issued();
    CHECK(engine.on_cancel(999, 100) == Status::UnknownOrderId);
    CHECK(engine.sequence_issued() == before + 1);

    // A rejected market order into an empty side.
    before = engine.sequence_issued();
    CHECK(engine.on_new_order(market_order(61, 100, Side::Sell, 5, 0, TimeInForce::Gtc, 3002)) ==
          Status::NoLiquidityForMarketOrder);
    CHECK(engine.sequence_issued() == before + 1);
    CHECK(engine.audit());
}

void test_checked_arithmetic_at_the_real_boundaries() {
    harness::section("checked_add, checked_sub, checked_mul: uint64, int64 and 128-bit edges");
    // The contract being tested is not "it returns false": it is "it returns false AND LEAVES
    // `out` UNTOUCHED". Every failing call below is given an `out` with a recognisable value
    // in it first, so that a partial write would be visible. A checked helper that scribbles
    // on failure is worse than none, because the caller's error path then works on garbage it
    // believes is unmodified.
    constexpr Quantity kU64Max = ~static_cast<Quantity>(0);
    Quantity q = 777;
    CHECK(!checked_add<Quantity>(kU64Max, 1, q));
    CHECK(q == 777);
    CHECK(checked_add<Quantity>(kU64Max - 1, 1, q));
    CHECK(q == kU64Max);
    q = 777;
    CHECK(!checked_sub<Quantity>(0, 1, q));
    CHECK(q == 777);
    CHECK(checked_sub<Quantity>(1, 1, q));
    CHECK(q == 0);
    q = 777;
    CHECK(!checked_mul<Quantity>(static_cast<Quantity>(1) << 32,
                                 static_cast<Quantity>(1) << 32, q));
    CHECK(q == 777);
    CHECK(checked_mul<Quantity>(static_cast<Quantity>(1) << 31,
                                static_cast<Quantity>(1) << 32, q));
    CHECK(q == (static_cast<Quantity>(1) << 63));

    // SIGNED, where overflow is undefined behaviour rather than a wrap, so the check is the
    // only legal way to ask the question at all.
    constexpr Price kI64Max = 0x7FFFFFFFFFFFFFFFLL;
    constexpr Price kI64Min = -kI64Max - 1;
    Price p = -12345;
    CHECK(!checked_add<Price>(kI64Max, 1, p));
    CHECK(p == -12345);
    CHECK(!checked_sub<Price>(kI64Min, 1, p));
    CHECK(p == -12345);
    CHECK(!checked_mul<Price>(kI64Min, -1, p));  // the asymmetry of two's complement
    CHECK(p == -12345);
    CHECK(checked_add<Price>(kI64Max - 1, 1, p));
    CHECK(p == kI64Max);
    CHECK(checked_mul<Price>(kI64Min / 2, 2, p));
    CHECK(p == kI64Min);

    // UNSIGNED __int128, which is the type the notional accumulator actually uses. There is
    // no portable printf for it, so it is only ever compared numerically - see the report.
    const Notional kMax128 = ~static_cast<Notional>(0);
    const Notional k2_64 = static_cast<Notional>(1) << 64;
    Notional n = 999;
    CHECK(!checked_add<Notional>(kMax128, 1, n));
    CHECK(n == 999);
    CHECK(checked_add<Notional>(kMax128 - 1, 1, n));
    CHECK(n == kMax128);
    n = 999;
    CHECK(!checked_sub<Notional>(0, 1, n));
    CHECK(n == 999);
    // 2^64 * 2^64 == 2^128: the first product that does not fit, and the exact boundary the
    // per-trade notional calculation lives just below.
    CHECK(!checked_mul<Notional>(k2_64, k2_64, n));
    CHECK(n == 999);
    CHECK(checked_mul<Notional>(k2_64, k2_64 - 1, n));
    CHECK(n == kMax128 - (k2_64 - 1));
    // And the reason the engine's own checked_mul failure branch is DEFENSIVE rather than
    // reachable: the largest product the engine can ever form is int64 max times uint64 max,
    // which is about 1.7e38 and fits in 128 bits (3.4e38). Proven here rather than claimed.
    CHECK(checked_mul<Notional>(static_cast<Notional>(kI64Max),
                                static_cast<Notional>(kU64Max), n));
    CHECK(n > kMax128 / 4);
    CHECK(n < kMax128 / 2);
}

void test_quantity_overflow_is_refused_before_any_mutation() {
    harness::section("a level total that would wrap is REJECTED at entry, not published wrapped");
    RecordingSink sink;
    MatchingEngine engine(test_range(), 8, sink);
    const Quantity kHalf = static_cast<Quantity>(1) << 63;

    CHECK(ok(engine.on_new_order(order(1, 100, Side::Buy, 10000, kHalf, 1000))));
    sink.clear();
    // 2^63 + 2^63 == 2^64, which does not fit in a uint64 level total. Rejected, and NOTHING
    // moved: no event but the rejection, and the level still holds exactly what it held.
    CHECK(engine.on_new_order(order(2, 100, Side::Buy, 10000, kHalf, 1001)) ==
          Status::QuantityOverflow);
    CHECK(sink.trace() == "OrderRejected(QuantityOverflow)");
    CHECK(queue_at(engine, Side::Buy, 10000) == "1(9223372036854775808)");
    CHECK(engine.side(Side::Buy).level_at(0).total_quantity == kHalf);

    // A DIFFERENT price, so the level total is fine, but the SIDE total would wrap. Both
    // accumulators are checked, and this is the assertion that proves the second one is not
    // dead code.
    sink.clear();
    CHECK(engine.on_new_order(order(3, 100, Side::Buy, 10005, kHalf, 1002)) ==
          Status::QuantityOverflow);
    CHECK(sink.trace() == "OrderRejected(QuantityOverflow)");
    CHECK(engine.side(Side::Buy).level_at(1).empty());

    // Exactly at the edge: 2^63 + (2^63 - 1) == 2^64 - 1 fits, so this one is ACCEPTED. The
    // guard refuses what wraps and only what wraps.
    sink.clear();
    CHECK(ok(engine.on_new_order(order(4, 100, Side::Buy, 10005, kHalf - 1, 1003))));
    CHECK(engine.side(Side::Buy).total_quantity() == ~static_cast<Quantity>(0));
    CHECK(engine.audit());

    // And now ONE more lot on the side is refused, at either price.
    CHECK(engine.on_new_order(order(5, 100, Side::Buy, 10000, 1, 1004)) ==
          Status::QuantityOverflow);
    CHECK(engine.on_new_order(order(6, 100, Side::Buy, 10500, 1, 1005)) ==
          Status::QuantityOverflow);

    // AN AMEND THAT INCREASES is an entry of new quantity and is guarded the same way - and,
    // critically, it is refused BEFORE the removal is published, so the participant does not
    // lose their resting order to a rejection.
    sink.clear();
    CHECK(engine.on_amend(amend_cmd(1, 100, 10000, kHalf + 1, 2000)) ==
          Status::QuantityOverflow);
    CHECK(sink.trace() == "OrderRejected(QuantityOverflow)");
    CHECK(queue_at(engine, Side::Buy, 10000) == "1(9223372036854775808)");
    CHECK(engine.index().find(1) != kNullNode);
    CHECK(engine.audit());

    // An Ioc order is NOT guarded, because it cannot rest and therefore cannot grow a total.
    // It sweeps against the other side and its remainder evaporates. Asserted so that the
    // narrowness of the guard's condition is a decision on the record. The book holds
    // 2^64 - 1 lots across two bid levels, so a sell of 2^63 fills completely, taking the
    // BETTER bid first: 2^63 - 1 at 10005, then the last single lot at 10000.
    sink.clear();
    CHECK(ok(engine.on_new_order(
        limit_order(7, 200, Side::Sell, 10000, kHalf, TimeInForce::Ioc, 3000))));
    CHECK(sink.count(EventKind::Trade) == 2);
    CHECK(sink.nth(EventKind::Trade, 0)->price == 10005);
    CHECK(sink.nth(EventKind::Trade, 0)->quantity == kHalf - 1);
    CHECK(sink.nth(EventKind::Trade, 1)->price == 10000);
    CHECK(sink.nth(EventKind::Trade, 1)->quantity == 1);
    CHECK(engine.filled_quantity() == static_cast<Notional>(kHalf));
    CHECK(engine.side(Side::Buy).total_quantity() == kHalf - 1);
    CHECK(engine.audit());
}

void test_notional_accumulates_in_128_bits() {
    harness::section("traded notional: 128-bit, exact, and overflow-detected");
    RecordingSink sink;
    MatchingEngine engine(test_range(), 8, sink);
    CHECK(engine.traded_notional() == 0);
    CHECK(!engine.accumulator_overflow());

    CHECK(ok(engine.on_new_order(order(1, 100, Side::Sell, 10100, 10, 1000))));
    CHECK(ok(engine.on_new_order(order(2, 200, Side::Buy, 10100, 4, 1001))));
    CHECK(engine.traded_notional() == static_cast<Notional>(10100) * 4);
    CHECK(ok(engine.on_new_order(order(3, 200, Side::Buy, 10100, 6, 1002))));
    CHECK(engine.traded_notional() == static_cast<Notional>(10100) * 10);
    // The trade price is the RESTING order's price, so the accumulator is priced the same way
    // the trades were - which is the only definition under which this number reconciles with
    // the printed tape.
    CHECK(engine.filled_quantity() == 10);
    CHECK(engine.audit());

    // WHY 128 BITS AND NOT 64. One trade of 2^63 lots at 10000 is a notional of about 9.2e22,
    // which is more than 1.8e19 - a uint64 accumulator would have wrapped on the FIRST trade
    // and reported a number a clearing house would have acted on.
    RecordingSink big_sink;
    MatchingEngine big(test_range(), 8, big_sink);
    const Quantity kHalf = static_cast<Quantity>(1) << 63;
    CHECK(ok(big.on_new_order(order(1, 100, Side::Sell, 10000, kHalf, 1000))));
    CHECK(ok(big.on_new_order(
        limit_order(2, 200, Side::Buy, 10000, kHalf, TimeInForce::Ioc, 1001))));
    CHECK(big.traded_notional() == static_cast<Notional>(10000) * static_cast<Notional>(kHalf));
    CHECK(big.traded_notional() > static_cast<Notional>(~static_cast<Quantity>(0)));
    CHECK(big.filled_quantity() == static_cast<Notional>(kHalf));
    CHECK(big.audit());
}

// -----------------------------------------------------------------------------
// THE CORRUPTION TESTS.
//
// A detector with no test is a comment. Each test below reaches past the API through a
// named corrupt_* hook, breaks EXACTLY ONE invariant, and asserts the SPECIFIC name that
// comes back - which is a strictly stronger statement than "the checker returned false",
// and the only statement that proves the check-ordering documented on the Invariant enum.
//
// Every test starts by asserting the checker is CLEAN, because a corruption test that
// passes on an already-broken engine proves nothing at all.
//
// Each engine is thrown away immediately afterwards: a corrupted engine has no defined
// behaviour and nothing else may be asked of it.
// -----------------------------------------------------------------------------

// Bids at tick 0 (10000) and tick 10 (10050), plus a second order at tick 10 so that the
// queue-link and tail invariants have something to break. Both ticks live in the SAME 64-bit
// bitmap word, which matters for the summary-bit test.
void build_corruption_book(MatchingEngine& engine) {
    CHECK(ok(engine.on_new_order(order(1, 100, Side::Buy, 10000, 10, 1000))));
    CHECK(ok(engine.on_new_order(order(2, 100, Side::Buy, 10050, 20, 1001))));
    CHECK(ok(engine.on_new_order(order(3, 100, Side::Buy, 10050, 30, 1002))));
    CHECK(engine.check_invariants().clean());
    CHECK(engine.audit());
}

void test_corruption_of_the_bitmap_is_named() {
    harness::section("corruption: the two bitmap invariants, each in isolation");
    {
        RecordingSink sink;
        MatchingEngine engine(test_range(), 16, sink);
        build_corruption_book(engine);
        // Word 1 covers ticks 64..127 and is empty. Setting its SUMMARY bit breaks the
        // summary invariant without touching level 0, so no other check can see it first.
        engine.mutable_side_for_corruption(Side::Buy).corrupt_set_bitmap_summary_bit(1);
        const Violation bad = engine.check_invariants();
        CHECK(bad.code == Invariant::BitmapSummaryStale);
        CHECK(bad.side == Side::Buy);
        CHECK(!engine.audit());
    }
    {
        RecordingSink sink;
        MatchingEngine engine(test_range(), 16, sink);
        build_corruption_book(engine);
        // Clear the level-0 bit for tick 0. Tick 10 is in the same word so the word stays
        // non-zero and the summary stays consistent; and tick 0 is not the best bid, so the
        // cached best tick stays right. The ONLY thing wrong is occupancy.
        engine.mutable_side_for_corruption(Side::Buy).corrupt_clear_bitmap_bit(0);
        const Violation bad = engine.check_invariants();
        CHECK(bad.code == Invariant::BitmapOccupancyMismatch);
        CHECK(bad.tick == 0);
        // AND the navigation cross-check, which is the one property deliberately kept OUTSIDE
        // check_invariants(). This is its live proof: walking best-to-worst now finds one
        // occupied level where the array holds two.
        CHECK(!engine.side(Side::Buy).navigation_matches_occupancy());
        CHECK(!engine.audit());
    }
}

void test_corruption_of_level_contents_is_named() {
    harness::section("corruption: seven level and queue invariants, each in isolation");
    {
        RecordingSink sink;
        MatchingEngine engine(test_range(), 16, sink);
        build_corruption_book(engine);
        // Tick 50 is empty and stays empty (no head), so the bitmap still agrees. Only the
        // "an empty level is CLEAN" invariant can see the stray total.
        engine.mutable_side_for_corruption(Side::Buy).corrupt_level_total(50, 5);
        CHECK(engine.check_invariants().code == Invariant::EmptyLevelNotClean);
    }
    {
        RecordingSink sink;
        MatchingEngine engine(test_range(), 16, sink);
        build_corruption_book(engine);
        FlatBookSide& bids = engine.mutable_side_for_corruption(Side::Buy);
        bids.corrupt_node(bids.corrupt_head(0)).live = false;
        CHECK(engine.check_invariants().code == Invariant::DeadNodeInQueue);
    }
    {
        RecordingSink sink;
        MatchingEngine engine(test_range(), 16, sink);
        build_corruption_book(engine);
        FlatBookSide& bids = engine.mutable_side_for_corruption(Side::Buy);
        bids.corrupt_node(bids.corrupt_head(0)).remaining = 0;
        CHECK(engine.check_invariants().code == Invariant::ZeroQuantityResting);
    }
    {
        RecordingSink sink;
        MatchingEngine engine(test_range(), 16, sink);
        build_corruption_book(engine);
        FlatBookSide& bids = engine.mutable_side_for_corruption(Side::Buy);
        bids.corrupt_node(bids.corrupt_head(0)).side = Side::Sell;
        CHECK(engine.check_invariants().code == Invariant::NodeSideMismatch);
    }
    {
        RecordingSink sink;
        MatchingEngine engine(test_range(), 16, sink);
        build_corruption_book(engine);
        FlatBookSide& bids = engine.mutable_side_for_corruption(Side::Buy);
        bids.corrupt_node(bids.corrupt_head(0)).tick = 7;
        CHECK(engine.check_invariants().code == Invariant::NodeTickMismatch);
    }
    {
        RecordingSink sink;
        MatchingEngine engine(test_range(), 16, sink);
        build_corruption_book(engine);
        FlatBookSide& bids = engine.mutable_side_for_corruption(Side::Buy);
        // Tick 10 holds orders 2 then 3. Break the BACKWARD link of the second one: forward
        // traversal still works perfectly, which is exactly why a one-directional check is
        // not enough and why cancelling order 3 would then corrupt the queue silently.
        const NodeIndex head = bids.corrupt_head(10);
        const NodeIndex second = bids.corrupt_node(head).next;
        CHECK(second != kNullNode);
        bids.corrupt_node(second).prev = kNullNode;
        const Violation bad = engine.check_invariants();
        CHECK(bad.code == Invariant::QueueLinkBroken);
        CHECK(bad.tick == 10);
    }
    {
        RecordingSink sink;
        MatchingEngine engine(test_range(), 16, sink);
        build_corruption_book(engine);
        FlatBookSide& bids = engine.mutable_side_for_corruption(Side::Buy);
        bids.corrupt_level_tail(10, bids.corrupt_head(10));
        CHECK(engine.check_invariants().code == Invariant::QueueTailMismatch);
    }
    {
        RecordingSink sink;
        MatchingEngine engine(test_range(), 16, sink);
        build_corruption_book(engine);
        engine.mutable_side_for_corruption(Side::Buy).corrupt_level_total(10, 1);
        CHECK(engine.check_invariants().code == Invariant::LevelTotalMismatch);
    }
    {
        RecordingSink sink;
        MatchingEngine engine(test_range(), 16, sink);
        build_corruption_book(engine);
        engine.mutable_side_for_corruption(Side::Buy).corrupt_level_count(10, 1);
        CHECK(engine.check_invariants().code == Invariant::LevelCountMismatch);
    }
}

void test_corruption_of_side_aggregates_is_named() {
    harness::section("corruption: the three per-side aggregate invariants");
    {
        RecordingSink sink;
        MatchingEngine engine(test_range(), 16, sink);
        build_corruption_book(engine);
        engine.mutable_side_for_corruption(Side::Buy).corrupt_side_total(1);
        CHECK(engine.check_invariants().code == Invariant::SideTotalMismatch);
    }
    {
        RecordingSink sink;
        MatchingEngine engine(test_range(), 16, sink);
        build_corruption_book(engine);
        engine.mutable_side_for_corruption(Side::Buy).corrupt_side_order_count(1);
        CHECK(engine.check_invariants().code == Invariant::SideOrderCountMismatch);
    }
    {
        RecordingSink sink;
        MatchingEngine engine(test_range(), 16, sink);
        build_corruption_book(engine);
        // Tick 5 is empty, so a fresh search disagrees. This is the cache that makes the
        // touch O(1); the checker is what makes trusting it defensible.
        engine.mutable_side_for_corruption(Side::Buy).corrupt_best_tick(5);
        CHECK(engine.check_invariants().code == Invariant::CachedBestTickWrong);
    }
}

void test_corruption_of_the_node_pool_is_named() {
    harness::section("corruption: the four node-pool invariants, including DISJOINTNESS");
    {
        RecordingSink sink;
        MatchingEngine engine(test_range(), 16, sink);
        build_corruption_book(engine);
        engine.mutable_pool_for_corruption().corrupt_cycle_free_list();
        CHECK(engine.check_invariants().code == Invariant::FreeListCorrupt);
    }
    {
        RecordingSink sink;
        MatchingEngine engine(test_range(), 16, sink);
        build_corruption_book(engine);
        // THE ONE THAT MATTERS MOST: a node that is both live and on the free list will be
        // handed to a second order while the first is still in the book.
        NodePool& pool = engine.mutable_pool_for_corruption();
        const NodeIndex stolen = pool.corrupt_allocate_unlinked();
        CHECK(stolen != kNullNode);
        pool.corrupt_push_onto_free_list(stolen);
        const Violation bad = engine.check_invariants();
        CHECK(bad.code == Invariant::FreeListHoldsLiveNode);
        CHECK(bad.node == stolen);
    }
    {
        RecordingSink sink;
        MatchingEngine engine(test_range(), 16, sink);
        build_corruption_book(engine);
        engine.mutable_pool_for_corruption().corrupt_bump_free_count();
        CHECK(engine.check_invariants().code == Invariant::FreeListCountMismatch);
    }
    {
        RecordingSink sink;
        MatchingEngine engine(test_range(), 16, sink);
        build_corruption_book(engine);
        // Drop the free head on the floor: the list and its count stay consistent with each
        // other, so ONLY the live-flag count can notice. That is the point of having four
        // separate pool invariants instead of one.
        engine.mutable_pool_for_corruption().corrupt_orphan_free_head();
        CHECK(engine.check_invariants().code == Invariant::PoolLiveFlagCountMismatch);
    }
}

void test_corruption_of_the_order_index_is_named() {
    harness::section("corruption: the five order-index invariants, in both directions");
    {
        RecordingSink sink;
        MatchingEngine engine(test_range(), 16, sink);
        build_corruption_book(engine);
        OrderIndex& index = engine.mutable_index_for_corruption();
        // Find an id whose home bucket has four consecutive EMPTY slots, then write the entry
        // at the fourth. Probing from the home bucket stops at the first empty slot, so the
        // entry is unreachable - the failure mode of open addressing, and the one that makes
        // a later cancel silently fail to find a live order.
        const std::uint32_t mask = index.slot_count() - 1u;
        OrderId victim = kInvalidOrderId;
        std::uint32_t target = 0;
        for (OrderId candidate = 1000; candidate < 200000 && victim == kInvalidOrderId;
             ++candidate) {
            const std::uint32_t home = index.bucket_of(candidate);
            bool clear = true;
            for (std::uint32_t step = 0; step < 4; ++step) {
                if (index.slot_occupied((home + step) & mask)) {
                    clear = false;
                }
            }
            if (clear) {
                victim = candidate;
                target = (home + 3u) & mask;
            }
        }
        CHECK(victim != kInvalidOrderId);
        // Point it at a node that IS live and carries a different id, so that the only thing
        // wrong is reachability. The size_ is deliberately NOT bumped, because reachability is
        // checked before the count and this test exists to prove that ordering.
        index.corrupt_write_slot(target, victim, engine.index().find(1));
        CHECK(engine.check_invariants().code == Invariant::IndexProbeChainBroken);
    }
    {
        RecordingSink sink;
        MatchingEngine engine(test_range(), 16, sink);
        build_corruption_book(engine);
        engine.mutable_index_for_corruption().corrupt_bump_size();
        CHECK(engine.check_invariants().code == Invariant::IndexSizeMismatch);
    }
    {
        RecordingSink sink;
        MatchingEngine engine(test_range(), 16, sink);
        build_corruption_book(engine);
        // A LEAK: the order is still in the book, still holding quantity, and no longer
        // cancellable by anyone. The structural checks cannot see it, because the table is
        // perfectly consistent with itself; only the pool-to-index direction can.
        engine.mutable_index_for_corruption().corrupt_erase(2);
        const Violation bad = engine.check_invariants();
        CHECK(bad.code == Invariant::IndexMissingLiveOrder);
        CHECK(bad.order == 2);
    }
    {
        RecordingSink sink;
        MatchingEngine engine(test_range(), 16, sink);
        build_corruption_book(engine);
        const NodeIndex node_of_three = engine.index().find(3);
        engine.mutable_index_for_corruption().corrupt_repoint(2, node_of_three);
        const Violation bad = engine.check_invariants();
        CHECK(bad.code == Invariant::IndexPointsToWrongNode);
        CHECK(bad.order == 2);
    }
    {
        RecordingSink sink;
        MatchingEngine engine(test_range(), 16, sink);
        build_corruption_book(engine);
        // A DANGLING ENTRY: an id mapped to a node on the free list. A cancel for that id
        // would unlink a node that belongs to nobody, or later to somebody else. This is the
        // index-to-pool direction, which needs its own pass.
        const NodeIndex free_node = engine.pool().free_head();
        CHECK(free_node != kNullNode);
        engine.mutable_index_for_corruption().corrupt_insert(4242, free_node);
        const Violation bad = engine.check_invariants();
        CHECK(bad.code == Invariant::IndexPointsToDeadNode);
        CHECK(bad.order == 4242);
    }
}

void test_corruption_of_the_cross_structure_invariants_is_named() {
    harness::section("corruption: live counts, the poisoned accumulator, conservation, crossing");
    {
        RecordingSink sink;
        MatchingEngine engine(test_range(), 16, sink);
        build_corruption_book(engine);
        // A live, indexed node in NO queue. Both index passes are happy - the node is live
        // and the mapping is right - and the pool is internally consistent. Only counting the
        // same thing two independent ways catches it.
        engine.corrupt_orphan_live_indexed_node(4243, 5);
        CHECK(engine.check_invariants().code == Invariant::LiveOrderCountMismatch);
    }
    {
        // AccumulatorOverflowed, on an EMPTY engine so that nothing else is disturbed: push
        // entered_ to within 5 of wrapping, then rest 10 lots. The checked_add fails, the
        // accumulator is left untouched, and the flag is sticky.
        RecordingSink sink;
        MatchingEngine engine(test_range(), 16, sink);
        CHECK(engine.check_invariants().clean());
        engine.corrupt_saturate_entered(5);
        CHECK(engine.check_invariants().clean());  // still consistent: nothing has entered
        CHECK(!engine.accumulator_overflow());
        CHECK(ok(engine.on_new_order(order(1, 100, Side::Buy, 10000, 10, 1000))));
        CHECK(engine.accumulator_overflow());
        // The NAME reported is the cause, not the symptom: conservation is also broken now,
        // and AccumulatorOverflowed is checked first precisely so the report says why.
        CHECK(engine.check_invariants().code == Invariant::AccumulatorOverflowed);
    }
    {
        // The second, independent way to poison the ledger: the 128-bit notional accumulator.
        RecordingSink sink;
        MatchingEngine engine(test_range(), 16, sink);
        const Notional kMax128 = ~static_cast<Notional>(0);
        engine.corrupt_preset_traded_notional(kMax128 - 100000);
        CHECK(engine.check_invariants().clean());
        CHECK(ok(engine.on_new_order(order(1, 100, Side::Sell, 10100, 10, 1000))));
        CHECK(ok(engine.on_new_order(order(2, 200, Side::Buy, 10100, 10, 1001))));
        // 10100 * 10 == 101000 > 100000, so the running sum wraps and is refused. The product
        // itself was fine; it is the ACCUMULATION that failed, which is why account_notional
        // checks twice.
        CHECK(engine.accumulator_overflow());
        CHECK(engine.traded_notional() == kMax128 - 100000);  // untouched on failure
        CHECK(engine.check_invariants().code == Invariant::AccumulatorOverflowed);
    }
    {
        RecordingSink sink;
        MatchingEngine engine(test_range(), 16, sink);
        build_corruption_book(engine);
        // Quantity that filled but never entered: the shape of a leak in any code path that
        // moves quantity without telling the ledger. Step 6 added four such paths, which is
        // exactly why this invariant exists.
        engine.corrupt_bump_filled(1);
        CHECK(!engine.accumulator_overflow());
        CHECK(engine.check_invariants().code == Invariant::QuantityNotConserved);
    }
    {
        RecordingSink sink;
        MatchingEngine engine(test_range(), 16, sink);
        CHECK(ok(engine.on_new_order(order(1, 200, Side::Sell, 10100, 10, 1000))));
        CHECK(engine.check_invariants().clean());
        // Rest a BID above the best offer without matching it. Every structure is internally
        // perfect; the book as a whole is a lie. This is the invariant that is about the
        // MARKET rather than about the data structures, and the only one a participant could
        // observe directly.
        engine.corrupt_rest_without_matching(order(2, 100, Side::Buy, 10200, 5, 1001));
        CHECK(engine.check_invariants().code == Invariant::BookCrossed);
        Price bid = 0;
        Price ask = 0;
        CHECK(engine.best_bid(bid) && engine.best_ask(ask) && bid > ask);
    }
    {
        // A LOCKED book - bid EQUAL to ask - is a genuinely different reachable state from a
        // crossed one, and a checker written as `bid > ask` would pass it happily. It gets its
        // own engine and its own assertion; it reports the same name because the market-facing
        // fault is the same one: two orders that must have traded did not.
        RecordingSink sink;
        MatchingEngine engine(test_range(), 16, sink);
        CHECK(ok(engine.on_new_order(order(1, 200, Side::Sell, 10100, 10, 1000))));
        engine.corrupt_rest_without_matching(order(2, 100, Side::Buy, 10100, 5, 1001));
        Price bid = 0;
        Price ask = 0;
        CHECK(engine.best_bid(bid) && engine.best_ask(ask) && bid == ask);
        CHECK(engine.check_invariants().code == Invariant::BookCrossed);
    }
}

void test_navigation_matches_occupancy_on_a_deep_book() {
    harness::section("the navigation cross-check, positively, on a book of many levels");
    // Why this is not one of the named invariants: it does not describe a piece of STATE, it
    // re-derives the level walk using the bitmap navigation helpers and compares the count.
    // It is a check on the CODE the sweep uses rather than on the data the sweep reads, which
    // is a different kind of statement and belongs outside check_invariants(). Its failing
    // case is asserted in the bitmap corruption test above.
    RecordingSink sink;
    MatchingEngine engine(test_range(), 64, sink);
    OrderId id = 1;
    for (TickIndex tick = 0; tick < 40; tick += 3) {
        CHECK(ok(engine.on_new_order(order(id, 100, Side::Buy, test_range().to_price(tick),
                                           1 + tick, 1000 + static_cast<Timestamp>(tick)))));
        ++id;
    }
    for (TickIndex tick = 60; tick < 199; tick += 17) {
        CHECK(ok(engine.on_new_order(order(id, 200, Side::Sell, test_range().to_price(tick),
                                           1 + tick, 2000 + static_cast<Timestamp>(tick)))));
        ++id;
    }
    CHECK(engine.side(Side::Buy).navigation_matches_occupancy());
    CHECK(engine.side(Side::Sell).navigation_matches_occupancy());
    CHECK(engine.check_invariants().clean());
    CHECK(engine.audit());
    // Non-vacuity: the walk really had many levels to walk.
    CHECK(engine.side(Side::Buy).live_orders() == 14);
    CHECK(engine.side(Side::Sell).live_orders() == 9);
}

void test_engine_set_routes_by_instrument_and_shares_nothing() {
    harness::section("EngineSet: one engine per instrument, and separate everything");
    RecordingSink sink;
    const std::vector<InstrumentId> instruments{5, 1, 4, 2, 3};
    EngineSet set(instruments, test_range(), 16, sink, 3, 6);

    CHECK(set.shard_count() == 3);
    CHECK(set.instrument_count() == 5);
    // Sorted, because lookup is a binary search over a contiguous array: no hashing, no
    // pointer chasing, and a cache line that holds several candidates at once.
    CHECK(set.instrument_at(0) == 1 && set.instrument_at(4) == 5);
    CHECK(set.shard_of(1) == 1 && set.shard_of(2) == 2 && set.shard_of(3) == 0);
    CHECK(set.shard_of(4) == 1 && set.shard_of(5) == 2);
    CHECK(set.find(3) != nullptr);
    CHECK(set.find(99) == nullptr);
    CHECK(set.find(3)->max_protection_ticks() == 6);

    // AN UNKNOWN INSTRUMENT PUBLISHES NOTHING AND CONSUMES NOTHING. Both halves matter: a
    // rejection with no sequence number is answerable over the session channel, while a
    // rejection that consumed a number from some shared space would reintroduce the global
    // counter the whole design exists to avoid.
    CHECK(set.on_new_order(99, order(1, 100, Side::Buy, 10000, 10, 1000)) ==
          Status::UnknownInstrument);
    CHECK(set.on_cancel(99, 1, 100) == Status::UnknownInstrument);
    CHECK(set.on_amend(99, amend_cmd(1, 100, 10000, 5, 1001)) == Status::UnknownInstrument);
    CHECK(sink.events.empty());
    bool nothing_consumed = true;
    for (std::size_t i = 0; i < set.instrument_count(); ++i) {
        if (set.find(set.instrument_at(i))->sequence_issued() != 0) {
            nothing_consumed = false;
        }
    }
    CHECK(nothing_consumed);

    // THE SAME ORDER ID IN TWO INSTRUMENTS. Both are accepted, because id spaces are
    // per-engine. A venue with a global id space would have to arbitrate between shards on
    // every single order, and the shards would no longer be independent.
    CHECK(ok(set.on_new_order(2, order(7, 100, Side::Buy, 10000, 10, 2000))));
    CHECK(ok(set.on_new_order(4, order(7, 100, Side::Sell, 10500, 10, 2001))));
    CHECK(set.find(2)->live_orders() == 1);
    CHECK(set.find(4)->live_orders() == 1);
    CHECK(set.find(3)->live_orders() == 0);
    // And a cancel routed to the WRONG instrument does not find it, which is the observable
    // consequence of "no shared mutable state".
    CHECK(set.on_cancel(3, 7, 100) == Status::UnknownOrderId);
    CHECK(ok(set.on_cancel(2, 7, 100)));
    CHECK(set.find(4)->live_orders() == 1);

    // Sequence spaces are also per-engine, so instrument 4's first event is number 1 even
    // though instrument 2 published earlier in wall-clock order. A consumer therefore
    // subscribes to a (instrument, seq) stream, never to a global one.
    CHECK(set.find(4)->sequence_issued() == 2);
    CHECK(set.find(2)->sequence_issued() == 4);  // 2 for the rest, 2 for the cancel
    CHECK(sink.nth(EventKind::LevelUpdate, 0)->seq == 1);
    CHECK(sink.nth(EventKind::LevelUpdate, 1)->seq == 1);

    // Shard occupancy, counted rather than assumed: modulo assignment is only defensible if
    // somebody has looked at what it produces.
    std::vector<std::uint32_t> per_shard(set.shard_count(), 0);
    for (std::size_t i = 0; i < set.instrument_count(); ++i) {
        ++per_shard[set.shard_of(set.instrument_at(i))];
    }
    CHECK(per_shard[0] == 1 && per_shard[1] == 2 && per_shard[2] == 2);
    CHECK(set.audit());
}

// -----------------------------------------------------------------------------
// SECTION 12: THE RANDOMISED DIFFERENTIAL SESSION.
//
// This is the same machine as step 5's, extended in exactly one direction: every command now
// also carries a SelfTradePolicy drawn at random, and there are only FOUR owners in the whole
// session, so collisions between an aggressor and its own resting orders are common rather
// than rare. Everything else is deliberately unchanged, because a differential harness whose
// generator is rewritten at every step is a harness whose earlier coverage silently
// evaporates.
//
// Three things are compared per command, and the third one is the one that catches the class
// of bug this step could plausibly introduce:
//   1. the STATUS, exactly;
//   2. the trade stream, leg by leg: counterparty, price, quantity, resting-fully-filled;
//   3. engine.audit() - the full named-invariant checker plus the navigation cross-check -
//      after EVERY command, so a structure broken by a prevention path is caught on the
//      command that broke it and not 4000 commands later.
// And two things are compared once at the end:
//   4. the terminal QUEUE ORDER at every price on both sides, as a string;
//   5. the cumulative prevention totals: quantity killed on the aggressor's side and
//      quantity removed from the book, which is how a policy that gets the right trades by
//      destroying the wrong order gets caught.
//
// WHY THE ORACLE IS WORTH ITS WEIGHT. The oracle is a std::map of std::deque: the obvious,
// slow, obviously-correct book. It shares no code with the engine. Prevention is where that
// independence pays, because the engine's sweep loop had to grow four new exit shapes inside
// a loop that previously only ever consumed the head, and "it still compiles and the trades
// still balance" is not evidence that the queue behind the collision survived.
// -----------------------------------------------------------------------------

void test_differential_against_the_extended_oracle() {
    harness::section("randomised differential session: engine vs std::map oracle, with STP");

    constexpr std::uint32_t kCapacity = 96;
    constexpr std::uint32_t kProtectionCap = 6;
    constexpr int kCommands = 9000;

    RecordingSink sink;
    MatchingEngine engine(test_range(), kCapacity, sink, kProtectionCap);
    oracle::Model model(test_range(), kCapacity, kProtectionCap);

    // The LCG, spelled out. Not std::mt19937 and absolutely not std::random_device: a
    // differential session whose failures cannot be replayed is a rumour, not a test. The
    // seed is a literal so that a failure is reproducible by rerunning the same binary, and
    // the results file records the other seeds this session was verified against.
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
    // be. Entries can go stale (the order fills, or an amend consumes it, or prevention
    // removes it), which is why a command that comes back UnknownOrderId prunes its entry.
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

    // STEP 6'S OWN COUNTERS.
    //   policy_used[p]  : commands issued carrying policy p.
    //   policy_fired[p] : commands under policy p that published at least one Stp cancel.
    //                     policy_fired[0] must stay at exactly zero: None never prevents.
    //   printed_self_trades : trades whose two sides are the SAME client. Only reachable
    //                     under None, and its non-vacuity is what proves the other four
    //                     policies are being compared against a book that really does put
    //                     participants in front of their own orders.
    int policy_used[5] = {0, 0, 0, 0, 0};
    int policy_fired[5] = {0, 0, 0, 0, 0};
    int printed_self_trades = 0;
    // Cumulative prevention quantities, derived from the PUBLISHED stream on the engine side
    // and from the model's own counters on the other. Deriving the engine's number from its
    // events rather than from an internal counter is the point: it checks that what the
    // engine told the world matches what it did.
    Quantity engine_stp_aggressor = 0;
    Quantity engine_stp_resting = 0;

    for (int command = 0; command < kCommands; ++command) {
        sink.clear();
        expected.clear();
        const Timestamp ts = 100000 + static_cast<Timestamp>(command);
        const std::uint32_t roll = next_rand() % 100u;
        // One draw per command, before the branch, so that the policy distribution does not
        // depend on which command shape was chosen.
        const std::uint32_t policy_roll = next_rand() % 5u;
        const SelfTradePolicy policy = static_cast<SelfTradePolicy>(policy_roll);

        Status engine_status = Status::Ok;
        Status model_status = Status::Ok;
        bool issued = false;
        OrderId aggressor_id = kInvalidOrderId;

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
            // FOUR clients only. Step 5 also used four, but nothing depended on it; here it
            // is load-bearing, because with four owners and a book around fifty orders deep
            // an aggressor meets one of its own resting orders constantly, including in the
            // middle of a sweep.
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
            const NewOrder cmd = stp_limit_order(id, client, s, price, qty, tif, policy, ts);
            aggressor_id = id;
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
            // remainder, a rejected Fok and an aggressor killed by CancelNewest all left
            // nothing behind, and remembering them would just fill the harness with ids that
            // can only ever produce UnknownOrderId.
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
            NewOrder cmd = market_order(id, client, s, qty, protection, tif, ts);
            cmd.stp = policy;
            aggressor_id = id;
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
                // A REPRICE, which loses priority and may cross the spread and trade - and,
                // now, may collide with the amender's OWN resting orders on the far side,
                // which is the path where an amend has to carry a policy at all.
                new_price = test_range().to_price(40u +
                                                  static_cast<TickIndex>(next_rand() % 60u));
            }
            const AmendOrder cmd = stp_amend(target.id, client, new_price, new_qty, policy, ts);
            aggressor_id = target.id;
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
        // A cancel carries no policy, so counting it as "policy used" would inflate the
        // distribution with commands that could never prevent anything.
        const bool carried_policy = roll < 84u;
        if (carried_policy) {
            ++policy_used[policy_roll];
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
                if (ev != nullptr && ev->client == ev->counterparty_client) {
                    ++printed_self_trades;
                }
            }
        }

        // Book-keeping counters that make the session's non-vacuity assertions meaningful,
        // plus the prevention totals. The split between aggressor-side and resting-side is
        // made on the cancelled order's ID, which is the only information a market
        // participant would have either.
        bool fired = false;
        for (std::size_t i = 0; i < sink.count(EventKind::OrderCanceled); ++i) {
            const Event* ev = sink.nth(EventKind::OrderCanceled, i);
            if (ev == nullptr) {
                continue;
            }
            if (ev->reason == CancelReason::IocRemainder) {
                ++ioc_remainder_cancels;
            } else if (ev->reason == CancelReason::EngineCapacity) {
                ++capacity_cancels;
            } else if (ev->reason == CancelReason::SelfTradePrevention) {
                fired = true;
                if (ev->order_id == aggressor_id) {
                    engine_stp_aggressor += ev->quantity;
                } else {
                    engine_stp_resting += ev->quantity;
                }
            }
        }
        if (fired && carried_policy) {
            ++policy_fired[policy_roll];
        }
        if (roll >= 52u && roll < 63u && engine_status == Status::Ok && engine_trades > 0 &&
            sink.count(EventKind::OrderCanceled) > 0) {
            ++market_partials;
        }

        if (!engine.audit()) {
            ++audit_failures;
            if (audit_failures == 1) {
                std::printf("  first audit failure at command %d: %s\n", command,
                            to_string(engine.check_invariants().code));
            }
        }
    }

    // TERMINAL QUEUE-ORDER COMPARISON: every price, both sides, head-first order and
    // remaining quantity. This is the assertion that would fail if the amend priority rule
    // or a prevention path were implemented differently in the two models, even when every
    // trade had matched. DecrementAndCancel makes it sharper than it was in step 5, because
    // that policy's whole job is to leave a PARTIALLY reduced order in place, and getting the
    // reduction right while getting the queue position wrong is a real, plausible bug.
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
    std::printf("  stp used:  none=%d newest=%d oldest=%d both=%d decrement=%d\n",
                policy_used[0], policy_used[1], policy_used[2], policy_used[3],
                policy_used[4]);
    std::printf("  stp fired: none=%d newest=%d oldest=%d both=%d decrement=%d\n",
                policy_fired[0], policy_fired[1], policy_fired[2], policy_fired[3],
                policy_fired[4]);
    std::printf("  stp quantity: aggressor engine=%llu model=%llu | "
                "resting engine=%llu model=%llu\n",
                static_cast<unsigned long long>(engine_stp_aggressor),
                static_cast<unsigned long long>(model.stp_aggressor_canceled()),
                static_cast<unsigned long long>(engine_stp_resting),
                static_cast<unsigned long long>(model.stp_resting_removed()));
    std::printf("  compared: trades=%d printed-self-trades=%d status-mismatches=%d "
                "trade-mismatches=%d queue-mismatches=%d audit-failures=%d\n",
                compared_trades, printed_self_trades, status_mismatches, trade_mismatches,
                queue_mismatches, audit_failures);
    std::printf("  terminal: engine live=%zu model live=%zu notional=%llu(low64)\n",
                engine.live_orders(), model.live_count(),
                static_cast<unsigned long long>(engine.traded_notional() &
                                                static_cast<Notional>(~0ull)));

    // The actual assertions.
    CHECK(status_mismatches == 0);
    CHECK(trade_mismatches == 0);
    CHECK(queue_mismatches == 0);
    CHECK(audit_failures == 0);
    CHECK(engine.live_orders() == model.live_count());
    CHECK(engine.pool().live_count() == engine.index().size());
    CHECK(engine_stp_aggressor == model.stp_aggressor_canceled());
    CHECK(engine_stp_resting == model.stp_resting_removed());
    CHECK(!engine.accumulator_overflow());
    CHECK(engine.audit());

    // NON-VACUITY. Every one of these would still be true of a session that silently did
    // nothing interesting, which is the failure mode of every randomised test ever written.
    // Each number below was read off a real run and then floored well below it.
    CHECK(compared_trades > 1500);
    CHECK(gtc_orders > 1500 && ioc_orders > 500 && fok_orders > 500);
    // Step 5's floor here was 100 and it was too tight: with a policy on every command, a
    // Fok that step 5 would have filled by trading with itself is now often infeasible, and
    // one of the six seeds this file was verified against produced 98. The floor moved to 50,
    // below the minimum observed over all six seeds. That is setting a non-vacuity floor
    // correctly, not weakening a comparison: the differential assertions above are exact and
    // were zero on every seed.
    CHECK(fok_fills > 50);        // Fok that filled completely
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

    // STEP 6'S OWN NON-VACUITY, which is the part that matters here. All five policies were
    // used, FOUR of them actually prevented something, and None printed self-trades - which
    // is simultaneously the proof that the generator really does aim participants at their
    // own orders and the proof that None still means what steps 1 to 5 did.
    CHECK(policy_used[0] > 1000 && policy_used[1] > 1000 && policy_used[2] > 1000 &&
          policy_used[3] > 1000 && policy_used[4] > 1000);
    CHECK(policy_fired[0] == 0);  // None NEVER prevents. Exact, not a floor.
    CHECK(policy_fired[1] > 50);
    CHECK(policy_fired[2] > 50);
    CHECK(policy_fired[3] > 50);
    CHECK(policy_fired[4] > 50);
    CHECK(printed_self_trades > 50);
    CHECK(engine_stp_aggressor > 500);
    CHECK(engine_stp_resting > 500);
}

}  // namespace

int main() {
    std::printf("=============================================================\n");
    std::printf(" STEP 6: the correctness-and-compliance layer.\n");
    std::printf("   self-trade prevention, all five policies, per command\n");
    std::printf("   a monotonic sequencer: seq and cause_seq on every event\n");
    std::printf("   a NAMED-violation invariant checker, with corruption tests\n");
    std::printf("   overflow-checked arithmetic, including 128-bit notional\n");
    std::printf("   instrument sharding with the thread ownership written down\n");
    std::printf(" Learning: an engine is defensible when a violated invariant\n");
    std::printf(" has a NAME and a test that deliberately causes it.\n");
    std::printf("=============================================================\n");

    // ---- PART A: everything steps 1 to 5 established, reproduced ----
    test_tick_range_conversion_and_refusals();
    test_node_pool_free_list_and_reuse();
    test_order_index_probing_and_backward_shift_deletion();
    test_level_bitmap_navigation();
    test_intrusive_queue_keeps_fifo_order_through_churn();
    test_cached_best_tick_tracks_the_touch();
    test_sweep_semantics_are_unchanged_from_step_three();
    test_pool_exhaustion_is_reported_not_allocated_around();
    test_off_grid_and_out_of_band_orders_are_refused();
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

    // ---- PART B: step 6 ----
    test_self_trade_none_is_a_deliberate_choice_with_a_name();
    test_self_trade_cancel_newest_kills_the_aggressor();
    test_self_trade_cancel_oldest_removes_the_resting_order_and_continues();
    test_self_trade_cancel_both_destroys_two_orders();
    test_self_trade_decrement_and_cancel_is_the_fair_one();
    test_self_trade_mid_sweep_continuation_is_the_hard_case();
    test_self_trade_prevention_changes_feasibility();
    test_self_trade_policy_survives_an_amend();
    test_sequencing_is_monotonic_and_causally_tagged();
    test_sequencing_of_rejections_and_of_commands_that_publish_nothing();
    test_checked_arithmetic_at_the_real_boundaries();
    test_quantity_overflow_is_refused_before_any_mutation();
    test_notional_accumulates_in_128_bits();
    test_corruption_of_the_bitmap_is_named();
    test_corruption_of_level_contents_is_named();
    test_corruption_of_side_aggregates_is_named();
    test_corruption_of_the_node_pool_is_named();
    test_corruption_of_the_order_index_is_named();
    test_corruption_of_the_cross_structure_invariants_is_named();
    test_navigation_matches_occupancy_on_a_deep_book();
    test_engine_set_routes_by_instrument_and_shares_nothing();

    test_differential_against_the_extended_oracle();

    const int rc = harness::report("STEP 6");

    std::printf("\nWhat a real production engine still needs beyond step 6.\n");
    std::printf("This is remaining SCOPE, honestly labelled. None of it is\n");
    std::printf("implemented here, and none of it is hinted at by a stub.\n");
    std::printf("\n");
    std::printf("  PERSISTENCE AND REPLAY. Every command and every published\n");
    std::printf("  event must reach durable storage before the event is\n");
    std::printf("  visible, and the engine must be restartable from that log\n");
    std::printf("  to a bit-identical state. Step 6 has the two properties\n");
    std::printf("  that make this POSSIBLE - determinism and a monotonic\n");
    std::printf("  sequence number - and none of the machinery: no journal,\n");
    std::printf("  no snapshot, no recovery mode, no fsync discipline, no\n");
    std::printf("  answer to what a sequence number means after a restart.\n");
    std::printf("\n");
    std::printf("  DROP-COPY AND AUDIT TRAIL. Regulators require an\n");
    std::printf("  independent copy of every fill, and firms require a private\n");
    std::printf("  copy of their own activity. That is a second, differently\n");
    std::printf("  shaped, differently reliable consumer of the same event\n");
    std::printf("  stream, with its own gap-fill protocol.\n");
    std::printf("\n");
    std::printf("  SESSIONS, STATES AND AUCTIONS. A real book is not always\n");
    std::printf("  continuously matching. Pre-open accepts orders and matches\n");
    std::printf("  nothing; an opening auction computes one price that\n");
    std::printf("  maximises executed volume and crosses the whole book at\n");
    std::printf("  it; halts, volatility interruptions and closing auctions\n");
    std::printf("  each have their own rules. That is a state machine ABOVE\n");
    std::printf("  the matcher, and the auction price calculation is a\n");
    std::printf("  different algorithm from anything in this file.\n");
    std::printf("\n");
    std::printf("  PRE-TRADE RISK AND LIMITS. Per-client order rate limits,\n");
    std::printf("  position and notional caps, price collars, kill switches,\n");
    std::printf("  mandatory market-maker quoting obligations. Step 6 checks\n");
    std::printf("  that a client owns the order it is cancelling and nothing\n");
    std::printf("  else about who they are or what they are allowed to do.\n");
    std::printf("\n");
    std::printf("  MARKET-DATA PUBLICATION. The book here publishes absolute\n");
    std::printf("  per-level updates to one in-process sink. A venue publishes\n");
    std::printf("  a conflated depth feed, a top-of-book feed and a trade\n");
    std::printf("  tape, over UDP multicast, with sequence numbers, gap-fill\n");
    std::printf("  and periodic snapshots, in a wire format, at rates where\n");
    std::printf("  the serialisation cost matters as much as the matching.\n");
    std::printf("\n");
    std::printf("  HIGH AVAILABILITY. One engine per shard and one thread per\n");
    std::printf("  engine is the right ownership model and says nothing about\n");
    std::printf("  what happens when the machine dies. Real venues run\n");
    std::printf("  primary and backup in lockstep on the same input sequence,\n");
    std::printf("  with a failover that must not duplicate or lose a single\n");
    std::printf("  event - which is where determinism stops being a nice\n");
    std::printf("  property and becomes the entire mechanism.\n");
    std::printf("\n");
    std::printf("  And the thing this series never measured: LATENCY. Not one\n");
    std::printf("  number in these six files is a measurement. Every\n");
    std::printf("  performance claim here is a claim about ALGORITHMIC shape -\n");
    std::printf("  O(1) lookups, no allocation on the hot path, cache-friendly\n");
    std::printf("  layout - and the honest next step is a benchmark harness\n");
    std::printf("  with percentiles on a pinned core, which would be step 7.\n");
    return rc;
}
