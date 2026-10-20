// =============================================================================
// MatchingEngine2.cpp - STEP 2: two sides, and the crossing loop at one price.
//
// Build and run alone:
//   g++ -std=c++20 -Wall -Wextra -Werror -o step2 MatchingEngine2.cpp && ./step2
//
// -----------------------------------------------------------------------------
// WHAT PROBLEM THIS STEP SOLVES THAT STEP 1 COULD NOT
//
// Step 1 had one side, so nothing could ever trade. It was a parking lot, not a market.
// The moment a second side exists, a question appears that step 1 never had to answer:
//
//   An order arrives. Does it REST, or does it TRADE?
//
// That single branch is the heart of a matching engine, and it introduces the two words
// everything else is defined against:
//
//   RESTING   - already in the book, waiting, providing liquidity, has a queue position.
//   AGGRESSOR - the order arriving now, taking liquidity, has no queue position yet and
//               may never get one.
//
// Note that this is a property of the MOMENT, not of the order. The same order object is
// an aggressor for as long as it is being processed and becomes a resting order if any
// of it survives. Conflating the two is how engines end up with an order that trades
// against itself, or a "resting" order that was never actually inserted.
//
// The second thing this step forces is an EVENT STREAM. In step 1 a caller could learn
// everything from the return value, because the only outcomes were "resting now" or
// "rejected". Once an order can partially fill against three counterparties, the return
// value cannot carry the answer: there are multiple counterparties, each of whom must be
// told, and a public feed that must be told too. So the engine gains an output side, and
// with it the distinction the whole architecture rests on:
//
//   COMMAND - an input. A request. May be refused. Named in the imperative: NewOrder.
//   EVENT   - an output. A FACT that has already happened and cannot be un-happened.
//             Named in the past tense: OrderAccepted, Trade, OrderCanceled.
//
// Status codes answer "did you accept my command". Events answer "what happened to my
// order". Those are different questions with different audiences, and step 2 is where
// keeping them apart starts to pay.
//
// WHAT I AM LEARNING IN THIS STEP
//
//   1. The crossing predicate, and why it is >= for a buy and <= for a sell.
//   2. Why the trade happens at the RESTING order's price, never the aggressor's.
//   3. The loop shape: consume the front of the opposite queue until the aggressor is
//      exhausted or the queue is empty, whichever comes first, then decide what to do
//      with any remainder.
//   4. Command versus event, and why a rejected command still publishes an event.
//   5. The cancel-versus-fill race, made real: an order can be gone by the time its
//      cancel lands, and the engine must answer that honestly and cheaply.
//   6. Why an engine with two sides needs an invariant that step 1 could not violate:
//      THE BOOK MUST NEVER BE CROSSED. If a buy and a sell that could trade are both
//      resting, the engine failed to do its only job.
//
// WHAT NEW MECHANISM IS INTRODUCED AND WHY IT IS UNAVOIDABLE
//
//   The aggressive path: a loop that repeatedly takes the front of the opposite queue,
//   computes min(aggressor remaining, resting remaining), emits a Trade, and removes the
//   resting order if it reached exactly zero.
//
//   Unavoidable because "fill as much as possible against the best available liquidity"
//   is not expressible as a single operation: the aggressor's quantity and the resting
//   order's quantity are independent, so ONE incoming order produces N executions, and N
//   is only known by walking. The loop is the definition, not an optimisation.
//
// WHAT IS DELIBERATELY STILL MISSING
//
//   - ONE PRICE. Both queues live at the same single tick. There is therefore no price
//     priority, no notion of "best" bid or ask beyond "the only one", and no sweeping
//     across levels. Step 3 adds the price dimension and the sweep.
//   - Because there is only one price, an aggressor whose limit is strictly BETTER than
//     that price cannot rest its remainder anywhere, and this file cancels it with an
//     explicit reason (NoRestingPrice). That is not a design choice I would defend on a
//     real venue: it is the STRUCTURE'S LIMIT showing up as user-visible behaviour, and
//     it is precisely the pressure that forces step 3. Reporting it loudly is better than
//     silently resting the order at the wrong price.
//   - Cancel is still an O(n) linear search, now over two queues. Step 4 fixes it.
//   - No time in force: every remainder that CAN rest, does. IOC and FOK are step 5.
//   - No amend beyond the reduce from step 1. Step 5 owns amend properly.
//   - No self-trade prevention: a client can and will trade with itself in this file,
//     and one test proves it. Step 6 adds the policies.
//   - No sequence numbers on events. A consumer therefore cannot detect a gap. Step 6.
//   - No overflow-checked arithmetic. Step 6.
//
// WAS STEP 1 WRONG, OR MERELY NARROWER?
//
//   MERELY NARROWER, and it is worth being precise about why. Step 1's queue keeps every
//   promise it makes: append at the back, consume from the front, cancel without
//   reordering the survivors. All of that code survives into step 2 UNCHANGED and is
//   still correct. What step 2 adds is a second instance of it plus a rule for making
//   them interact. Nothing was rewritten because nothing was wrong; the scope grew from
//   "hold orders" to "hold orders and decide when two of them are compatible".
// =============================================================================

#include <cstdint>
#include <cstdio>
#include <string>
#include <vector>

// =============================================================================
// SECTION 0: minimal self-verifying test harness (reproduced from step 1).
// Not <cassert>: assert() disappears under NDEBUG, and a demo that silently stops
// checking itself is worse than one with no checks, because it still looks convincing.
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
// SECTION 1: types (reproduced from step 1, plus Side and the event vocabulary).
//
// Integers only for prices and quantities: a price is a COUNT OF TICKS, the matching
// decision is an exact comparison, and a replay must be bit-identical on every machine.
// Floating point fails all three.
// =============================================================================
using Price = std::int64_t;
using Quantity = std::uint64_t;
using OrderId = std::uint64_t;
using ClientId = std::uint32_t;
using Timestamp = std::int64_t;

constexpr OrderId kInvalidOrderId = 0;
constexpr ClientId kInvalidClientId = 0;

// NEW IN STEP 2.
//
// Why an enum and not a bool `is_buy`: the two sides are not opposites of each other in
// code even though they are in economics. Every comparison flips direction, and `if
// (is_buy)` scattered through a sweep is where sign errors live. A named enum plus a
// single `opposite()` helper and a single `crosses()` helper concentrates all the
// direction-dependence in one place that can be tested on its own.
enum class Side : std::uint8_t { Buy = 0, Sell = 1 };

[[nodiscard]] constexpr Side opposite(Side s) noexcept {
    return s == Side::Buy ? Side::Sell : Side::Buy;
}

[[nodiscard]] constexpr const char* to_string(Side s) noexcept {
    return s == Side::Buy ? "Buy" : "Sell";
}

