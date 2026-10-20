// =============================================================================
// MatchingEngine3.cpp - STEP 3: many price levels, the ordered structure, the sweep.
//
// Build and run alone:
//   g++ -std=c++20 -Wall -Wextra -Werror -o step3 MatchingEngine3.cpp && ./step3
//
// -----------------------------------------------------------------------------
// WHAT PROBLEM THIS STEP SOLVES THAT STEP 2 COULD NOT
//
// Step 2 had one price, so it had no notion of a BEST price - the only price was
// trivially the best one. That is not a market. In a real book, participants quote at
// many prices simultaneously, and two rules appear that step 2 could not express:
//
//   PRICE PRIORITY  - a better price is filled before a worse price, always, regardless
//                     of when either order arrived. Price beats time.
//   TIME PRIORITY   - within one price, earlier beats later. This is step 1's rule, now
//                     demoted to a TIE-BREAK.
//
// Together they are "price-time priority", and the ordering is not negotiable: price
// first, then time. An engine that reversed them would fill a stale order at a worse
// price ahead of a fresh order at a better price, which is the opposite of what a market
// is for.
//
// The second thing many levels forces is the SWEEP. In step 2 an aggressor either
// crossed the single price or it did not. Now an aggressor with a wide limit walks DOWN
// (or up) through several levels, filling each in turn, and stops for one of three
// reasons: it ran out of quantity, it ran out of liquidity, or the next level is beyond
// its limit. Those three exits are the whole content of this file.
//
// WHAT I AM LEARNING IN THIS STEP
//
//   1. Price-time priority as two nested orderings, and why price is the outer one.
//   2. What "best bid" and "best ask" mean, and why the two sides sort in OPPOSITE
//      directions (highest bid is best, lowest ask is best).
//   3. The sweep loop, with all three termination conditions written so that none of
//      them can be forgotten.
//   4. ITERATOR AND REFERENCE INVALIDATION: the sweep deletes levels from the very
//      container it is walking. This is the single most dangerous mechanical trap in a
//      matching engine, and the file demonstrates both the broken shape and the fix.
//   5. A new invariant class that step 2 could not violate: NO EMPTY LEVELS may remain
//      in the structure, because an empty level would still answer "best price" and the
//      engine would quote liquidity that does not exist.
//   6. Why the choice of ordered structure is a real design decision, with a memory cost
//      and a cache cost, not a matter of taste.
//
// WHAT NEW MECHANISM IS INTRODUCED AND WHY IT IS UNAVOIDABLE
//
//   An ORDERED map from price to price level, one per side, with the comparator flipped
//   on the bid side so that begin() is always the best level.
//
//   Unavoidable because the sweep needs to answer "what is the best remaining level"
//   repeatedly, after mutations, and it must answer in price order. An unordered
//   container answers in no order at all; a plain vector of levels would need a scan or
//   a sort per query. Ordering is the requirement, so an ordered structure it is. WHICH
//   ordered structure is the interesting question, and this file uses std::map
//   deliberately as the honest first choice, with the alternatives argued in the comment
//   above the class and the replacement scheduled for step 4.
//
// WHAT IS DELIBERATELY STILL MISSING
//
//   - std::map ALLOCATES A NODE PER PRICE LEVEL, on the order-entry hot path, and every
//     traversal is a pointer chase into a different cache line. That violates this
//     project's "no allocation on the hot path" rule. It is used here anyway, because the
//     point of step 3 is the SWEEP, and introducing the sweep and the flat-array-plus-
//     bitmap structure at the same time would mean two ideas in one step and no way to
//     tell which one broke. Step 4 replaces it.
//   - Each level still holds a std::vector<RestingOrder>, so cancel is still an O(n)
//     linear search - now over the whole book, level by level. Step 4 fixes that with an
//     order id index and an intrusive list.
//   - No time in force: a remainder always rests. IOC and FOK are step 5.
//   - No amend beyond nothing at all: step 5.
//   - No self-trade prevention, no sequence numbers, no overflow-checked arithmetic:
//     step 6.
//   - No market orders. They belong with time-in-force in step 5, because a market order
//     is defined by what happens to its remainder.
//
// WAS STEP 2 WRONG, OR MERELY NARROWER?
//
//   MERELY NARROWER, with one honest correction. Everything step 2 decided still holds:
//   the crossing predicate, the trade printing at the resting price, the coalesced
//   LevelUpdate, the uniform ACK, the cancel-race answer. Step 2's crossing loop even
//   survives almost verbatim as the INNER loop of the sweep - the loop over orders WITHIN
//   one level. What step 3 adds is an outer loop over levels.
//
//   The one thing step 2 did that step 3 removes is the NoRestingPrice cancel: in step 2
//   an aggressor with a leftover at a better price had nowhere to rest, and the engine
//   canceled the remainder. That behaviour was CORRECT REPORTING OF A STRUCTURAL LIMIT,
//   not a policy anyone would want. With many levels the remainder simply rests at its
//   own limit price, which is what a real venue does. So step 2 was not wrong about what
//   it could represent; it was narrow about what it could represent, and it said so out
//   loud instead of silently resting the order at the wrong price. That distinction -
//   surface the limit, do not fake around it - is the transferable lesson.
// =============================================================================

#include <cstdint>
#include <cstdio>
#include <map>
#include <string>
#include <vector>

// =============================================================================
// SECTION 0: minimal self-verifying test harness (reproduced).
// Not <cassert>: assert() disappears under NDEBUG, and a demonstration that silently
// stops checking itself is worse than one with no checks, because it still convinces.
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
// SECTION 1: types (reproduced from steps 1 and 2).
//
// Integers only: a price is a COUNT OF TICKS, matching is an exact comparison, and a
// replay must be bit-identical on every machine and optimisation level. Floating point
// fails all three.
// =============================================================================
using Price = std::int64_t;
using Quantity = std::uint64_t;
using OrderId = std::uint64_t;
using ClientId = std::uint32_t;
using Timestamp = std::int64_t;

constexpr OrderId kInvalidOrderId = 0;
constexpr ClientId kInvalidClientId = 0;

enum class Side : std::uint8_t { Buy = 0, Sell = 1 };

[[nodiscard]] constexpr Side opposite(Side s) noexcept {
    return s == Side::Buy ? Side::Sell : Side::Buy;
}

[[nodiscard]] constexpr const char* to_string(Side s) noexcept {
    return s == Side::Buy ? "Buy" : "Sell";
}

// The crossing predicate from step 2, unchanged. A limit is a WORST acceptable price, and
// equal prices DO trade: if a bid of 100 and an ask of 100 both rested, the book would be
// locked and every participant would see two orders that obviously should have traded.
[[nodiscard]] constexpr bool crosses(Side aggressor_side, Price aggressor_limit,
                                     Price resting_price) noexcept {
    return aggressor_side == Side::Buy ? (aggressor_limit >= resting_price)
                                       : (aggressor_limit <= resting_price);
}

// NEW IN STEP 3: which of two prices is BETTER for a given side.
//
// Isolated into a named function for the same reason `crosses` was: every place the two
// sides differ is a place a sign error can hide, and concentrating the direction-
// dependence into two tiny testable functions means the sweep itself reads the same for
// both sides. "Better" for a buyer means HIGHER (they are willing to pay more, so their
// order is more likely to trade); for a seller it means LOWER.
[[nodiscard]] constexpr bool better_price(Side s, Price a, Price b) noexcept {
    return s == Side::Buy ? (a > b) : (a < b);
}

enum class Status : std::uint8_t {
    Ok = 0,
    ZeroQuantity,
    DuplicateOrderId,
    UnknownOrderId,
    NotOrderOwner,
    BookFull,
    PriceOutOfBand,  // NEW IN STEP 3: the price is outside the instrument's legal range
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
        case Status::PriceOutOfBand: return "PriceOutOfBand";
    }
    return "??";
}