// THE CROSSING PREDICATE. The single most important three lines in the file.
//
// A limit price is a WORST ACCEPTABLE price, not a target:
//   a buy at 100 means "pay 100 or less";
//   a sell at 100 means "receive 100 or more".
// So a buy crosses a resting sell when the buy's limit is at or above the sell's price,
// and a sell crosses a resting buy when the sell's limit is at or below the buy's price.
//
// Both use >= / <= rather than > / <, because equal prices DO trade. That is not a
// convention, it is what makes a market clear: if a bid of 100 and an ask of 100 both
// rested, the book would be LOCKED and every participant would see two orders that
// obviously should have traded. Getting this to a strict inequality is a classic bug that
// produces a book which looks almost right and never crosses at the touch.
[[nodiscard]] constexpr bool crosses(Side aggressor_side, Price aggressor_limit,
                                     Price resting_price) noexcept {
    return aggressor_side == Side::Buy ? (aggressor_limit >= resting_price)
                                       : (aggressor_limit <= resting_price);
}

enum class Status : std::uint8_t {
    Ok = 0,
    ZeroQuantity,
    DuplicateOrderId,
    UnknownOrderId,
    NotOrderOwner,
    BookFull,
    // NEW IN STEP 2: the price dimension exists, barely.
    NoRestingPrice,  // the order cannot rest at the only price this book has
};

[[nodiscard]] constexpr bool ok(Status s) noexcept { return s == Status::Ok; }

[[nodiscard]] constexpr const char* to_string(Status s) noexcept {
    switch (s) {
        case Status::Ok: return "Ok";
        case Status::ZeroQuantity: return "ZeroQuantity";
        case Status::DuplicateOrderId: return "DuplicateOrderId";
        case Status::UnknownOrderId: return "UnknownOrderId";
        case Status::NotOrderOwner: return "NotOrderOwner";
        case Status::BookFull: return "BookFull";
        case Status::NoRestingPrice: return "NoRestingPrice";
    }
    return "??";
}

// Why an order is no longer in the book. NEW IN STEP 2.
//
// A consumer that only learns "this order is gone" cannot tell a withdrawal from a
// venue-initiated removal, and those have completely different meanings to a risk system.
// So every removal that is not a fill carries a reason. In this file only two reasons can
// occur; the enum exists to establish the SHAPE, and every value listed here is
// reachable and asserted in the tests below. (A value that nothing can produce would be
// dead code pretending to be a feature.)
enum class CancelReason : std::uint8_t {
    UserRequest = 0,   // the client asked
    NoRestingPrice,    // the remainder had nowhere to rest in this step's structure
};

[[nodiscard]] constexpr const char* to_string(CancelReason r) noexcept {
    switch (r) {
        case CancelReason::UserRequest: return "UserRequest";
        case CancelReason::NoRestingPrice: return "NoRestingPrice";
    }
    return "??";
}

struct RestingOrder {
    OrderId id = kInvalidOrderId;
    ClientId client = kInvalidClientId;
    Quantity remaining = 0;
    Timestamp entry_ts = 0;  // audit only; PRIORITY IS QUEUE POSITION, never a timestamp

    [[nodiscard]] bool live() const noexcept { return id != kInvalidOrderId; }
};

// An inbound command. Data only: no behaviour, no clock read, no allocation. Everything
// the engine needs to decide the outcome is IN here, which is what makes replay exact.
struct NewOrder {
    OrderId id = kInvalidOrderId;
    ClientId client = kInvalidClientId;
    Side side = Side::Buy;
    Price limit_price = 0;
    Quantity quantity = 0;
    Timestamp ts = 0;
};

// =============================================================================
// SECTION 2: events and the sink.
//
// One tagged struct rather than std::variant or a class hierarchy of events.
//
// ALTERNATIVES CONSIDERED:
//   std::variant<Trade, OrderAccepted, ...> - type-safe and idiomatic, but visiting it
//     costs a jump table and the tests would need a visitor to assert on a field. For
//     interview-scale code the tag is clearer to read out loud.
//   A virtual base class with derived event types - would require allocation per event,
//     which breaks the no-allocation-on-the-hot-path rule immediately.
//   A tagged POD (chosen) - fixed size, trivially copyable, publishable into a ring
//     buffer or a wire format with a memcpy, and the union-of-fields waste is a handful
//     of bytes. Real venues encode events as fixed-size PODs for exactly this reason.
//
// The unused-field cost is real and worth naming: `price` is meaningless on an
// OrderRejected. In production the wire format would be a separate, tighter encoding and
// this struct would be the internal form.
// =============================================================================
enum class EventKind : std::uint8_t {
    OrderAccepted = 0,  // terminal ACK: what happened to the command, in one event
    OrderRejected,      // terminal NACK: the command was refused, nothing changed
    OrderCanceled,      // an order left the book without trading
    Trade,              // an execution between exactly TWO orders
    LevelUpdate,        // the public view of the level after a change
};

[[nodiscard]] constexpr const char* to_string(EventKind k) noexcept {
    switch (k) {
        case EventKind::OrderAccepted: return "OrderAccepted";
        case EventKind::OrderRejected: return "OrderRejected";
        case EventKind::OrderCanceled: return "OrderCanceled";
        case EventKind::Trade: return "Trade";
        case EventKind::LevelUpdate: return "LevelUpdate";
    }
    return "??";
}

struct Event {
    EventKind kind = EventKind::OrderAccepted;
    OrderId order_id = kInvalidOrderId;    // the subject: aggressor, or the canceled order
    OrderId counterparty_id = kInvalidOrderId;  // Trade only: the RESTING order
    ClientId client = kInvalidClientId;
    // Trade only: the resting order's owner. A dedicated field rather than reusing
    // another one, because a Trade that does not name BOTH counterparties cannot be
    // routed to the resting participant's session, and overloading a field to carry it
    // would make the event unreadable to anyone but its author.
    ClientId counterparty_client = kInvalidClientId;
    Side side = Side::Buy;
    Price price = 0;
    Quantity quantity = 0;       // Trade: executed qty. Accepted: qty that FILLED.
    Quantity resting_quantity = 0;  // Accepted: qty that RESTED. LevelUpdate: level total.
    Status status = Status::Ok;   // Rejected only
    CancelReason reason = CancelReason::UserRequest;  // Canceled only
    bool resting_fully_filled = false;  // Trade only: did the resting order die here
    std::uint32_t order_count = 0;      // LevelUpdate only: orders remaining at the level
};

// The publication interface. A virtual call per event, which IS a real cost on a hot
// path: an indirect branch the compiler cannot inline through, so the sweep cannot be
// optimised across the emit. In production this would be a template parameter so the sink
// inlines into the loop. It is a virtual here because it keeps the reading order sane and
// lets a test substitute a recorder, and saying which of those two versions belongs in
// production is more valuable than silently picking one.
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

    // The i-th event of a given kind, or nullptr. Tests assert on this rather than on
    // absolute indices, so inserting an unrelated event elsewhere does not break every
    // test at once.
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

    void clear() { events.clear(); }

    std::vector<Event> events;
};

// =============================================================================
// SECTION 3: the per-side queue (from step 1, unchanged in substance).
//
// Chosen container: std::vector, reserved once. Rejected: std::list (an allocation per
// order on the entry path), std::deque (middle erase is still O(n) and slot indices are
// not stable enough to build an id map on later), std::map keyed by order id (orders by
// ID, which has nothing to do with time - a correctness error, not a slow one).
//
// The trap preserved from step 1: remove must NOT swap-and-pop. Moving the last element
// into the hole is O(1) instead of O(n) and it teleports the newest order into a
// cancelled order's queue position, destroying time priority. No benchmark reveals that;
// only a test that asserts queue ORDER does.
// =============================================================================
class OrderQueue {
public:
    explicit OrderQueue(std::size_t capacity) : capacity_(capacity) { orders_.reserve(capacity); }