enum class CancelReason : std::uint8_t {
    UserRequest = 0,
    EngineCapacity,  // the remainder could not rest: bounded state, reported honestly
};

[[nodiscard]] constexpr const char* to_string(CancelReason r) noexcept {
    switch (r) {
        case CancelReason::UserRequest: return "UserRequest";
        case CancelReason::EngineCapacity: return "EngineCapacity";
    }
    return "??";
}

struct RestingOrder {
    OrderId id = kInvalidOrderId;
    ClientId client = kInvalidClientId;
    Quantity remaining = 0;
    Timestamp entry_ts = 0;  // audit only. PRIORITY IS QUEUE POSITION, never a timestamp.

    [[nodiscard]] bool live() const noexcept { return id != kInvalidOrderId; }
};

struct NewOrder {
    OrderId id = kInvalidOrderId;
    ClientId client = kInvalidClientId;
    Side side = Side::Buy;
    Price limit_price = 0;
    Quantity quantity = 0;
    Timestamp ts = 0;
};

// =============================================================================
// SECTION 2: events and the sink (reproduced from step 2, with the price field now
// carrying real information because prices differ between levels).
// =============================================================================
enum class EventKind : std::uint8_t {
    OrderAccepted = 0,
    OrderRejected,
    OrderCanceled,
    Trade,
    LevelUpdate,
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
    OrderId order_id = kInvalidOrderId;
    OrderId counterparty_id = kInvalidOrderId;
    ClientId client = kInvalidClientId;
    ClientId counterparty_client = kInvalidClientId;
    Side side = Side::Buy;
    Price price = 0;
    Quantity quantity = 0;          // Trade: executed. Accepted: filled.
    Quantity resting_quantity = 0;  // Accepted: rested. LevelUpdate: the level TOTAL.
    Status status = Status::Ok;
    CancelReason reason = CancelReason::UserRequest;
    bool resting_fully_filled = false;
    std::uint32_t order_count = 0;  // LevelUpdate: orders remaining at that level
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

    void clear() { events.clear(); }

    std::vector<Event> events;
};

// =============================================================================
// SECTION 3: a price level - the FIFO queue from step 1, now one per price.
//
// The container choice inside a level is unchanged from step 1 (std::vector, reserved),
// and so is the trap: erase must NOT swap-and-pop, because moving the last order into a
// cancelled order's slot teleports the newest order to the front of the queue and
// destroys time priority. No benchmark reveals that; only a test on queue ORDER does.
//
// What IS new is that a level can become EMPTY and must then be destroyed, because an
// empty level left in the ordered structure would still be reported as the best price.
// =============================================================================
class PriceLevel {
public:
    [[nodiscard]] std::size_t order_count() const noexcept { return orders_.size(); }
    [[nodiscard]] Quantity total_quantity() const noexcept { return total_quantity_; }
    [[nodiscard]] bool empty() const noexcept { return orders_.empty(); }
    [[nodiscard]] const std::vector<RestingOrder>& queue() const noexcept { return orders_; }

    [[nodiscard]] const RestingOrder* front() const noexcept {
        return orders_.empty() ? nullptr : &orders_.front();
    }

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
        // Fill to EXACTLY zero removes the order immediately: a zero-quantity order in the
        // queue would hold priority it no longer earns and would look like liquidity.
        if (head.remaining == 0) {
            result.resting_fully_filled = true;
            orders_.erase(orders_.begin());
        }
        return result;
    }

    static constexpr std::size_t kNoSlot = static_cast<std::size_t>(-1);

private:
    std::vector<RestingOrder> orders_;
    Quantity total_quantity_ = 0;
};

// =============================================================================
// SECTION 4: one side of the book - the ORDERED collection of price levels.
//
// THE DESIGN DECISION OF THIS STEP, with the alternatives and their real costs.
//
// Requirement: repeatedly find the BEST price on a side, in price order, with levels
// being created and destroyed constantly, and answer in a few nanoseconds.
//
//   (a) std::map<Price, PriceLevel> with a per-side comparator  [CHOSEN HERE]
//       Best price is begin(), which is O(1) amortised; insert and erase are O(log n).
//       Correct, short, and obviously right, which is exactly what a step introducing the
//       SWEEP needs.
//       COSTS, stated plainly: one heap ALLOCATION per new price level, on the order-entry
//       hot path, and a red-black tree node is reached by pointer chase, so walking to the
//       next level is a probable cache miss. Node overhead is roughly three pointers plus
//       a colour bit per level on top of the payload. For an engine whose whole purpose is
//       tail latency, both are disqualifying in production - a burst of orders at new
//       prices turns into a burst of mallocs, and malloc is where an unbounded pause comes
//       from.
//
//   (b) FLAT ARRAY indexed by tick, plus an occupancy BITMAP, plus a cached best tick
//       Price to index is arithmetic: (price - base) / tick_size. Level access is O(1)
//       with no pointer chase and perfect locality. Finding the next occupied level is a
//       couple of word scans over the bitmap, which for a 65536-tick band is a 1024-word
//       summary and a 64-word top level - single-digit nanoseconds, no allocation, ever.
//       COSTS: memory is proportional to the BAND, not to the number of live levels, so
//       you pay for every representable price whether anyone quotes there or not (at 24
//       bytes per level and 65536 ticks that is ~1.6 MB per side), and prices outside the
//       band must be REJECTED rather than represented. This is what the reference
//       implementation uses and what step 4 introduces.
//
//   (c) HYBRID: a flat array over a narrow window near the touch, spilling into a map for
//       far-away prices.
//       Gets the fast path of (b) with the unbounded range of (a). COSTS: two structures,
//       a window that must slide as the market moves, and every operation needs a branch
//       to decide which structure owns the price. That branch and the window-slide logic
//       are a genuine source of bugs, and the far levels it protects are the ones nobody
//       trades against. Rejected as complexity that does not pay at interview scale.
//
//   (d) A heap or priority queue of levels
//       Rejected outright: it gives the best element cheaply but cannot answer "the level
//       at price P" at all, which is what resting an order needs on every single order.
//
// The comparator, and why it matters: bids sort DESCENDING and asks ASCENDING, so that for
// both sides begin() is the best level and the sweep walks forward. The alternative -
// one comparator and a branch at every use site to decide whether to read from the front
// or the back - is the shape that produces a sweep which works on one side and silently
// consumes the WORST prices on the other. Encoding the direction once, in the type, makes
// the mistake unrepresentable.
// =============================================================================
class BookSide {
public:
    // Descending for bids, ascending for asks: begin() is always the best level.
    using LevelMap = std::map<Price, PriceLevel, bool (*)(Price, Price)>;

    explicit BookSide(Side s)
        : side_(s), levels_(s == Side::Buy ? &compare_descending : &compare_ascending) {}

    [[nodiscard]] Side side() const noexcept { return side_; }
    [[nodiscard]] bool empty() const noexcept { return levels_.empty(); }
    [[nodiscard]] std::size_t level_count() const noexcept { return levels_.size(); }
    [[nodiscard]] const LevelMap& levels() const noexcept { return levels_; }

    // The best price on this side, or false if the side is empty. Returning a bool plus an
    // out-parameter rather than a sentinel price: there is no price value that cannot
    // legitimately occur (prices are signed and may be negative), so a sentinel would
    // eventually collide with a real price. This is the same reasoning that makes
    // "std::optional or a status" the right shape rather than "-1 means empty".
    [[nodiscard]] bool best_price(Price& out) const noexcept {
        if (levels_.empty()) {
            return false;
        }
        out = levels_.begin()->first;
        return true;
    }

    [[nodiscard]] const PriceLevel* best_level() const noexcept {
        return levels_.empty() ? nullptr : &levels_.begin()->second;
    }

    [[nodiscard]] const PriceLevel* level_at(Price price) const noexcept {
        const auto it = levels_.find(price);
        return it == levels_.end() ? nullptr : &it->second;
    }

    // Insert at the back of the level's queue, creating the level if needed.
    // THE ALLOCATION: this map insert is the malloc that step 4 removes.
    void rest(Price price, const RestingOrder& order) {
        levels_[price].push_back(order);
        ++live_orders_;
        total_quantity_ += order.remaining;
    }

    // Fill from the front of the BEST level. Returns what happened, including whether the
    // level itself died, because the caller must publish one LevelUpdate per level touched
    // and needs to know when to move on.
    struct BestFill {
        Quantity filled = 0;
        OrderId resting_id = kInvalidOrderId;
        ClientId resting_client = kInvalidClientId;
        Price price = 0;
        bool resting_fully_filled = false;
        bool level_now_empty = false;
    };

    [[nodiscard]] BestFill fill_best(Quantity wanted) {
        BestFill result;
        if (levels_.empty() || wanted == 0) {
            return result;
        }
        // Take the iterator ONCE and hold it: it stays valid across mutations of the
        // MAPPED VALUE (std::map never moves its nodes), and it is only invalidated by
        // erasing this element. That property is why the erase happens at the very end of
        // this function and nothing touches the iterator afterwards.
        const auto it = levels_.begin();
        result.price = it->first;
        PriceLevel& level = it->second;

        const RestingOrder* head = level.front();
        // COPY OUT everything needed BEFORE mutating. `head` dangles the moment the order
        // is fully filled, because the level's vector erases it. Copying first is the
        // discipline that makes the dangling pointer harmless; keeping the pointer and
        // reading it after the fill is the classic use-after-free in this code shape.
        result.resting_id = head->id;
        result.resting_client = head->client;

        const PriceLevel::FrontFill fill = level.fill_front(wanted);
        result.filled = fill.filled;
        result.resting_fully_filled = fill.resting_fully_filled;
        total_quantity_ -= fill.filled;
        if (fill.resting_fully_filled) {
            --live_orders_;
        }

        // THE EMPTY-LEVEL RULE. An empty level MUST be erased, immediately.
        //
        // If it survived, begin() would keep returning it, best_price() would report a
        // price with no liquidity behind it, the sweep would loop forever filling zero,
        // and the public feed would advertise a bid that cannot be hit. This is the
        // invariant that step 2 could not even violate, because it had exactly one level
        // and "empty level" and "empty side" were the same thing.
        if (level.empty()) {
            result.level_now_empty = true;
            levels_.erase(it);  // `it` and `level` are both dead after this line
        }
        return result;
    }

    // Cancel by id: search every level. O(levels * orders per level) - the whole book.
    //
    // This is the cost that defines the ceiling of step 3, and it is worse than step 1's:
    // there the scan was over one queue, here it is over the entire book, on the CANCEL
    // path, which on a real venue is the most frequent command there is (most orders are
    // cancelled, not filled). Step 4 replaces it with an order id to node index map, which
    // makes cancel O(1) and independent of book depth.
    struct Removal {
        bool found = false;
        Price price = 0;
        ClientId client = kInvalidClientId;
        Quantity removed_quantity = 0;
        bool level_now_empty = false;
    };

    [[nodiscard]] Removal find_for_cancel(OrderId id) const {
        Removal result;
        for (const auto& [price, level] : levels_) {
            const std::size_t slot = level.find_slot(id);
            if (slot != PriceLevel::kNoSlot) {
                result.found = true;
                result.price = price;
                result.client = level.at(slot)->client;
                result.removed_quantity = level.at(slot)->remaining;
                return result;
            }
        }
        return result;
    }

    // Remove a known order. Split from the search so that the OWNERSHIP CHECK can happen
    // between finding and removing: a mutation that has already happened cannot be undone
    // if the authorisation check then fails, and an engine that partially applies a
    // refused command is the hardest class of bug to find.
    [[nodiscard]] Removal remove(OrderId id) {
        Removal result;
        for (auto it = levels_.begin(); it != levels_.end(); ++it) {
            PriceLevel& level = it->second;
            const std::size_t slot = level.find_slot(id);
            if (slot == PriceLevel::kNoSlot) {
                continue;
            }
            result.found = true;
            result.price = it->first;
            result.client = level.at(slot)->client;
            result.removed_quantity = level.at(slot)->remaining;
            level.erase_slot(slot);
            total_quantity_ -= result.removed_quantity;
            --live_orders_;
            if (level.empty()) {
                result.level_now_empty = true;
                levels_.erase(it);  // safe: nothing uses `it` or `level` after this
            }
            return result;
        }
        return result;
    }

    [[nodiscard]] std::size_t live_orders() const noexcept { return live_orders_; }
    [[nodiscard]] Quantity total_quantity() const noexcept { return total_quantity_; }

private:
    static bool compare_descending(Price a, Price b) { return a > b; }
    static bool compare_ascending(Price a, Price b) { return a < b; }

    Side side_;
    LevelMap levels_;
    std::size_t live_orders_ = 0;  // denormalised; audit() re-derives and compares
    Quantity total_quantity_ = 0;  // denormalised; audit() re-derives and compares
};

// =============================================================================
// SECTION 5: the engine. Now with a sweep.
//
// THREAD OWNERSHIP: every mutable member is owned by exactly one matching thread; no
// other thread reads or writes the book. The sink is called from that same thread, so
// publication order IS matching order.
//
// EVENT FRAMING CONTRACT for one NewOrder, extended from step 2 to many levels:
//   phase 1: per opposite LEVEL touched, in the order the sweep touched them:
//              one Trade per resting order consumed, then exactly ONE coalesced
//              LevelUpdate for that level
//   phase 2: the remainder either rests (one LevelUpdate for its own level) or is
//            canceled (one OrderCanceled with a reason)
//   phase 3: exactly ONE terminal event: OrderRejected, or OrderAccepted carrying the
//            filled and the rested quantity
//
// Why the LevelUpdate is emitted per level rather than once at the end: a consumer
// rebuilding the book needs a statement about every level that changed, and a single
// event cannot describe five levels. Why it is coalesced WITHIN a level: after N fills at
// one level, N-1 of the intermediate totals are already obsolete when published, so they
// cost bandwidth and carry no information the Trades do not already carry.
//
// SIDE-EFFECT ORDERING - trades BEFORE the level update, and this is a deliberate choice:
// the Trade events explain WHY the level changed, so a consumer reading in order always
// has the cause before the effect. The opposite order (level first, then trades) would
// momentarily show a consumer a book state whose explanation has not arrived yet, which is
// exactly when a naive consumer concludes liquidity vanished for no reason.
// =============================================================================
class MatchingEngine {
public:
    struct Config {
        Price min_price = 1;
        Price max_price = 1'000'000;
        std::size_t max_live_orders = 1024;
    };

    MatchingEngine(const Config& config, EventSink& sink)
        : config_(config), bids_(Side::Buy), asks_(Side::Sell), sink_(sink) {}

    // Not copyable, not movable: the engine holds a reference to a sink, and a copy would
    // give two books one output stream. Step 6 adds sequence numbers, at which point a
    // copy would hand the same number to two different facts.
    MatchingEngine(const MatchingEngine&) = delete;
    MatchingEngine& operator=(const MatchingEngine&) = delete;
    MatchingEngine(MatchingEngine&&) = delete;
    MatchingEngine& operator=(MatchingEngine&&) = delete;

    [[nodiscard]] const BookSide& side(Side s) const noexcept {
        return s == Side::Buy ? bids_ : asks_;
    }

    [[nodiscard]] bool best_bid(Price& out) const noexcept { return bids_.best_price(out); }
    [[nodiscard]] bool best_ask(Price& out) const noexcept { return asks_.best_price(out); }