    [[nodiscard]] std::size_t order_count() const noexcept { return orders_.size(); }
    [[nodiscard]] Quantity total_quantity() const noexcept { return total_quantity_; }
    [[nodiscard]] bool empty() const noexcept { return orders_.empty(); }
    [[nodiscard]] bool full() const noexcept { return orders_.size() >= capacity_; }
    [[nodiscard]] const std::vector<RestingOrder>& queue() const noexcept { return orders_; }

    [[nodiscard]] const RestingOrder* front() const noexcept {
        return orders_.empty() ? nullptr : &orders_.front();
    }

    // Caller has already validated. Appends at the BACK: newest gets worst priority.
    void push_back(const RestingOrder& order) {
        orders_.push_back(order);
        total_quantity_ += order.remaining;
    }

    [[nodiscard]] std::size_t find_slot(OrderId id) const noexcept {
        for (std::size_t i = 0; i < orders_.size(); ++i) {
            if (orders_[i].id == id) {
                return i;
            }
        }
        return kNoSlot;
    }

    [[nodiscard]] const RestingOrder* at(std::size_t slot) const noexcept {
        return slot < orders_.size() ? &orders_[slot] : nullptr;
    }

    void erase_slot(std::size_t slot) {
        total_quantity_ -= orders_[slot].remaining;
        orders_.erase(orders_.begin() + static_cast<std::ptrdiff_t>(slot));
    }

    // Consume from the FRONT order only, and report whether it died. The engine needs
    // per-order granularity because every execution is an event naming two specific
    // orders, so a "consume N across the whole queue" helper would hide exactly the
    // information the caller must publish.
    struct FrontFill {
        Quantity filled = 0;
        bool resting_fully_filled = false;
    };

    [[nodiscard]] FrontFill fill_front(Quantity wanted) {
        FrontFill result;
        if (orders_.empty() || wanted == 0) {
            return result;
        }
        RestingOrder& head = orders_.front();
        result.filled = (head.remaining <= wanted) ? head.remaining : wanted;
        head.remaining -= result.filled;
        total_quantity_ -= result.filled;
        // Fill-to-EXACTLY-zero: the resting order is removed the instant it reaches zero.
        // A zero-quantity order left in the queue would hold priority it no longer earns
        // and would show up to consumers as phantom liquidity.
        if (head.remaining == 0) {
            result.resting_fully_filled = true;
            orders_.erase(orders_.begin());
        }
        return result;
    }

    static constexpr std::size_t kNoSlot = static_cast<std::size_t>(-1);

private:
    std::size_t capacity_;
    std::vector<RestingOrder> orders_;
    Quantity total_quantity_ = 0;
};

// =============================================================================
// SECTION 4: the engine. Two queues at ONE price, and the crossing loop.
//
// THREAD OWNERSHIP, stated even though this file is single-threaded: every mutable
// member below is owned by exactly one matching thread. No other thread reads or writes
// the book. The sink is called from that same thread, so publication order IS matching
// order, and a consumer that reads the stream in order sees a legal sequence of states.
// If publication were moved to another thread, the ORDER would still have to be preserved
// end to end, which is why the design pushes events through a single sink rather than
// letting components publish independently.
//
// EVENT FRAMING CONTRACT for one NewOrder command - fixed here and kept for the rest of
// the series:
//   phase 1: for each resting order consumed, one Trade
//   phase 2: at most one LevelUpdate for the opposite level (COALESCED - one per level
//            touched, not one per fill), then, if a remainder cannot rest, one
//            OrderCanceled, or if it does rest, one LevelUpdate for its own level
//   phase 3: exactly ONE terminal event: OrderRejected, or OrderAccepted carrying both
//            the filled and the rested quantity
//
// Why coalesce LevelUpdate rather than emit one per fill: a LevelUpdate is a statement
// about the level's TOTAL, and after N fills at one level, N-1 of those statements are
// already obsolete when they are published. Emitting them multiplies feed bandwidth by
// the sweep depth for zero information. The cost of coalescing is that a consumer cannot
// reconstruct the per-fill trajectory of the level from LevelUpdates alone - it must use
// the Trade events for that, which is exactly what they are for.
//
// Why a rejected command STILL publishes an event: the participant's session needs a
// definitive answer for every command it sent, and "the return value" is not available to
// a downstream consumer, a risk system, or a replay. One terminal event per command means
// a consumer can always match commands to outcomes one to one.
// =============================================================================
class SinglePriceEngine {
public:
    SinglePriceEngine(Price price, std::size_t capacity_per_side, EventSink& sink)
        : price_(price), bids_(capacity_per_side), asks_(capacity_per_side), sink_(sink) {}

    // Not copyable and not movable: the engine holds a reference to a sink. A copy would
    // give two books one output stream, and step 6's sequence numbers would then be
    // handed out twice for different facts. Deleting the operations makes that
    // impossible rather than merely discouraged.
    SinglePriceEngine(const SinglePriceEngine&) = delete;
    SinglePriceEngine& operator=(const SinglePriceEngine&) = delete;
    SinglePriceEngine(SinglePriceEngine&&) = delete;
    SinglePriceEngine& operator=(SinglePriceEngine&&) = delete;

    [[nodiscard]] Price price() const noexcept { return price_; }
    [[nodiscard]] const OrderQueue& side(Side s) const noexcept {
        return s == Side::Buy ? bids_ : asks_;
    }

    // ---------------------------------------------------------------------
    // The whole engine, in one function. Read it as three phases.
    // ---------------------------------------------------------------------
    [[nodiscard]] Status on_new_order(const NewOrder& cmd) {
        // PHASE 0: validation. Cheapest and most clearly-the-sender's-fault first, so a
        // malformed command never reaches state. The Status returned is stable for a
        // given command, which is something a client can code against.
        const Status validation = validate(cmd);
        if (!ok(validation)) {
            emit_rejected(cmd, validation);
            return validation;
        }

        Quantity remaining = cmd.quantity;
        Quantity filled = 0;
        OrderQueue& opposite_queue = queue_of(opposite(cmd.side));

        // PHASE 1: cross against the opposite side while it is possible and profitable.
        //
        // Note the two exit conditions, both necessary: the aggressor can run out of
        // quantity, or the opposite queue can run dry. Getting the second one wrong (for
        // example by looping on `remaining > 0` alone) is an infinite loop on an empty
        // book, which is the kind of bug that takes a venue down rather than merely
        // producing a wrong answer.
        //
        // In this step the price test is loop-INVARIANT, because there is only one price:
        // if the aggressor crosses it at all, it crosses it for every order in the queue.
        // It is written as a check anyway, in the position where step 3 will need it -
        // once there are many levels, the same test becomes the loop's real terminator
        // and is evaluated per level.
        const bool can_cross = crosses(cmd.side, cmd.limit_price, price_);
        while (remaining > 0 && can_cross && !opposite_queue.empty()) {
            const RestingOrder* head = opposite_queue.front();
            const OrderId resting_id = head->id;
            const ClientId resting_client = head->client;
            // SELF-TRADE IS PERMITTED IN THIS FILE. If resting_client == cmd.client the
            // trade happens anyway. That is deliberate and tested below, so the behaviour
            // is documented rather than accidental; step 6 adds the policies that stop it.

            const OrderQueue::FrontFill fill = opposite_queue.fill_front(remaining);
            // The pointer `head` is now DANGLING if the resting order was fully filled,
            // because fill_front erased it from the vector. This is the first appearance
            // of iterator and reference invalidation, and the discipline that avoids it
            // is visible above: everything needed from the resting order (id, client) was
            // COPIED OUT before the mutating call. Step 3's multi-level sweep makes this
            // trap much sharper, because there the container being mutated is the one
            // being iterated.
            remaining -= fill.filled;
            filled += fill.filled;

            // THE TRADE PRICE IS THE RESTING ORDER'S PRICE. Not the aggressor's limit,
            // not a midpoint, not an average.
            //
            // Why: the resting order was in the book first and its price is public. Every
            // participant could see it and choose to trade with it, so filling at that
            // price is the only outcome consistent with what the market was shown. The
            // aggressor's limit was a WORST acceptable price, so any difference is PRICE
            // IMPROVEMENT and it accrues to the aggressor. Filling at the aggressor's
            // limit instead would let an aggressor pay more than the displayed price,
            // which is indefensible; a midpoint would invent a price nobody quoted.
            // In this step the two prices can differ (an aggressor may be more
            // aggressive than the single price), so the choice is observable and tested.
            emit_trade(cmd, resting_id, resting_client, fill.filled, fill.resting_fully_filled);
        }

        // PHASE 2: publish the opposite level ONCE if it changed, then place or refuse
        // the remainder.
        if (filled > 0) {
            emit_level_update(opposite(cmd.side));
        }

        Quantity rested = 0;
        if (remaining > 0) {
            // CAN the remainder rest? Only if the aggressor's limit is exactly this
            // book's single price. A buy at price+1 with a remainder has nowhere to go:
            // resting it AT price_ would fill it later at a price better than it asked
            // for (harmless) but would also misreport the book (it would claim a bid at
            // price_ when the participant bid higher), and there is no second level to
            // put it at. So it is canceled with an explicit reason.
            //
            // This is the structure's limit surfacing as behaviour. It is the reason
            // step 3 exists, and volunteering it is much better than hiding it.
            if (cmd.limit_price == price_) {
                if (queue_of(cmd.side).full()) {
                    // Bounded state. The remainder cannot rest, so it is canceled with a
                    // reason rather than silently dropped, and the terminal ACK below
                    // still reports what DID fill. Note the asymmetry that matters: the
                    // command was accepted (trades really happened), so the Status is Ok
                    // and the event stream carries the bad news.
                    emit_canceled(cmd.id, cmd.client, cmd.side, remaining,
                                  CancelReason::NoRestingPrice);
                } else {
                    RestingOrder resting;
                    resting.id = cmd.id;
                    resting.client = cmd.client;
                    resting.remaining = remaining;
                    resting.entry_ts = cmd.ts;
                    queue_of(cmd.side).push_back(resting);
                    rested = remaining;
                    emit_level_update(cmd.side);
                }
            } else {
                emit_canceled(cmd.id, cmd.client, cmd.side, remaining,
                              CancelReason::NoRestingPrice);
            }
        }

        // PHASE 3: exactly one terminal event. A UNIFORM ack: the same event kind
        // whether the order fully filled, partly filled and rested, or rested untouched.
        // The alternative - a different event per outcome - forces every consumer to
        // handle a combinatorial set of cases to answer the one question they all ask,
        // which is "how much of my order is filled and how much is working".
        emit_accepted(cmd, filled, rested);
        return Status::Ok;
    }

    // Cancel by id. Searches both sides, because a cancel command carries an id and
    // nothing else useful; requiring the client to also tell us the side would be faster
    // and would mean trusting the client's memory of its own order, which is exactly the
    // thing that goes stale during a race.
    [[nodiscard]] Status on_cancel(OrderId id, ClientId client) {
        for (const Side s : {Side::Buy, Side::Sell}) {
            OrderQueue& q = queue_of(s);
            const std::size_t slot = q.find_slot(id);
            if (slot == OrderQueue::kNoSlot) {
                continue;
            }
            const RestingOrder* order = q.at(slot);
            if (order->client != client) {
                Event ev;
                ev.kind = EventKind::OrderRejected;
                ev.order_id = id;
                ev.client = client;
                ev.status = Status::NotOrderOwner;
                sink_.publish(ev);
                return Status::NotOrderOwner;
            }
            const Quantity removed = order->remaining;
            q.erase_slot(slot);
            emit_canceled(id, client, s, removed, CancelReason::UserRequest);
            emit_level_update(s);
            return Status::Ok;
        }
        // THE CANCEL-VERSUS-FILL RACE.
        //
        // The engine genuinely cannot tell "filled a moment ago" from "never existed",
        // and deliberately does not try: remembering every dead order forever is
        // unbounded state on the hot path. The consequence must be volunteered, because
        // it is a real operational issue - a client whose cancel crosses a fill in flight
        // receives UnknownOrderId and resolves it against the fill it is about to read.
        // The reason this is safe is the SINGLE ORDERING: the fill was published before
        // the cancel was processed, so the client's stream already contains the
        // explanation, in order.
        Event ev;
        ev.kind = EventKind::OrderRejected;
        ev.order_id = id;
        ev.client = client;
        ev.status = Status::UnknownOrderId;
        sink_.publish(ev);
        return Status::UnknownOrderId;
    }

    // ---------------------------------------------------------------------
    // The invariant checker. NEW IN STEP 2, because step 1 had a property it could not
    // even express: with two sides there is now a way for the engine to be WRONG in a way
    // that is invisible from either queue alone.
    //
    // THE BOOK MUST NEVER BE CROSSED. If a resting buy and a resting sell could trade
    // with each other, the engine failed to match them, and every participant is looking
    // at a book that is lying. At one price this reduces to "the two queues are never
    // both non-empty", which is a wonderfully checkable statement.
    // ---------------------------------------------------------------------
    [[nodiscard]] bool audit() const {
        if (!audit_side(bids_) || !audit_side(asks_)) {
            return false;
        }
        // The crossed-book check. At a single price, a resting bid and a resting ask at
        // that same price MUST have traded.
        if (!bids_.empty() && !asks_.empty()) {
            return false;
        }
        // Ids must be unique across BOTH sides: a cancel carries only an id, so a
        // duplicate across sides would make it ambiguous which order to remove.
        for (const RestingOrder& b : bids_.queue()) {
            for (const RestingOrder& a : asks_.queue()) {
                if (a.id == b.id) {
                    return false;
                }
            }
        }
        return true;
    }

private:
    [[nodiscard]] OrderQueue& queue_of(Side s) noexcept { return s == Side::Buy ? bids_ : asks_; }