    // ---------------------------------------------------------------------
    // THE SWEEP.
    // ---------------------------------------------------------------------
    [[nodiscard]] Status on_new_order(const NewOrder& cmd) {
        const Status validation = validate(cmd);
        if (!ok(validation)) {
            emit_rejected(cmd, validation);
            return validation;
        }

        Quantity remaining = cmd.quantity;
        Quantity filled = 0;
        BookSide& other = side_mut(opposite(cmd.side));

        // PHASE 1. Three termination conditions, all three necessary:
        //
        //   remaining > 0        the aggressor still wants something. Drop this and a
        //                        filled order keeps consuming the book for free.
        //   !other.empty()       there is still liquidity. Drop this and an aggressor on
        //                        an empty book loops forever - the failure that takes a
        //                        venue down rather than merely producing a wrong answer.
        //   crosses(...)         the NEXT best price is still acceptable. Drop this and
        //                        the engine fills a buyer above their limit, which is
        //                        stealing. This is the condition that did nothing in step
        //                        2 (one price, so it was loop-invariant) and is now the
        //                        real terminator.
        //
        // Note what the loop does NOT do: it never holds an iterator across an iteration.
        // Every pass asks the side afresh for its best price and its best level, because
        // the previous pass may have ERASED that level. This is the fix for the trap; the
        // broken shape is written out in the comment below.
        Price best_other_price = 0;
        Quantity level_filled = 0;
        Price level_price = 0;
        bool level_open = false;

        while (remaining > 0 && other.best_price(best_other_price) &&
               crosses(cmd.side, cmd.limit_price, best_other_price)) {
            // A new level? Then the previous one is finished and must be published before
            // anything touches the next one - one coalesced LevelUpdate per level, in the
            // order the sweep touched them.
            if (level_open && best_other_price != level_price) {
                emit_level_update(opposite(cmd.side), level_price);
                level_filled = 0;
            }
            level_price = best_other_price;
            level_open = true;

            const BookSide::BestFill fill = other.fill_best(remaining);
            // fill_best may have erased the level. Nothing here holds an iterator or a
            // reference into the map, so there is nothing to invalidate.
            //
            // THE BROKEN SHAPE, for contrast, because recognising it matters more than
            // avoiding it once:
            //
            //     for (auto it = levels.begin(); it != levels.end(); ++it) {
            //         fill_from(it->second);
            //         if (it->second.empty()) levels.erase(it);   // `it` is now DEAD
            //     }                                               // ++it is UB
            //
            // It appears to work in testing whenever the level does not empty, which is
            // most of the time, and corrupts the tree exactly when a sweep clears a
            // level - that is, under load, in production. The variants that ARE correct
            // are `it = levels.erase(it)` with no increment on that pass, or the shape
            // used here: re-query the container after every mutation and never hold a
            // position across one.
            remaining -= fill.filled;
            filled += fill.filled;
            level_filled += fill.filled;

            // THE TRADE PRICE IS THE RESTING ORDER'S PRICE, per level. With many levels
            // this is now visible: a single aggressor can produce trades at several
            // different prices, each one the price of the resting order it consumed. An
            // engine that reported the aggressor's limit on all of them would report a
            // wrong total consideration, and price improvement would be invisible.
            emit_trade(cmd, fill.price, fill.resting_id, fill.resting_client, fill.filled,
                       fill.resting_fully_filled);

            if (fill.filled == 0) {
                // Defensive: a zero-quantity fill would mean the best level exists but has
                // no liquidity, which the empty-level rule forbids. Breaking rather than
                // spinning turns a corrupted book into a stalled command instead of a
                // hung engine. It is unreachable while the invariants hold, and the
                // invariant checker proves they do, so this is a belt-and-braces guard
                // rather than a behaviour anything relies on.
                break;
            }
        }
        if (level_open) {
            emit_level_update(opposite(cmd.side), level_price);
        }

        // PHASE 2: the remainder rests at ITS OWN limit price - not at the price it traded
        // at, and not at the touch. This is what step 2 could not do, and it is the whole
        // reason step 2 had to cancel such remainders.
        Quantity rested = 0;
        if (remaining > 0) {
            if (live_orders() >= config_.max_live_orders) {
                // Bounded state: refuse rather than allocate without limit. The command is
                // still Ok because the trades really happened; the bad news travels in the
                // event stream. Status answers "did you take my command", the stream
                // answers "what happened to my order".
                emit_canceled(cmd.id, cmd.client, cmd.side, cmd.limit_price, remaining,
                              CancelReason::EngineCapacity);
            } else {
                RestingOrder resting;
                resting.id = cmd.id;
                resting.client = cmd.client;
                resting.remaining = remaining;
                resting.entry_ts = cmd.ts;
                side_mut(cmd.side).rest(cmd.limit_price, resting);
                rested = remaining;
                emit_level_update(cmd.side, cmd.limit_price);
            }
        }

        // PHASE 3: exactly one terminal event, the same kind for every outcome.
        emit_accepted(cmd, filled, rested);
        return Status::Ok;
    }

    [[nodiscard]] Status on_cancel(OrderId id, ClientId client) {
        for (const Side s : {Side::Buy, Side::Sell}) {
            const BookSide::Removal probe = side(s).find_for_cancel(id);
            if (!probe.found) {
                continue;
            }
            // Authorisation BEFORE mutation. Without this check any participant could
            // cancel any order in the book by guessing ids, which is not a bug, it is a
            // market manipulation tool.
            if (probe.client != client) {
                emit_simple_reject(id, client, Status::NotOrderOwner);
                return Status::NotOrderOwner;
            }
            const BookSide::Removal done = side_mut(s).remove(id);
            emit_canceled(id, client, s, done.price, done.removed_quantity,
                          CancelReason::UserRequest);
            emit_level_update(s, done.price);
            return Status::Ok;
        }
        // The cancel-versus-fill race, unchanged from step 2: the engine cannot tell
        // "filled a moment ago" from "never existed" and deliberately does not try, because
        // remembering dead orders forever is unbounded state on the hot path. What makes it
        // safe is the single ordering - the fill was published before this cancel was
        // processed, so the client's stream already contains the explanation, in order.
        emit_simple_reject(id, client, Status::UnknownOrderId);
        return Status::UnknownOrderId;
    }

    [[nodiscard]] std::size_t live_orders() const noexcept {
        return bids_.live_orders() + asks_.live_orders();
    }

    // ---------------------------------------------------------------------
    // The invariant checker. Two of these four properties are NEW in step 3 and could not
    // even be expressed before.
    // ---------------------------------------------------------------------
    [[nodiscard]] bool audit() const {
        if (!audit_side(bids_) || !audit_side(asks_)) {
            return false;
        }
        // NEW: THE BOOK IS NOT CROSSED. best_bid must be strictly below best_ask. Equal is
        // also illegal - that is a LOCKED book, and equal prices are required to trade.
        Price bid = 0;
        Price ask = 0;
        if (bids_.best_price(bid) && asks_.best_price(ask)) {
            if (bid >= ask) {
                return false;
            }
        }
        // Ids are unique across the whole book, both sides: a cancel carries only an id.
        std::vector<OrderId> ids;
        for (const Side s : {Side::Buy, Side::Sell}) {
            for (const auto& [price, level] : side(s).levels()) {
                (void)price;
                for (const RestingOrder& o : level.queue()) {
                    ids.push_back(o.id);
                }
            }
        }
        for (std::size_t i = 0; i < ids.size(); ++i) {
            for (std::size_t j = i + 1; j < ids.size(); ++j) {
                if (ids[i] == ids[j]) {
                    return false;
                }
            }
        }
        return true;
    }

private:
    [[nodiscard]] BookSide& side_mut(Side s) noexcept { return s == Side::Buy ? bids_ : asks_; }

    [[nodiscard]] bool audit_side(const BookSide& s) const {
        Quantity total = 0;
        std::size_t orders = 0;
        Price previous = 0;
        bool have_previous = false;
        for (const auto& [price, level] : s.levels()) {
            // NEW: NO EMPTY LEVELS. An empty level would still answer best_price() and the
            // engine would advertise liquidity that does not exist.
            if (level.empty() || level.order_count() == 0) {
                return false;
            }
            // NEW: the levels really are in BEST-FIRST order. This checks the comparator,
            // which is the sort of thing that is obviously right until someone copies the
            // bid side to make the ask side.
            if (have_previous && !better_price(s.side(), previous, price)) {
                return false;
            }
            previous = price;
            have_previous = true;

            // The level's own denormalised total is re-derived from its queue.
            Quantity level_total = 0;
            for (const RestingOrder& o : level.queue()) {
                if (!o.live() || o.remaining == 0) {
                    return false;
                }
                level_total += o.remaining;
            }
            if (level_total != level.total_quantity()) {
                return false;
            }
            // Prices in the book must be inside the configured band.
            if (price < config_.min_price || price > config_.max_price) {
                return false;
            }
            total += level_total;
            orders += level.order_count();
        }
        // And the side's denormalised aggregates are re-derived too. For every
        // denormalised value there must be a way to recompute it from the authoritative
        // structure and compare, or it will drift and nothing will notice.
        return total == s.total_quantity() && orders == s.live_orders();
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
        // NEW IN STEP 3: a price band, and REJECTION rather than clamping.
        //
        // Clamping would silently move a participant's order to a price they never named,
        // and they would then be filled at it. That is indefensible, and it is worth
        // volunteering as a design position: the engine never invents a price on the
        // participant's behalf. The band also has a structural purpose that arrives in
        // step 4 - a flat array indexed by tick is only possible if the range is bounded,
        // so the band is what makes the fast structure legal.
        if (cmd.limit_price < config_.min_price || cmd.limit_price > config_.max_price) {
            return Status::PriceOutOfBand;
        }
        if (bids_.find_for_cancel(cmd.id).found || asks_.find_for_cancel(cmd.id).found) {
            return Status::DuplicateOrderId;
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
        ev.side = cmd.side;  // the AGGRESSOR's side: which way the trade went
        ev.price = price;    // the RESTING order's price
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

    // ABSOLUTE and IDEMPOTENT: the level's total AFTER the change, never a delta. A delta
    // stream is only correct for a consumer that saw every previous message, so one lost
    // packet corrupts it permanently; an absolute update is self-healing. A total of ZERO
    // means the level is gone, which is how a deletion is expressed without a second event
    // kind - and note that the level has usually already been erased from the map by the
    // time this runs, which is exactly why the price is passed in rather than read back
    // out of the structure.
    void emit_level_update(Side s, Price price) {
        const PriceLevel* level = side(s).level_at(price);
        Event ev;
        ev.kind = EventKind::LevelUpdate;
        ev.side = s;
        ev.price = price;
        ev.resting_quantity = level ? level->total_quantity() : 0;
        ev.order_count = level ? static_cast<std::uint32_t>(level->order_count()) : 0;
        sink_.publish(ev);
    }

    Config config_;
    BookSide bids_;
    BookSide asks_;
    EventSink& sink_;
};

// =============================================================================
// SECTION 6: tests.
// =============================================================================
namespace {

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

// "price:total(orders) price:total(orders) ..." from best to worst. Asserting on this
// string checks the ORDER of the levels as well as their contents, which aggregate
// numbers cannot: a book with 100 then 99 and a book with 99 then 100 hold the same
// quantity and are different books.
[[nodiscard]] std::string ladder(const MatchingEngine& engine, Side s) {
    std::string out;
    for (const auto& [price, level] : engine.side(s).levels()) {
        if (!out.empty()) {
            out += " ";
        }
        out += std::to_string(price);
        out += ":";
        out += std::to_string(level.total_quantity());
        out += "(";
        out += std::to_string(level.order_count());
        out += ")";
    }
    return out;
}

[[nodiscard]] std::string queue_at(const MatchingEngine& engine, Side s, Price price) {
    const PriceLevel* level = engine.side(s).level_at(price);
    if (level == nullptr) {
        return "-";
    }
    std::string out;
    for (const RestingOrder& o : level->queue()) {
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

MatchingEngine::Config default_config() {
    MatchingEngine::Config c;
    c.min_price = 1;
    c.max_price = 100'000;
    c.max_live_orders = 256;
    return c;
}

void test_levels_are_ordered_best_first_on_both_sides() {
    harness::section("bids sort DESCENDING, asks ASCENDING, so begin() is always best");
    RecordingSink sink;
    MatchingEngine engine(default_config(), sink);

    // Deliberately inserted out of order, so the structure is doing the sorting.
    CHECK(ok(engine.on_new_order(order(1, 100, Side::Buy, 9990, 10, 1000))));
    CHECK(ok(engine.on_new_order(order(2, 100, Side::Buy, 10000, 20, 1001))));
    CHECK(ok(engine.on_new_order(order(3, 100, Side::Buy, 9995, 30, 1002))));
    CHECK(ladder(engine, Side::Buy) == "10000:20(1) 9995:30(1) 9990:10(1)");

    CHECK(ok(engine.on_new_order(order(4, 200, Side::Sell, 10020, 10, 1003))));
    CHECK(ok(engine.on_new_order(order(5, 200, Side::Sell, 10010, 20, 1004))));
    CHECK(ok(engine.on_new_order(order(6, 200, Side::Sell, 10015, 30, 1005))));
    CHECK(ladder(engine, Side::Sell) == "10010:20(1) 10015:30(1) 10020:10(1)");

    Price bid = 0;
    Price ask = 0;
    CHECK(engine.best_bid(bid) && bid == 10000);  // HIGHEST bid is best
    CHECK(engine.best_ask(ask) && ask == 10010);  // LOWEST ask is best
    CHECK(engine.side(Side::Buy).level_count() == 3);
    CHECK(engine.side(Side::Sell).level_count() == 3);
    CHECK(engine.audit());
}

void test_better_price_helper() {
    harness::section("the direction helper, isolated: every sign error lives here");
    CHECK(better_price(Side::Buy, 101, 100));
    CHECK(!better_price(Side::Buy, 100, 101));
    CHECK(!better_price(Side::Buy, 100, 100));  // not strictly better
    CHECK(better_price(Side::Sell, 100, 101));
    CHECK(!better_price(Side::Sell, 101, 100));
    CHECK(!better_price(Side::Sell, 100, 100));
}

void test_price_priority_beats_time_priority() {
    harness::section("a better price fills first even when it arrived LAST");
    RecordingSink sink;
    MatchingEngine engine(default_config(), sink);
    // Order 1 arrives first at a WORSE price; order 2 arrives later at a BETTER one.
    CHECK(ok(engine.on_new_order(order(1, 100, Side::Sell, 10010, 10, 1000))));
    CHECK(ok(engine.on_new_order(order(2, 101, Side::Sell, 10000, 10, 1001))));
    sink.clear();

    CHECK(ok(engine.on_new_order(order(3, 200, Side::Buy, 10010, 5, 1002))));
    CHECK(sink.count(EventKind::Trade) == 1);
    // Order 2, the later arrival, is filled first: PRICE IS THE OUTER ORDERING. An engine
    // that used time as the outer ordering would fill order 1 here, at a worse price for
    // the buyer, which is the opposite of what a market is for.
    CHECK(sink.nth(EventKind::Trade, 0)->counterparty_id == 2);
    CHECK(sink.nth(EventKind::Trade, 0)->price == 10000);
    CHECK(engine.audit());
}

void test_time_priority_within_a_level_is_the_tie_break() {
    harness::section("within ONE price, earlier still wins: time is the inner ordering");
    RecordingSink sink;
    MatchingEngine engine(default_config(), sink);
    CHECK(ok(engine.on_new_order(order(1, 100, Side::Sell, 10000, 10, 1000))));
    CHECK(ok(engine.on_new_order(order(2, 101, Side::Sell, 10000, 10, 1001))));
    CHECK(ok(engine.on_new_order(order(3, 102, Side::Sell, 10000, 10, 1002))));
    CHECK(queue_at(engine, Side::Sell, 10000) == "1(10) 2(10) 3(10)");
    sink.clear();

    CHECK(ok(engine.on_new_order(order(9, 200, Side::Buy, 10000, 15, 1003))));
    CHECK(sink.count(EventKind::Trade) == 2);
    CHECK(sink.nth(EventKind::Trade, 0)->counterparty_id == 1);
    CHECK(sink.nth(EventKind::Trade, 1)->counterparty_id == 2);
    CHECK(queue_at(engine, Side::Sell, 10000) == "2(5) 3(10)");
    // TWO trades at ONE level produce exactly ONE LevelUpdate: coalescing.
    CHECK(sink.count(EventKind::LevelUpdate) == 1);
    CHECK(sink.nth(EventKind::LevelUpdate, 0)->resting_quantity == 15);
    CHECK(engine.audit());
}

void test_the_sweep_crosses_several_levels_at_several_prices() {
    harness::section("one aggressor, three levels, three different trade prices");
    RecordingSink sink;
    MatchingEngine engine(default_config(), sink);
    CHECK(ok(engine.on_new_order(order(1, 100, Side::Sell, 10000, 10, 1000))));
    CHECK(ok(engine.on_new_order(order(2, 101, Side::Sell, 10010, 10, 1001))));
    CHECK(ok(engine.on_new_order(order(3, 102, Side::Sell, 10020, 10, 1002))));
    CHECK(ladder(engine, Side::Sell) == "10000:10(1) 10010:10(1) 10020:10(1)");
    sink.clear();

    // Buys 25 with a limit of 10020: takes 10 at 10000, 10 at 10010, 5 at 10020.
    CHECK(ok(engine.on_new_order(order(9, 200, Side::Buy, 10020, 25, 1003))));
    CHECK(sink.count(EventKind::Trade) == 3);
    CHECK(sink.nth(EventKind::Trade, 0)->price == 10000);
    CHECK(sink.nth(EventKind::Trade, 0)->quantity == 10);
    CHECK(sink.nth(EventKind::Trade, 1)->price == 10010);
    CHECK(sink.nth(EventKind::Trade, 1)->quantity == 10);
    CHECK(sink.nth(EventKind::Trade, 2)->price == 10020);
    CHECK(sink.nth(EventKind::Trade, 2)->quantity == 5);
    // Best price FIRST: the sweep consumed the cheapest offer before the dearer ones.
    CHECK(sink.nth(EventKind::Trade, 0)->price < sink.nth(EventKind::Trade, 1)->price);
    CHECK(sink.nth(EventKind::Trade, 1)->price < sink.nth(EventKind::Trade, 2)->price);

    // ONE LevelUpdate per level touched: three, in the order they were touched, the first
    // two reporting an empty level (total zero = deleted).
    CHECK(sink.count(EventKind::LevelUpdate) == 3);
    CHECK(sink.nth(EventKind::LevelUpdate, 0)->price == 10000);
    CHECK(sink.nth(EventKind::LevelUpdate, 0)->resting_quantity == 0);
    CHECK(sink.nth(EventKind::LevelUpdate, 1)->price == 10010);
    CHECK(sink.nth(EventKind::LevelUpdate, 1)->resting_quantity == 0);
    CHECK(sink.nth(EventKind::LevelUpdate, 2)->price == 10020);
    CHECK(sink.nth(EventKind::LevelUpdate, 2)->resting_quantity == 5);

    // The two emptied levels are GONE from the structure, not merely zeroed.
    CHECK(ladder(engine, Side::Sell) == "10020:5(1)");
    CHECK(engine.side(Side::Sell).level_count() == 1);
    CHECK(engine.side(Side::Sell).level_at(10000) == nullptr);
    CHECK(engine.side(Side::Sell).level_at(10010) == nullptr);
    CHECK(sink.nth(EventKind::OrderAccepted, 0)->quantity == 25);
    CHECK(sink.nth(EventKind::OrderAccepted, 0)->resting_quantity == 0);
    CHECK(engine.audit());
}

void test_the_sweep_stops_at_the_limit_price() {
    harness::section("the sweep stops when the next level is beyond the aggressor's limit");
    RecordingSink sink;
    MatchingEngine engine(default_config(), sink);
    CHECK(ok(engine.on_new_order(order(1, 100, Side::Sell, 10000, 10, 1000))));
    CHECK(ok(engine.on_new_order(order(2, 101, Side::Sell, 10010, 10, 1001))));
    CHECK(ok(engine.on_new_order(order(3, 102, Side::Sell, 10020, 10, 1002))));
    sink.clear();

    // Wants 100, but will not pay more than 10010. Takes 20 and rests 80 at its own limit.
    CHECK(ok(engine.on_new_order(order(9, 200, Side::Buy, 10010, 100, 1003))));
    CHECK(sink.count(EventKind::Trade) == 2);
    CHECK(sink.nth(EventKind::Trade, 1)->price == 10010);
    CHECK(ladder(engine, Side::Sell) == "10020:10(1)");  // untouched: beyond the limit

    // THE REMAINDER RESTS AT ITS OWN LIMIT PRICE. This is precisely what step 2 could not
    // do, and why step 2 had to cancel such remainders with NoRestingPrice.
    CHECK(ladder(engine, Side::Buy) == "10010:80(1)");
    CHECK(sink.nth(EventKind::OrderAccepted, 0)->quantity == 20);
    CHECK(sink.nth(EventKind::OrderAccepted, 0)->resting_quantity == 80);
    // ... and the book is now legally uncrossed: best bid 10010 < best ask 10020.
    Price bid = 0;
    Price ask = 0;
    CHECK(engine.best_bid(bid) && bid == 10010);
    CHECK(engine.best_ask(ask) && ask == 10020);
    CHECK(bid < ask);
    CHECK(engine.audit());
}

void test_the_sweep_stops_when_the_book_runs_dry() {
    harness::section("an aggressor larger than the whole book: empty on one side mid-sweep");
    RecordingSink sink;
    MatchingEngine engine(default_config(), sink);
    CHECK(ok(engine.on_new_order(order(1, 100, Side::Sell, 10000, 10, 1000))));
    CHECK(ok(engine.on_new_order(order(2, 101, Side::Sell, 10010, 10, 1001))));
    sink.clear();

    CHECK(ok(engine.on_new_order(order(9, 200, Side::Buy, 20000, 500, 1002))));
    CHECK(sink.count(EventKind::Trade) == 2);
    CHECK(engine.side(Side::Sell).empty());
    CHECK(engine.side(Side::Sell).level_count() == 0);
    CHECK(ladder(engine, Side::Buy) == "20000:480(1)");
    CHECK(sink.nth(EventKind::OrderAccepted, 0)->quantity == 20);
    CHECK(sink.nth(EventKind::OrderAccepted, 0)->resting_quantity == 480);
    CHECK(engine.audit());

    // And the mirror case: an aggressor into a COMPLETELY empty opposite side simply
    // rests. "Empty" is an ordinary state, not an error, and the loop's !empty() condition
    // is what stops it from spinning.
    sink.clear();
    CHECK(ok(engine.on_new_order(order(10, 300, Side::Sell, 30000, 7, 1003))));
    CHECK(sink.count(EventKind::Trade) == 0);
    CHECK(sink.count(EventKind::LevelUpdate) == 1);
    CHECK(ladder(engine, Side::Sell) == "30000:7(1)");
    CHECK(engine.audit());
}

void test_a_sweep_that_empties_every_level_it_touches() {
    harness::section("erasing levels from the container being walked: many levels, all die");
    RecordingSink sink;
    MatchingEngine engine(default_config(), sink);
    // Twelve levels, one order each. A single aggressor deletes all twelve. If the sweep
    // held an iterator across the erase, this is the test that corrupts the tree - and the
    // reason for twelve rather than two is that a red-black tree rebalances, so a
    // use-after-free is far more likely to be VISIBLE with enough nodes.
    for (int i = 0; i < 12; ++i) {
        CHECK(ok(engine.on_new_order(order(static_cast<OrderId>(i + 1), 100, Side::Sell,
                                           10000 + i * 10, 5, 1000 + i))));
    }
    CHECK(engine.side(Side::Sell).level_count() == 12);
    sink.clear();

    CHECK(ok(engine.on_new_order(order(99, 200, Side::Buy, 20000, 60, 2000))));
    CHECK(sink.count(EventKind::Trade) == 12);
    CHECK(sink.count(EventKind::LevelUpdate) == 12);
    CHECK(engine.side(Side::Sell).empty());
    CHECK(engine.side(Side::Sell).level_count() == 0);
    CHECK(engine.live_orders() == 0);  // the aggressor was fully filled, so nothing rested
    // Every LevelUpdate reports its level empty, and they arrive in ascending price order.
    bool all_empty = true;
    bool ascending = true;
    Price previous = 0;
    for (std::size_t i = 0; i < 12; ++i) {
        const Event* ev = sink.nth(EventKind::LevelUpdate, i);
        if (ev == nullptr || ev->resting_quantity != 0 || ev->order_count != 0) {
            all_empty = false;
        }
        if (i > 0 && ev != nullptr && !(ev->price > previous)) {
            ascending = false;
        }
        if (ev != nullptr) {
            previous = ev->price;
        }
    }
    CHECK(all_empty);
    CHECK(ascending);
    CHECK(engine.audit());
}

void test_a_new_level_appears_between_existing_ones() {
    harness::section("resting inside the spread: the new level becomes the best");
    RecordingSink sink;
    MatchingEngine engine(default_config(), sink);
    CHECK(ok(engine.on_new_order(order(1, 100, Side::Buy, 9990, 10, 1000))));
    CHECK(ok(engine.on_new_order(order(2, 200, Side::Sell, 10010, 10, 1001))));
    Price bid = 0;
    Price ask = 0;
    CHECK(engine.best_bid(bid) && bid == 9990);
    CHECK(engine.best_ask(ask) && ask == 10010);
    sink.clear();

    // A bid inside the spread does not cross (9990 < 10010 is not the test; 10000 < 10010
    // is), so it rests and becomes the new best bid.
    CHECK(ok(engine.on_new_order(order(3, 101, Side::Buy, 10000, 5, 1002))));
    CHECK(sink.count(EventKind::Trade) == 0);
    CHECK(ladder(engine, Side::Buy) == "10000:5(1) 9990:10(1)");
    CHECK(engine.best_bid(bid) && bid == 10000);
    CHECK(engine.audit());

    // Joining an EXISTING level appends at the back of that level's queue: no new level.
    sink.clear();
    CHECK(ok(engine.on_new_order(order(4, 102, Side::Buy, 10000, 7, 1003))));
    CHECK(engine.side(Side::Buy).level_count() == 2);
    CHECK(queue_at(engine, Side::Buy, 10000) == "3(5) 4(7)");
    CHECK(sink.nth(EventKind::LevelUpdate, 0)->resting_quantity == 12);
    CHECK(sink.nth(EventKind::LevelUpdate, 0)->order_count == 2);
    CHECK(engine.audit());
}

void test_cancel_across_levels_and_the_best_price_moving() {
    harness::section("cancelling the last order at the best level moves the touch");
    RecordingSink sink;
    MatchingEngine engine(default_config(), sink);
    CHECK(ok(engine.on_new_order(order(1, 100, Side::Buy, 10000, 10, 1000))));
    CHECK(ok(engine.on_new_order(order(2, 100, Side::Buy, 9990, 20, 1001))));
    CHECK(ok(engine.on_new_order(order(3, 100, Side::Buy, 9980, 30, 1002))));
    Price bid = 0;
    CHECK(engine.best_bid(bid) && bid == 10000);
    sink.clear();

    // Cancel the ONLY order at the best level: the level must disappear and the best price
    // must fall back to the next one. A book that kept the empty level would keep quoting
    // 10000 with nothing behind it.
    CHECK(ok(engine.on_cancel(1, 100)));
    CHECK(sink.count(EventKind::OrderCanceled) == 1);
    CHECK(sink.nth(EventKind::OrderCanceled, 0)->price == 10000);
    CHECK(sink.nth(EventKind::OrderCanceled, 0)->quantity == 10);
    CHECK(sink.nth(EventKind::OrderCanceled, 0)->reason == CancelReason::UserRequest);
    CHECK(sink.count(EventKind::LevelUpdate) == 1);
    CHECK(sink.nth(EventKind::LevelUpdate, 0)->price == 10000);
    CHECK(sink.nth(EventKind::LevelUpdate, 0)->resting_quantity == 0);  // deleted
    CHECK(engine.side(Side::Buy).level_at(10000) == nullptr);
    CHECK(engine.best_bid(bid) && bid == 9990);
    CHECK(ladder(engine, Side::Buy) == "9990:20(1) 9980:30(1)");
    CHECK(engine.audit());

    // Cancelling one of several at a level leaves the level alive with the survivors in
    // their original order.
    CHECK(ok(engine.on_new_order(order(4, 100, Side::Buy, 9990, 5, 1003))));
    CHECK(ok(engine.on_new_order(order(5, 100, Side::Buy, 9990, 6, 1004))));
    CHECK(queue_at(engine, Side::Buy, 9990) == "2(20) 4(5) 5(6)");
    sink.clear();
    CHECK(ok(engine.on_cancel(4, 100)));
    CHECK(queue_at(engine, Side::Buy, 9990) == "2(20) 5(6)");  // 5 did NOT jump the queue
    CHECK(sink.nth(EventKind::LevelUpdate, 0)->resting_quantity == 26);
    CHECK(engine.audit());

    // Authorisation and the race, unchanged in substance from step 2.
    CHECK(engine.on_cancel(2, 999) == Status::NotOrderOwner);
    CHECK(queue_at(engine, Side::Buy, 9990) == "2(20) 5(6)");
    CHECK(engine.on_cancel(1, 100) == Status::UnknownOrderId);  // already gone
    CHECK(engine.on_cancel(777, 100) == Status::UnknownOrderId);  // never existed
    CHECK(engine.audit());
}

void test_price_band_rejects_rather_than_clamps() {
    harness::section("out-of-band prices are REFUSED, never quietly moved");
    RecordingSink sink;
    MatchingEngine::Config config;
    config.min_price = 100;
    config.max_price = 200;
    config.max_live_orders = 16;
    MatchingEngine engine(config, sink);

    CHECK(engine.on_new_order(order(1, 100, Side::Buy, 99, 10, 1000)) == Status::PriceOutOfBand);
    CHECK(engine.on_new_order(order(2, 100, Side::Sell, 201, 10, 1001)) == Status::PriceOutOfBand);
    CHECK(sink.count(EventKind::OrderRejected) == 2);
    CHECK(sink.count(EventKind::LevelUpdate) == 0);  // nothing changed, so nothing to say
    CHECK(engine.side(Side::Buy).empty());
    CHECK(engine.side(Side::Sell).empty());
    // The boundaries themselves are INSIDE the band: an off-by-one here would silently
    // shrink every venue's price range by one tick at each end.
    CHECK(ok(engine.on_new_order(order(3, 100, Side::Buy, 100, 10, 1002))));
    CHECK(ok(engine.on_new_order(order(4, 200, Side::Sell, 200, 10, 1003))));
    CHECK(ladder(engine, Side::Buy) == "100:10(1)");
    CHECK(ladder(engine, Side::Sell) == "200:10(1)");
    CHECK(engine.audit());
}

void test_capacity_exhaustion_still_reports_the_fills() {
    harness::section("a full engine cancels the remainder and still reports what filled");
    RecordingSink sink;
    MatchingEngine::Config config = default_config();
    config.max_live_orders = 2;
    MatchingEngine engine(config, sink);
    CHECK(ok(engine.on_new_order(order(1, 100, Side::Sell, 10000, 4, 1000))));
    CHECK(ok(engine.on_new_order(order(2, 100, Side::Sell, 10010, 4, 1001))));
    CHECK(engine.live_orders() == 2);
    sink.clear();

    // First the case where nothing fills: a bid below the best ask, into a full engine.
    // Nothing dies, so no slot is freed, and the remainder has nowhere to go.
    CHECK(ok(engine.on_new_order(order(3, 200, Side::Buy, 9990, 16, 1002))));
    CHECK(sink.count(EventKind::Trade) == 0);
    CHECK(sink.count(EventKind::OrderCanceled) == 1);
    CHECK(sink.nth(EventKind::OrderCanceled, 0)->reason == CancelReason::EngineCapacity);
    CHECK(sink.nth(EventKind::OrderCanceled, 0)->quantity == 16);
    CHECK(engine.side(Side::Buy).empty());
    // The command was accepted: Status answers "did you take my command", and the event
    // stream answers "what happened to my order".
    CHECK(sink.nth(EventKind::OrderAccepted, 0)->quantity == 0);
    CHECK(sink.nth(EventKind::OrderAccepted, 0)->resting_quantity == 0);
    CHECK(engine.audit());

    // Now the version that fills first and then cannot rest: the fill frees one slot, and
    // the remainder takes it. Capacity is a LIVE-order count, not a high-water mark.
    sink.clear();
    CHECK(ok(engine.on_new_order(order(4, 200, Side::Buy, 10000, 10, 1003))));
    CHECK(sink.count(EventKind::Trade) == 1);
    CHECK(sink.nth(EventKind::OrderAccepted, 0)->quantity == 4);
    CHECK(sink.nth(EventKind::OrderAccepted, 0)->resting_quantity == 6);
    CHECK(ladder(engine, Side::Buy) == "10000:6(1)");
    CHECK(engine.audit());
}

void test_a_randomised_multi_level_session() {
    harness::section("randomised session over 20 price levels, audited after each command");
    RecordingSink sink;
    MatchingEngine::Config config;
    config.min_price = 9900;
    config.max_price = 10100;
    config.max_live_orders = 128;
    MatchingEngine engine(config, sink);

    // A hand-rolled LCG rather than std::mt19937 seeded from random_device: the sequence
    // must be identical on every machine and every run, or a failure cannot be reproduced.
    std::uint64_t rng = 24681357;
    const auto next_rand = [&rng]() {
        rng = rng * 6364136223846793005ull + 1442695040888963407ull;
        return static_cast<std::uint32_t>(rng >> 33);
    };

    OrderId next_id = 1;
    int audit_failures = 0;
    int crossed_observations = 0;
    int empty_level_observations = 0;
    int trades = 0;
    int cancels_accepted = 0;
    int cancels_too_late = 0;
    int rejects = 0;
    std::vector<std::pair<OrderId, ClientId>> live;

    for (int step = 0; step < 6000; ++step) {
        if (next_rand() % 100 < 70) {
            const Side s = (next_rand() % 2) == 0 ? Side::Buy : Side::Sell;
            // A price near the middle of the band, sometimes deeply aggressive so that
            // multi-level sweeps really happen.
            const Price price = 9950 + static_cast<Price>(next_rand() % 100);
            const Quantity q = 1 + (next_rand() % 30);
            const ClientId client = 100 + static_cast<ClientId>(next_rand() % 5);
            const OrderId id = next_id++;
            const std::size_t before = sink.count(EventKind::Trade);
            const Status st = engine.on_new_order(order(id, client, s, price, q, 1000 + step));
            if (ok(st)) {
                trades += static_cast<int>(sink.count(EventKind::Trade) - before);
                live.emplace_back(id, client);
            } else {
                ++rejects;
            }
        } else if (!live.empty()) {
            const std::size_t victim = next_rand() % live.size();
            const auto [id, client] = live[victim];
            if (ok(engine.on_cancel(id, client))) {
                ++cancels_accepted;
            } else {
                ++cancels_too_late;
            }
            live.erase(live.begin() + static_cast<std::ptrdiff_t>(victim));
        }

        if (!engine.audit()) {
            ++audit_failures;
        }
        // The two NEW invariants, checked independently of audit() so that a failure says
        // WHICH property broke rather than just "something".
        Price bid = 0;
        Price ask = 0;
        if (engine.best_bid(bid) && engine.best_ask(ask) && bid >= ask) {
            ++crossed_observations;
        }
        for (const Side s : {Side::Buy, Side::Sell}) {
            for (const auto& [price, level] : engine.side(s).levels()) {
                (void)price;
                if (level.empty()) {
                    ++empty_level_observations;
                }
            }
        }
        sink.clear();
    }

    CHECK(audit_failures == 0);
    CHECK(crossed_observations == 0);
    CHECK(empty_level_observations == 0);
    CHECK(engine.audit());
    // Proof the session was not vacuous.
    CHECK(trades > 500);
    CHECK(cancels_accepted > 20);
    CHECK(cancels_too_late > 20);
    std::printf("        (%d commands: %d trades, %d cancels ok, %d too late, %d rejects,\n",
                6000, trades, cancels_accepted, cancels_too_late, rejects);
    std::printf("         final book: %zu bid levels, %zu ask levels, %zu live orders)\n",
                engine.side(Side::Buy).level_count(), engine.side(Side::Sell).level_count(),
                engine.live_orders());
}

}  // namespace

int main() {
    std::printf("=============================================================\n");
    std::printf(" STEP 3: many price levels, the ordered structure, the sweep.\n");
    std::printf(" Learning: price-time priority as two nested orderings, the\n");
    std::printf(" three termination conditions of a sweep, iterator\n");
    std::printf(" invalidation while erasing levels, and the empty-level rule.\n");
    std::printf("=============================================================\n");

    test_levels_are_ordered_best_first_on_both_sides();
    test_better_price_helper();
    test_price_priority_beats_time_priority();
    test_time_priority_within_a_level_is_the_tie_break();
    test_the_sweep_crosses_several_levels_at_several_prices();
    test_the_sweep_stops_at_the_limit_price();
    test_the_sweep_stops_when_the_book_runs_dry();
    test_a_sweep_that_empties_every_level_it_touches();
    test_a_new_level_appears_between_existing_ones();
    test_cancel_across_levels_and_the_best_price_moving();
    test_price_band_rejects_rather_than_clamps();
    test_capacity_exhaustion_still_reports_the_fills();
    test_a_randomised_multi_level_session();

    const int rc = harness::report("STEP 3");
    std::printf("\nWhat step 4 must add, and why this step cannot get there:\n");
    std::printf("  Every new price level in this file is a MALLOC on the order-entry\n");
    std::printf("  path, every walk to the next level is a pointer chase into a cold\n");
    std::printf("  cache line, and every cancel is a linear search over the whole\n");
    std::printf("  book. None of that is WRONG - the answers are all correct - but\n");
    std::printf("  none of it is acceptable in an engine whose product is tail\n");
    std::printf("  latency. Step 4 replaces both naive containers: a flat array of\n");
    std::printf("  levels indexed by tick with an occupancy bitmap, and an intrusive\n");
    std::printf("  list of orders drawn from a fixed pool with an id index.\n");
    return rc;
}