    [[nodiscard]] static bool audit_side(const OrderQueue& q) {
        Quantity recomputed = 0;
        for (const RestingOrder& o : q.queue()) {
            if (!o.live() || o.remaining == 0) {
                return false;
            }
            recomputed += o.remaining;
        }
        if (recomputed != q.total_quantity()) {
            return false;
        }
        for (std::size_t i = 0; i < q.queue().size(); ++i) {
            for (std::size_t j = i + 1; j < q.queue().size(); ++j) {
                if (q.queue()[i].id == q.queue()[j].id) {
                    return false;
                }
            }
        }
        return true;
    }

    [[nodiscard]] Status validate(const NewOrder& cmd) const {
        if (cmd.quantity == 0) {
            return Status::ZeroQuantity;
        }
        if (cmd.id == kInvalidOrderId) {
            return Status::UnknownOrderId;
        }
        if (cmd.client == kInvalidClientId) {
            return Status::NotOrderOwner;
        }
        if (bids_.find_slot(cmd.id) != OrderQueue::kNoSlot ||
            asks_.find_slot(cmd.id) != OrderQueue::kNoSlot) {
            return Status::DuplicateOrderId;
        }
        // An order that can neither cross nor rest is refused BEFORE anything happens.
        // A buy at price-1 in a one-price book is such an order: it cannot trade (it does
        // not cross) and it cannot rest (there is no level for it). Rejecting it is the
        // honest answer; resting it at price_ would fill it at a price it never bid.
        if (cmd.limit_price != price_ && !crosses(cmd.side, cmd.limit_price, price_)) {
            return Status::NoRestingPrice;
        }
        return Status::Ok;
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

    void emit_trade(const NewOrder& cmd, OrderId resting_id, ClientId resting_client,
                    Quantity quantity, bool resting_fully_filled) {
        Event ev;
        ev.kind = EventKind::Trade;
        ev.order_id = cmd.id;               // the aggressor
        ev.counterparty_id = resting_id;    // the resting order that was consumed
        ev.client = cmd.client;
        ev.side = cmd.side;                 // the AGGRESSOR's side: which way the trade went
        ev.price = price_;                  // the RESTING order's price
        ev.quantity = quantity;
        ev.resting_fully_filled = resting_fully_filled;
        ev.counterparty_client = resting_client;
        sink_.publish(ev);
    }

    void emit_canceled(OrderId id, ClientId client, Side s, Quantity quantity,
                       CancelReason reason) {
        Event ev;
        ev.kind = EventKind::OrderCanceled;
        ev.order_id = id;
        ev.client = client;
        ev.side = s;
        ev.price = price_;
        ev.quantity = quantity;  // how much was still working when it was canceled
        ev.reason = reason;
        sink_.publish(ev);
    }

    void emit_accepted(const NewOrder& cmd, Quantity filled, Quantity rested) {
        Event ev;
        ev.kind = EventKind::OrderAccepted;
        ev.order_id = cmd.id;
        ev.client = cmd.client;
        ev.side = cmd.side;
        ev.price = cmd.limit_price;
        ev.quantity = filled;
        ev.resting_quantity = rested;
        sink_.publish(ev);
    }

    // ABSOLUTE, IDEMPOTENT level state: the total and the order count AFTER the change,
    // never a delta. A delta stream requires the consumer to have seen every previous
    // message to be correct, so one lost packet corrupts it permanently. An absolute
    // update is self-healing: the latest one is the truth regardless of history. A total
    // of zero means the level is EMPTY, which is how a level deletion is expressed
    // without a second event kind.
    void emit_level_update(Side s) {
        const OrderQueue& q = side(s);
        Event ev;
        ev.kind = EventKind::LevelUpdate;
        ev.side = s;
        ev.price = price_;
        ev.resting_quantity = q.total_quantity();
        ev.order_count = static_cast<std::uint32_t>(q.order_count());
        sink_.publish(ev);
    }

    Price price_;
    OrderQueue bids_;
    OrderQueue asks_;
    EventSink& sink_;
};

// =============================================================================
// SECTION 5: tests.
// =============================================================================
namespace {

constexpr Price kPrice = 10000;

[[nodiscard]] std::string queue_string(const SinglePriceEngine& engine, Side s) {
    std::string out;
    for (const RestingOrder& o : engine.side(s).queue()) {
        if (!out.empty()) {
            out += " ";
        }
        out += std::to_string(o.id);
        out += "(";
        out += std::to_string(o.remaining);
        out += ")";
    }
    return out;
}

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

void test_a_lone_order_rests_and_publishes_a_level() {
    harness::section("with an empty opposite side, an order rests: no trade, one level update");
    RecordingSink sink;
    SinglePriceEngine engine(kPrice, 8, sink);

    CHECK(ok(engine.on_new_order(order(1, 100, Side::Buy, kPrice, 10, 1000))));
    CHECK(queue_string(engine, Side::Buy) == "1(10)");
    CHECK(engine.side(Side::Sell).empty());
    CHECK(sink.count(EventKind::Trade) == 0);
    CHECK(sink.count(EventKind::LevelUpdate) == 1);
    CHECK(sink.count(EventKind::OrderAccepted) == 1);
    CHECK(sink.count(EventKind::OrderCanceled) == 0);

    const Event* level = sink.nth(EventKind::LevelUpdate, 0);
    CHECK(level != nullptr && level->side == Side::Buy);
    CHECK(level != nullptr && level->price == kPrice);
    CHECK(level != nullptr && level->resting_quantity == 10);
    CHECK(level != nullptr && level->order_count == 1);

    const Event* ack = sink.nth(EventKind::OrderAccepted, 0);
    CHECK(ack != nullptr && ack->quantity == 0);           // nothing filled
    CHECK(ack != nullptr && ack->resting_quantity == 10);  // all of it is working
    // The ACK is the LAST event of the command: a consumer can treat it as the frame
    // terminator and know that everything about this command has already arrived.
    CHECK(!sink.events.empty() && sink.events.back().kind == EventKind::OrderAccepted);
    CHECK(engine.audit());
}

void test_the_crossing_predicate_on_its_own() {
    harness::section("the crossing predicate: equal prices DO trade");
    CHECK(crosses(Side::Buy, 100, 100));   // equal: trades. Locking the book is not legal.
    CHECK(crosses(Side::Buy, 101, 100));   // better than needed: trades, with improvement
    CHECK(!crosses(Side::Buy, 99, 100));   // will not pay 100
    CHECK(crosses(Side::Sell, 100, 100));
    CHECK(crosses(Side::Sell, 99, 100));   // will accept less: trades
    CHECK(!crosses(Side::Sell, 101, 100)); // wants more than the resting bid pays
    // Negative prices are representable and the predicate still works, which is why
    // Price is signed. Real instruments have traded below zero.
    CHECK(crosses(Side::Buy, -5, -10));
    CHECK(!crosses(Side::Buy, -15, -10));
    CHECK(opposite(Side::Buy) == Side::Sell);
    CHECK(opposite(Side::Sell) == Side::Buy);
}

void test_full_fill_against_one_resting_order() {
    harness::section("an aggressor exactly consuming one resting order");
    RecordingSink sink;
    SinglePriceEngine engine(kPrice, 8, sink);
    CHECK(ok(engine.on_new_order(order(1, 100, Side::Sell, kPrice, 10, 1000))));
    sink.clear();

    CHECK(ok(engine.on_new_order(order(2, 200, Side::Buy, kPrice, 10, 1001))));
    CHECK(sink.count(EventKind::Trade) == 1);
    const Event* trade = sink.nth(EventKind::Trade, 0);
    CHECK(trade != nullptr && trade->order_id == 2);          // aggressor
    CHECK(trade != nullptr && trade->counterparty_id == 1);   // resting
    CHECK(trade != nullptr && trade->quantity == 10);
    CHECK(trade != nullptr && trade->price == kPrice);
    CHECK(trade != nullptr && trade->side == Side::Buy);      // the aggressor's side
    CHECK(trade != nullptr && trade->resting_fully_filled);
    CHECK(trade != nullptr && trade->counterparty_client == 100);  // the resting owner

    // Both sides are now empty: the aggressor never rested, and the resting order died.
    CHECK(engine.side(Side::Buy).empty());
    CHECK(engine.side(Side::Sell).empty());
    // Exactly one LevelUpdate, for the opposite (sell) level, saying it is now EMPTY.
    // Total zero is how a level deletion is expressed.
    CHECK(sink.count(EventKind::LevelUpdate) == 1);
    const Event* level = sink.nth(EventKind::LevelUpdate, 0);
    CHECK(level != nullptr && level->side == Side::Sell);
    CHECK(level != nullptr && level->resting_quantity == 0);
    CHECK(level != nullptr && level->order_count == 0);

    const Event* ack = sink.nth(EventKind::OrderAccepted, 0);
    CHECK(ack != nullptr && ack->quantity == 10);          // fully filled
    CHECK(ack != nullptr && ack->resting_quantity == 0);   // nothing working
    CHECK(engine.audit());
}

void test_time_priority_decides_who_gets_filled() {
    harness::section("two identical resting orders: the EARLIER one is filled first");
    RecordingSink sink;
    SinglePriceEngine engine(kPrice, 8, sink);
    CHECK(ok(engine.on_new_order(order(1, 100, Side::Sell, kPrice, 10, 1000))));
    CHECK(ok(engine.on_new_order(order(2, 101, Side::Sell, kPrice, 10, 1001))));
    CHECK(ok(engine.on_new_order(order(3, 102, Side::Sell, kPrice, 10, 1002))));
    CHECK(queue_string(engine, Side::Sell) == "1(10) 2(10) 3(10)");
    sink.clear();

    // A buy for 15 must take ALL of order 1 and 5 of order 2, and never touch order 3.
    CHECK(ok(engine.on_new_order(order(9, 200, Side::Buy, kPrice, 15, 1003))));
    CHECK(sink.count(EventKind::Trade) == 2);
    CHECK(sink.nth(EventKind::Trade, 0)->counterparty_id == 1);
    CHECK(sink.nth(EventKind::Trade, 0)->quantity == 10);
    CHECK(sink.nth(EventKind::Trade, 0)->resting_fully_filled);
    CHECK(sink.nth(EventKind::Trade, 1)->counterparty_id == 2);
    CHECK(sink.nth(EventKind::Trade, 1)->quantity == 5);
    CHECK(!sink.nth(EventKind::Trade, 1)->resting_fully_filled);  // 5 of it survives
    CHECK(queue_string(engine, Side::Sell) == "2(5) 3(10)");

    // ONE LevelUpdate for two fills at the same level. Coalescing: the intermediate total
    // (25, after order 1 died) was never a state anyone needed to see, because the
    // command had not finished.
    CHECK(sink.count(EventKind::LevelUpdate) == 1);
    CHECK(sink.nth(EventKind::LevelUpdate, 0)->resting_quantity == 15);
    CHECK(sink.nth(EventKind::LevelUpdate, 0)->order_count == 2);
    CHECK(engine.audit());
}

void test_aggressor_with_a_leftover_rests_the_remainder() {
    harness::section("partial fill then rest: one order is both aggressor and resting");
    RecordingSink sink;
    SinglePriceEngine engine(kPrice, 8, sink);
    CHECK(ok(engine.on_new_order(order(1, 100, Side::Sell, kPrice, 4, 1000))));
    sink.clear();

    CHECK(ok(engine.on_new_order(order(2, 200, Side::Buy, kPrice, 10, 1001))));
    CHECK(sink.count(EventKind::Trade) == 1);
    CHECK(sink.nth(EventKind::Trade, 0)->quantity == 4);
    CHECK(engine.side(Side::Sell).empty());
    CHECK(queue_string(engine, Side::Buy) == "2(6)");  // the remainder rested

    // TWO level updates: the sell level emptied, then the buy level appeared. Both are
    // needed: they describe different levels.
    CHECK(sink.count(EventKind::LevelUpdate) == 2);
    CHECK(sink.nth(EventKind::LevelUpdate, 0)->side == Side::Sell);
    CHECK(sink.nth(EventKind::LevelUpdate, 0)->resting_quantity == 0);
    CHECK(sink.nth(EventKind::LevelUpdate, 1)->side == Side::Buy);
    CHECK(sink.nth(EventKind::LevelUpdate, 1)->resting_quantity == 6);

    // The uniform ACK reports BOTH halves of the outcome in one event.
    const Event* ack = sink.nth(EventKind::OrderAccepted, 0);
    CHECK(ack != nullptr && ack->quantity == 4);
    CHECK(ack != nullptr && ack->resting_quantity == 6);
    CHECK(engine.audit());
}

void test_the_book_is_never_left_crossed() {
    harness::section("a resting bid and a resting ask can never coexist at one price");
    RecordingSink sink;
    SinglePriceEngine engine(kPrice, 8, sink);
    CHECK(ok(engine.on_new_order(order(1, 100, Side::Buy, kPrice, 10, 1000))));
    CHECK(engine.audit());
    // The sell arrives into a book with a resting bid at the same price. It MUST trade;
    // if the engine rested it instead, the book would be locked and the audit would fail.
    CHECK(ok(engine.on_new_order(order(2, 200, Side::Sell, kPrice, 10, 1001))));
    CHECK(engine.side(Side::Buy).empty());
    CHECK(engine.side(Side::Sell).empty());
    CHECK(engine.audit());

    // And with a leftover on the other side, only ONE side can be non-empty afterwards.
    CHECK(ok(engine.on_new_order(order(3, 100, Side::Buy, kPrice, 5, 1002))));
    CHECK(ok(engine.on_new_order(order(4, 200, Side::Sell, kPrice, 9, 1003))));
    CHECK(engine.side(Side::Buy).empty());
    CHECK(queue_string(engine, Side::Sell) == "4(4)");
    CHECK(engine.audit());
}

void test_price_improvement_goes_to_the_aggressor() {
    harness::section("a more aggressive limit still trades at the RESTING price");
    RecordingSink sink;
    SinglePriceEngine engine(kPrice, 8, sink);
    CHECK(ok(engine.on_new_order(order(1, 100, Side::Sell, kPrice, 10, 1000))));
    sink.clear();

    // A buyer willing to pay 10005 meets an offer at 10000. They pay 10000.
    CHECK(ok(engine.on_new_order(order(2, 200, Side::Buy, kPrice + 5, 10, 1001))));
    CHECK(sink.count(EventKind::Trade) == 1);
    CHECK(sink.nth(EventKind::Trade, 0)->price == kPrice);       // resting price
    CHECK(sink.nth(EventKind::Trade, 0)->price != kPrice + 5);   // NOT the aggressor's
    CHECK(engine.audit());
}

void test_a_remainder_that_cannot_rest_is_canceled_with_a_reason() {
    harness::section("the structure's limit, surfaced honestly: NoRestingPrice");
    RecordingSink sink;
    SinglePriceEngine engine(kPrice, 8, sink);
    CHECK(ok(engine.on_new_order(order(1, 100, Side::Sell, kPrice, 4, 1000))));
    sink.clear();

    // Buys 10 at a limit ABOVE the only price. Four fill; the remaining six have nowhere
    // to rest, because a bid at kPrice+5 would need a second price level.
    CHECK(ok(engine.on_new_order(order(2, 200, Side::Buy, kPrice + 5, 10, 1001))));
    CHECK(sink.count(EventKind::Trade) == 1);
    CHECK(sink.count(EventKind::OrderCanceled) == 1);
    const Event* cancel = sink.nth(EventKind::OrderCanceled, 0);
    CHECK(cancel != nullptr && cancel->order_id == 2);
    CHECK(cancel != nullptr && cancel->quantity == 6);
    CHECK(cancel != nullptr && cancel->reason == CancelReason::NoRestingPrice);
    CHECK(engine.side(Side::Buy).empty());
    // The command was still ACCEPTED (trades really happened), and the ACK tells the
    // whole truth: 4 filled, 0 resting. Status answers "did you take my command", the
    // event stream answers "what happened to my order".
    const Event* ack = sink.nth(EventKind::OrderAccepted, 0);
    CHECK(ack != nullptr && ack->quantity == 4);
    CHECK(ack != nullptr && ack->resting_quantity == 0);
    CHECK(engine.audit());

    // A NON-crossing order at a price that is not this book's price is refused outright:
    // it can neither trade nor rest, and nothing mutates.
    sink.clear();
    CHECK(engine.on_new_order(order(3, 200, Side::Buy, kPrice - 1, 10, 1002)) ==
          Status::NoRestingPrice);
    CHECK(sink.count(EventKind::OrderRejected) == 1);
    CHECK(sink.nth(EventKind::OrderRejected, 0)->status == Status::NoRestingPrice);
    CHECK(sink.count(EventKind::Trade) == 0);
    CHECK(sink.count(EventKind::LevelUpdate) == 0);  // nothing changed, so nothing to say
    CHECK(engine.side(Side::Buy).empty());
    CHECK(engine.audit());
}

void test_self_trade_is_permitted_here_and_that_is_documented() {
    harness::section("one client trades with ITSELF: allowed in this step, on purpose");
    RecordingSink sink;
    SinglePriceEngine engine(kPrice, 8, sink);
    CHECK(ok(engine.on_new_order(order(1, 100, Side::Sell, kPrice, 10, 1000))));
    sink.clear();

    // Same client on both sides. There is no policy in this file, so the trade happens.
    CHECK(ok(engine.on_new_order(order(2, 100, Side::Buy, kPrice, 10, 1001))));
    CHECK(sink.count(EventKind::Trade) == 1);
    CHECK(sink.nth(EventKind::Trade, 0)->client == 100);
    CHECK(sink.nth(EventKind::Trade, 0)->counterparty_client == 100);  // same on both sides
    CHECK(engine.audit());
    // Why this matters enough to test rather than just mention: a wash trade is a
    // reportable event on a real venue, and an engine that produces them silently is a
    // compliance problem, not just an odd fill. Step 6 adds the five policies.
}

void test_cancel_paths_including_the_race_with_a_fill() {
    harness::section("cancel: owner check, level update, and the race against a fill");
    RecordingSink sink;
    SinglePriceEngine engine(kPrice, 8, sink);
    CHECK(ok(engine.on_new_order(order(1, 100, Side::Buy, kPrice, 10, 1000))));
    CHECK(ok(engine.on_new_order(order(2, 101, Side::Buy, kPrice, 20, 1001))));
    sink.clear();

    CHECK(engine.on_cancel(1, 999) == Status::NotOrderOwner);
    CHECK(sink.count(EventKind::OrderRejected) == 1);
    CHECK(queue_string(engine, Side::Buy) == "1(10) 2(20)");  // unchanged
    sink.clear();

    CHECK(ok(engine.on_cancel(1, 100)));
    CHECK(sink.count(EventKind::OrderCanceled) == 1);
    CHECK(sink.nth(EventKind::OrderCanceled, 0)->reason == CancelReason::UserRequest);
    CHECK(sink.nth(EventKind::OrderCanceled, 0)->quantity == 10);  // qty still working
    CHECK(sink.count(EventKind::LevelUpdate) == 1);
    CHECK(sink.nth(EventKind::LevelUpdate, 0)->resting_quantity == 20);
    CHECK(queue_string(engine, Side::Buy) == "2(20)");
    sink.clear();

    // THE RACE. Order 2 is fully consumed by an aggressor, and only THEN does its cancel
    // arrive - as it would if the client sent the cancel while the fill was in flight.
    CHECK(ok(engine.on_new_order(order(3, 200, Side::Sell, kPrice, 20, 1002))));
    CHECK(engine.side(Side::Buy).empty());
    CHECK(engine.on_cancel(2, 101) == Status::UnknownOrderId);
    // The engine cannot say "too late, you were filled": it has no memory of order 2.
    // What makes this safe is that the Trade was published BEFORE the cancel was
    // processed, so the client's stream already contains the explanation, in order.
    CHECK(sink.count(EventKind::Trade) == 1);
    CHECK(sink.count(EventKind::OrderRejected) == 1);
    CHECK(sink.events.back().status == Status::UnknownOrderId);
    CHECK(engine.audit());

    // A cancel on a completely empty book behaves identically. "Empty" is an ordinary
    // state, not an error.
    CHECK(engine.on_cancel(77, 100) == Status::UnknownOrderId);
    CHECK(engine.audit());
}

void test_validation_and_duplicate_ids_across_both_sides() {
    harness::section("an id is unique in the BOOK, not per side and not per client");
    RecordingSink sink;
    SinglePriceEngine engine(kPrice, 8, sink);
    CHECK(ok(engine.on_new_order(order(1, 100, Side::Buy, kPrice, 10, 1000))));
    sink.clear();

    CHECK(engine.on_new_order(order(1, 100, Side::Buy, kPrice, 5, 1001)) ==
          Status::DuplicateOrderId);
    // Same id on the OPPOSITE side is also a duplicate. If it were allowed, a cancel for
    // id 1 would be ambiguous - and worse, the sell would have to trade against the bid
    // it shares an id with.
    CHECK(engine.on_new_order(order(1, 100, Side::Sell, kPrice, 5, 1002)) ==
          Status::DuplicateOrderId);
    // And from a different client, too: the id space is the book's.
    CHECK(engine.on_new_order(order(1, 555, Side::Sell, kPrice, 5, 1003)) ==
          Status::DuplicateOrderId);
    CHECK(engine.on_new_order(order(2, 100, Side::Buy, kPrice, 0, 1004)) == Status::ZeroQuantity);
    CHECK(engine.on_new_order(order(kInvalidOrderId, 100, Side::Buy, kPrice, 5, 1005)) ==
          Status::UnknownOrderId);
    CHECK(engine.on_new_order(order(3, kInvalidClientId, Side::Buy, kPrice, 5, 1006)) ==
          Status::NotOrderOwner);

    CHECK(queue_string(engine, Side::Buy) == "1(10)");
    CHECK(engine.side(Side::Sell).empty());
    CHECK(sink.count(EventKind::OrderRejected) == 6);
    CHECK(sink.count(EventKind::Trade) == 0);
    CHECK(sink.count(EventKind::LevelUpdate) == 0);
    CHECK(engine.audit());
}

void test_capacity_exhaustion_on_the_resting_path() {
    harness::section("a full side cancels the remainder rather than allocating");
    RecordingSink sink;
    SinglePriceEngine engine(kPrice, 2, sink);
    CHECK(ok(engine.on_new_order(order(1, 100, Side::Buy, kPrice, 10, 1000))));
    CHECK(ok(engine.on_new_order(order(2, 101, Side::Buy, kPrice, 10, 1001))));
    CHECK(engine.side(Side::Buy).full());
    sink.clear();

    // Nothing to trade against, and no room to rest.
    CHECK(ok(engine.on_new_order(order(3, 102, Side::Buy, kPrice, 10, 1002))));
    CHECK(sink.count(EventKind::OrderCanceled) == 1);
    CHECK(sink.nth(EventKind::OrderCanceled, 0)->reason == CancelReason::NoRestingPrice);
    CHECK(sink.nth(EventKind::OrderCanceled, 0)->quantity == 10);
    CHECK(sink.nth(EventKind::OrderAccepted, 0)->quantity == 0);
    CHECK(sink.nth(EventKind::OrderAccepted, 0)->resting_quantity == 0);
    CHECK(queue_string(engine, Side::Buy) == "1(10) 2(10)");
    CHECK(engine.audit());
}

void test_a_long_random_session_never_crosses_the_book() {
    harness::section("randomised session: audited after every command, never crossed");
    RecordingSink sink;
    SinglePriceEngine engine(kPrice, 32, sink);
    OrderId next_id = 1;

    // A hand-rolled LCG, not std::mt19937 with a random_device seed: the sequence must be
    // identical on every machine and every run or a failure cannot be reproduced.
    std::uint64_t rng = 987654321;
    const auto next_rand = [&rng]() {
        rng = rng * 6364136223846793005ull + 1442695040888963407ull;
        return static_cast<std::uint32_t>(rng >> 33);
    };

    int audit_failures = 0;
    int crossed_observations = 0;
    int trades = 0;
    int cancels_accepted = 0;
    int cancels_unknown = 0;
    std::vector<std::pair<OrderId, ClientId>> live;

    for (int step = 0; step < 4000; ++step) {
        const std::uint32_t action = next_rand() % 100;
        if (action < 70) {
            const Side s = (next_rand() % 2) == 0 ? Side::Buy : Side::Sell;
            // Occasionally an aggressive limit, to exercise the NoRestingPrice path.
            const Price limit = (next_rand() % 5 == 0)
                                    ? (s == Side::Buy ? kPrice + 1 : kPrice - 1)
                                    : kPrice;
            const Quantity q = 1 + (next_rand() % 40);
            const ClientId client = 100 + static_cast<ClientId>(next_rand() % 4);
            const OrderId id = next_id++;
            const std::size_t before = sink.count(EventKind::Trade);
            if (ok(engine.on_new_order(order(id, client, s, limit, q, 1000 + step)))) {
                trades += static_cast<int>(sink.count(EventKind::Trade) - before);
            }
            live.emplace_back(id, client);
        } else if (!live.empty()) {
            const std::size_t victim = next_rand() % live.size();
            const auto [id, client] = live[victim];
            if (ok(engine.on_cancel(id, client))) {
                ++cancels_accepted;
            } else {
                ++cancels_unknown;  // filled already, or already cancelled: the race
            }
            live.erase(live.begin() + static_cast<std::ptrdiff_t>(victim));
        }
        if (!engine.audit()) {
            ++audit_failures;
        }
        if (!engine.side(Side::Buy).empty() && !engine.side(Side::Sell).empty()) {
            ++crossed_observations;
        }
        sink.clear();  // keep memory bounded; the audits above are the real assertions
    }

    CHECK(audit_failures == 0);
    CHECK(crossed_observations == 0);
    CHECK(engine.audit());
    // Proof the session was not vacuous: it really traded, really cancelled, and really
    // hit the race.
    CHECK(trades > 100);
    CHECK(cancels_accepted > 10);
    CHECK(cancels_unknown > 10);
    std::printf("        (%d commands: %d trades, %d cancels accepted, %d cancels too late)\n",
                4000, trades, cancels_accepted, cancels_unknown);
}

}  // namespace

int main() {
    std::printf("=============================================================\n");
    std::printf(" STEP 2: two sides, and the crossing loop at ONE price.\n");
    std::printf(" Learning: aggressor vs resting, command vs event, why the\n");
    std::printf(" trade prints at the resting price, and the first invariant\n");
    std::printf(" that step 1 could not even express: never leave the book\n");
    std::printf(" crossed.\n");
    std::printf("=============================================================\n");

    test_a_lone_order_rests_and_publishes_a_level();
    test_the_crossing_predicate_on_its_own();
    test_full_fill_against_one_resting_order();
    test_time_priority_decides_who_gets_filled();
    test_aggressor_with_a_leftover_rests_the_remainder();
    test_the_book_is_never_left_crossed();
    test_price_improvement_goes_to_the_aggressor();
    test_a_remainder_that_cannot_rest_is_canceled_with_a_reason();
    test_self_trade_is_permitted_here_and_that_is_documented();
    test_cancel_paths_including_the_race_with_a_fill();
    test_validation_and_duplicate_ids_across_both_sides();
    test_capacity_exhaustion_on_the_resting_path();
    test_a_long_random_session_never_crosses_the_book();

    const int rc = harness::report("STEP 2");
    std::printf("\nWhat step 3 must add, and why this step cannot get there:\n");
    std::printf("  One price is not a market. Real participants quote at MANY prices,\n");
    std::printf("  and an aggressor must consume the BEST ones first and keep going\n");
    std::printf("  until its limit stops it. That needs an ordered collection of price\n");
    std::printf("  levels, a definition of 'best' per side, and a sweep across levels -\n");
    std::printf("  which immediately raises the trap this file only hinted at: mutating\n");
    std::printf("  the container you are walking. That is step 3.\n");
    return rc;
}
