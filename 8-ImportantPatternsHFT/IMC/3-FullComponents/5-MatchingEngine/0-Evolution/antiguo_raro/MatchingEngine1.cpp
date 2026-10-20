// =============================================================================
// MatchingEngine1.cpp - STEP 1: one side, one price. Resting and cancelling only.
//
// Build and run alone:
//   g++ -std=c++20 -Wall -Wextra -Werror -o step1 MatchingEngine1.cpp && ./step1
//
// -----------------------------------------------------------------------------
// WHAT PROBLEM THIS STEP SOLVES
//
// Nothing has been built yet, so the problem is the first one: where do orders LIVE,
// and what does it mean for the venue to be holding one? Before any matching exists
// there is already a hard requirement hiding in the word "queue":
//
//   Two participants send an identical order at the same price. Which one gets filled
//   first when a buyer eventually arrives?
//
// The answer is the earlier one, always, and it is not a courtesy. It is the property
// that makes a public order book a fair market rather than a lottery, and on real
// venues it is enforceable in court. So step 1 is not "store some orders in a
// container", it is "store some orders in a structure that has a defensible notion of
// FIRST".
//
// WHAT I AM LEARNING IN THIS STEP
//
//   1. The vocabulary, precisely: aggressor vs resting, order vs execution, remaining
//      vs original quantity, command vs event, book vs level vs queue.
//   2. Why prices and quantities are INTEGERS here and floating point is not merely
//      discouraged but wrong.
//   3. What "the engine owns the truth" means: this program is the EXCHANGE. It is not
//      a feed handler reconstructing somebody else's book. Nothing here can be "stale",
//      because there is nothing upstream to be stale relative to.
//   4. Why the cancel path needs an order id, and what it costs to look one up.
//
// WHAT NEW MECHANISM IS INTRODUCED AND WHY IT IS UNAVOIDABLE
//
//   A FIFO queue of orders (std::vector used as a queue) plus an explicit rule that new
//   orders join at the BACK and consumption happens from the FRONT.
//
//   Unavoidable, because time priority is a promise about ORDER, and a container with
//   no defined order cannot make it. That single sentence rules out std::unordered_map
//   and std::set-keyed-by-id for the queue itself. It does not yet force anything more
//   sophisticated than a vector, and that is exactly the point of step 1: use the
//   simplest structure that can keep the promise, and let later steps show what breaks
//   it.
//
// WHAT IS DELIBERATELY STILL MISSING
//
//   - No second side. There are only bids. Nothing can trade, because there is nobody
//     to trade with. Step 2 adds asks and the crossing loop.
//   - No prices. Every order in this file is at the same price, so "price priority"
//     cannot even be expressed. Step 3 adds price levels.
//   - Cancel is a LINEAR SEARCH over the queue: O(n) in the number of live orders. Fine
//     at n = 5 in a test, indefensible at n = 100000 on a hot path. Step 4 fixes it with
//     an id -> slot index.
//   - Erasing from the middle of a std::vector is O(n) memmove and invalidates
//     references. Step 4 replaces it with an intrusive linked list.
//   - No amend, no time in force, no market orders, no self-trade prevention, no
//     sequence numbers, no event stream. Cancels are reported by return value only.
//   - No overflow checking on the level total. Step 6 makes the arithmetic honest.
//
// A NOTE ON WHAT IS ALREADY CORRECT
//
// Everything in this file is correct AT ITS SCOPE. When step 4 replaces the vector with
// an intrusive list, that is not a bug fix: the vector version keeps every promise it
// makes about priority. What changes is the SCOPE - the number of live orders and the
// latency budget - and the scope change is what forces the more complex structure. That
// distinction ("wrong" vs "narrower") is worth being able to state precisely, because an
// interviewer who hears "the simple version was broken" learns that you cannot tell the
// difference between a correctness problem and a performance problem.
// =============================================================================

#include <cstdint>
#include <cstdio>
#include <string>
#include <vector>

// =============================================================================
// SECTION 0: a minimal test harness.
//
// Every step file is self-verifying: it prints one line per assertion and exits
// non-zero if any assertion failed. Deliberately not <cassert>: assert() vanishes under
// NDEBUG, and a demonstration program that silently stops checking itself is worse than
// one with no checks at all, because it still looks convincing.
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
// SECTION 1: types.
//
// WHY INTEGERS AND NOT DOUBLE, stated as the argument to give out loud:
//
//   1. A price is not a real number, it is a COUNT of ticks. "0.01" is not representable
//      in binary floating point, so a book of decimal prices accumulates residue and
//      two prices that should compare equal do not.
//   2. Equality comparison is the entire matching decision. `bid >= ask` deciding a
//      trade must be exact. An epsilon comparison in a matching engine means the set of
//      trades depends on rounding, which is a different answer than the participant's.
//   3. Determinism. Integer arithmetic gives a bit-identical answer on every machine,
//      every compiler, every optimisation level. Floating point does not once the
//      compiler is allowed to contract or reassociate.
//   4. Regulators require a venue to be able to replay a session and reproduce it
//      exactly. Floating point makes that a hope rather than a guarantee.
//
// So Price is an integer number of ticks, and the mapping from ticks to a human decimal
// price is a PRESENTATION concern that lives outside the engine.
// =============================================================================
using Price = std::int64_t;      // ticks. Signed: some real instruments trade negative.
using Quantity = std::uint64_t;  // lots or shares. Never fractional in this project.
using OrderId = std::uint64_t;   // participant-assigned, unique within this book.
using ClientId = std::uint32_t;  // who owns the order. Needed for cancel authorisation.
using Timestamp = std::int64_t;  // nanoseconds since an arbitrary epoch, passed IN.

constexpr OrderId kInvalidOrderId = 0;
constexpr ClientId kInvalidClientId = 0;

// Every operation returns one of these. NOT exceptions, and this is a decision worth
// defending: a rejected order is not an exceptional condition, it is a completely
// ordinary outcome that happens thousands of times a second. Using exceptions for it
// would mean unwinding on the hot path, an unpredictable cost, and a control-flow edge
// that is invisible at the call site. Status codes make every failure a value that the
// caller must look at (the compiler enforces it via [[nodiscard]]).
enum class Status : std::uint8_t {
    Ok = 0,
    ZeroQuantity,     // an order for nothing is a bug in the sender, not liquidity
    DuplicateOrderId, // this id is already live in this book
    UnknownOrderId,   // cancel for an order that is not here (or never was)
    NotOrderOwner,    // right id, wrong client
    BookFull,         // capacity exhausted: bounded state, by design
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
    }
    return "??";
}

// A resting order: one participant's standing offer to trade.
//
// Note what is NOT here. There is no "original quantity" field, only `remaining`.
// Original quantity is the participant's business (they sent it), and keeping a second
// copy of it in the book means two numbers that can disagree. There is also no price:
// in step 1 the whole book is one price, and duplicating that price into every order
// would be the same mistake at a different scale.
struct RestingOrder {
    OrderId id = kInvalidOrderId;
    ClientId client = kInvalidClientId;
    Quantity remaining = 0;
    Timestamp entry_ts = 0;  // for diagnostics and audit trails, NOT for priority

    [[nodiscard]] bool live() const noexcept { return id != kInvalidOrderId; }
};

// -----------------------------------------------------------------------------
// A crucial subtlety about entry_ts.
//
// Priority is decided by POSITION IN THE QUEUE, not by comparing timestamps. It would
// seem natural to sort by entry_ts instead, and that is a trap worth having an answer
// for:
//
//   - Two orders can share a timestamp (clock granularity, or a batch that arrives in
//     one packet). Sorting by timestamp then leaves their relative order UNDEFINED,
//     which is precisely the property we are trying to guarantee.
//   - A clock can go backwards (NTP correction) or be re-read inconsistently across
//     cores. The queue's position cannot.
//   - Reading a clock inside the engine would make replay non-deterministic, so the
//     timestamp is passed IN as part of the command and never read here.
//
// So the timestamp is carried for audit and for the outbound messages, and the ORDER of
// the queue is the authority. This is the first place in the project where a piece of
// state exists for reporting and explicitly does not participate in a decision, and
// being clear about which fields decide things is most of what makes a design
// reviewable.
// -----------------------------------------------------------------------------

// =============================================================================
// SECTION 2: the single-level book.
//
// One side (bids), one price, a FIFO queue. That is the whole data structure.
//
// ALTERNATIVES CONSIDERED AND REJECTED for the queue container:
//
//   std::list<RestingOrder>
//     Pros: O(1) erase from the middle given an iterator, and references stay valid.
//     Cons: one heap allocation per order, on the order-entry hot path, and every node
//           is a separate cache line reached by pointer chase. A sweep would miss the
//           cache on every single order. Rejected for allocation alone: "no allocation
//           on the hot path" is a hard rule in this project, and std::list breaks it on
//           the most frequent operation there is.
//
//   std::deque<RestingOrder>
//     Pros: O(1) push_back and pop_front, contiguous in chunks, no per-order allocation
//           in practice.
//     Cons: erase from the MIDDLE (which is what cancel is) is still O(n), and the
//           chunked layout makes index arithmetic implementation-defined, so I cannot
//           build a stable id -> slot map on top of it later. It is genuinely a
//           reasonable choice for step 1; I choose vector because step 4 wants to talk
//           about stable slot indices and vector makes that concrete.
//
//   std::map<OrderId, RestingOrder>
//     Rejected outright: it orders by ID, which has nothing to do with time. A
//     participant choosing id 1 would jump the queue. This is worth saying out loud
//     because "just use a map" is a common reflex and here it is not a performance
//     mistake, it is a CORRECTNESS mistake.
//
//   std::vector<RestingOrder> (chosen)
//     Pros: contiguous, zero allocation once reserved, trivial to reason about, index
//           of an element is a meaningful and stable-enough handle to build on.
//     Cons: erase from the middle is O(n) memmove AND it invalidates every index after
//           the erased one, which is a real problem the moment an index-based lookup
//           exists. Step 1 sidesteps it by erasing honestly and paying the O(n).
//
// CAPACITY: fixed and reserved up front. An unbounded book is unbounded memory, and a
// venue that can be pushed into an allocation (or an OOM) by a flood of small orders has
// a denial-of-service problem, not a capacity problem. Bounded state with an explicit
// BookFull rejection is the honest design, and it is also what makes "no allocation on
// the hot path" true rather than aspirational.
// =============================================================================
class SingleLevelBook {
public:
    explicit SingleLevelBook(Price price, std::size_t capacity)
        : price_(price), capacity_(capacity) {
        // The one and only allocation in the lifetime of this book. Everything after
        // this point is index arithmetic on memory that already exists.
        orders_.reserve(capacity);
    }

    [[nodiscard]] Price price() const noexcept { return price_; }
    [[nodiscard]] std::size_t order_count() const noexcept { return orders_.size(); }
    [[nodiscard]] Quantity total_quantity() const noexcept { return total_quantity_; }
    [[nodiscard]] bool empty() const noexcept { return orders_.empty(); }
    [[nodiscard]] std::size_t capacity() const noexcept { return capacity_; }

    // Read-only view of the queue, front first. Used by the tests to assert the ORDER,
    // which is the property that aggregate quantity cannot express: a level holding
    // 10 then 20 and a level holding 20 then 10 both total 30, and they are different
    // books.
    [[nodiscard]] const std::vector<RestingOrder>& queue() const noexcept { return orders_; }

    // Rest a new order at the back of the queue.
    //
    // Validation order is part of the contract, not an accident: cheapest and most
    // clearly-the-sender's-fault checks first, so a malformed order never gets far
    // enough to touch state. It also means the returned Status is stable - a command
    // that is both zero-quantity and a duplicate always reports ZeroQuantity - and a
    // stable answer is something a client can build logic against.
    [[nodiscard]] Status rest(OrderId id, ClientId client, Quantity quantity, Timestamp ts) {
        if (quantity == 0) {
            return Status::ZeroQuantity;
        }
        if (id == kInvalidOrderId) {
            // Reusing UnknownOrderId rather than inventing InvalidOrderId: id 0 is the
            // sentinel for "no order", so an order claiming it is asking for an order
            // that cannot exist.
            return Status::UnknownOrderId;
        }
        if (client == kInvalidClientId) {
            return Status::NotOrderOwner;
        }
        // Duplicate detection is not optional. Without it, two live orders share an id
        // and a later cancel is ambiguous - and the engine would have to pick one,
        // silently, which is exactly the kind of arbitrary decision that makes a venue
        // unreviewable.
        if (find_slot(id) != kNoSlot) {
            return Status::DuplicateOrderId;
        }
        // Capacity check BEFORE mutating anything. Checking after would mean rolling
        // back, and a partially applied command is the hardest class of bug to find.
        if (orders_.size() >= capacity_) {
            return Status::BookFull;
        }

        RestingOrder order;
        order.id = id;
        order.client = client;
        order.remaining = quantity;
        order.entry_ts = ts;
        orders_.push_back(order);  // BACK: newest has worst priority. The core rule.
        total_quantity_ += quantity;
        return Status::Ok;
    }

    // Cancel by order id.
    //
    // Two checks that look like bureaucracy and are not:
    //
    //   UnknownOrderId - the order is not here. Note the engine CANNOT distinguish
    //   "already filled a microsecond ago" from "never existed", and deliberately does
    //   not try. Remembering dead orders forever is unbounded state on the hot path.
    //   The consequence is real and must be volunteered: a client whose cancel crosses
    //   a fill in flight gets UnknownOrderId, and resolves it by matching the fill it is
    //   about to receive against its own outstanding cancel. Step 2 demonstrates this
    //   race once there is something that can fill an order.
    //
    //   NotOrderOwner - right id, wrong client. Without it, any participant could cancel
    //   any order in the book by guessing ids, which is not a bug, it is a market
    //   manipulation tool.
    [[nodiscard]] Status cancel(OrderId id, ClientId client) {
        const std::size_t slot = find_slot(id);
        if (slot == kNoSlot) {
            return Status::UnknownOrderId;
        }
        if (orders_[slot].client != client) {
            return Status::NotOrderOwner;
        }
        remove_slot(slot);
        return Status::Ok;
    }

    // Reduce an order's remaining quantity. Not a full amend (step 5 owns that), just
    // the piece needed to talk about priority: a DECREASE keeps its place in the queue.
    // The reason is economic rather than technical, and it is the same at every venue -
    // reducing takes liquidity AWAY from the market, and charging queue position for it
    // would penalise the honest act of shrinking an order you no longer fully want.
    //
    // An INCREASE is not offered here at all, precisely because it must NOT keep
    // priority and this file has no mechanism to move an order to the back. Offering it
    // and quietly keeping priority would be the worst of the three options.
    [[nodiscard]] Status reduce(OrderId id, ClientId client, Quantity new_remaining) {
        if (new_remaining == 0) {
            // A reduce to zero is a cancel wearing a disguise. Rejecting it forces the
            // sender to say what they mean, which keeps the event stream honest: the
            // downstream consumer sees a cancel, not a mystery amend to nothing.
            return Status::ZeroQuantity;
        }
        const std::size_t slot = find_slot(id);
        if (slot == kNoSlot) {
            return Status::UnknownOrderId;
        }
        if (orders_[slot].client != client) {
            return Status::NotOrderOwner;
        }
        if (new_remaining >= orders_[slot].remaining) {
            // Not a reduce. Returning ZeroQuantity would be a lie, so this file simply
            // has no status for it yet; the closest honest answer is that the command is
            // not a reduction. Step 5 introduces the full amend vocabulary
            // (QuantityIncrease, AmendIsNoOp) rather than overloading an existing code.
            return Status::ZeroQuantity;
        }
        total_quantity_ -= (orders_[slot].remaining - new_remaining);
        orders_[slot].remaining = new_remaining;
        // Position in orders_ is untouched. THAT is the priority guarantee, expressed as
        // the absence of code.
        return Status::Ok;
    }

    // The front of the queue: the order that would be filled first. Returns nullptr on
    // an empty book rather than throwing or returning a reference to nothing, because
    // "the book is empty" is an ordinary state, not an error.
    [[nodiscard]] const RestingOrder* front() const noexcept {
        return orders_.empty() ? nullptr : &orders_.front();
    }

    // Consume quantity from the front of the queue, as a matching engine eventually
    // will. There is no counterparty in step 1, so this is not yet a trade - it is the
    // mechanical half of one, isolated so the queue discipline can be tested before any
    // matching logic exists to blame.
    //
    // Returns how much was actually consumed, which can be less than requested when the
    // book runs dry. Reporting the shortfall rather than asserting is the right shape:
    // in step 2 the caller (the crossing loop) has to decide what to do with a remainder,
    // and that decision is the whole content of time-in-force later on.
    [[nodiscard]] Quantity consume_from_front(Quantity wanted) {
        Quantity consumed = 0;
        while (wanted > 0 && !orders_.empty()) {
            RestingOrder& head = orders_.front();
            const Quantity fill = (head.remaining <= wanted) ? head.remaining : wanted;
            head.remaining -= fill;
            total_quantity_ -= fill;
            consumed += fill;
            wanted -= fill;
            // Exactly-zero handling. The resting order is removed when it reaches zero,
            // not when it goes below zero (it cannot) and not "eventually". A zero-
            // quantity order left in the queue would occupy priority it no longer earns
            // and would be visible to consumers as phantom liquidity. This is the first
            // appearance of the fill-to-exactly-zero boundary, which is one of the
            // classic places to introduce an off-by-one.
            if (head.remaining == 0) {
                remove_slot(0);
            }
        }
        return consumed;
    }

    // A structural self-check. Cheap here, and it grows into the real invariant checker
    // in step 6. The habit it encodes: for every DENORMALISED value (a cached total, a
    // count, a best price), there must be a way to re-derive it from the authoritative
    // structure and compare. Denormalised state that nothing verifies is where books go
    // quietly wrong.
    [[nodiscard]] bool audit() const {
        Quantity recomputed = 0;
        for (const RestingOrder& order : orders_) {
            if (!order.live()) {
                return false;  // a dead order must never occupy a queue slot
            }
            if (order.remaining == 0) {
                return false;  // nor a zero-quantity one
            }
            recomputed += order.remaining;
        }
        if (recomputed != total_quantity_) {
            return false;  // the cached total drifted from the walked truth
        }
        // Ids must be unique among live orders, or cancel is ambiguous.
        for (std::size_t i = 0; i < orders_.size(); ++i) {
            for (std::size_t j = i + 1; j < orders_.size(); ++j) {
                if (orders_[i].id == orders_[j].id) {
                    return false;
                }
            }
        }
        return orders_.size() <= capacity_;
    }

private:
    static constexpr std::size_t kNoSlot = static_cast<std::size_t>(-1);

    // THE O(n) THAT DEFINES THIS STEP'S CEILING.
    //
    // A linear scan for the order id. At 5 orders it is faster than any hash table. At
    // 100000 orders it is 100000 comparisons across ~2 MB of memory, on the cancel path,
    // which on a real venue is the MOST frequent command of all (most orders are
    // cancelled, not filled). Step 4 replaces it with an id -> slot index.
    //
    // Saying "it is O(n) and here is the n at which I care" is a much better interview
    // answer than pre-emptively building a hash map in step 1 and being unable to
    // explain why.
    [[nodiscard]] std::size_t find_slot(OrderId id) const noexcept {
        for (std::size_t i = 0; i < orders_.size(); ++i) {
            if (orders_[i].id == id) {
                return i;
            }
        }
        return kNoSlot;
    }

    // Erase preserving queue order.
    //
    // The tempting optimisation is swap-and-pop: move the last element into the hole and
    // shrink. It is O(1) instead of O(n)... and it DESTROYS TIME PRIORITY, because the
    // newest order teleports into a cancelled order's place in the queue. This is the
    // single most instructive trap in step 1: the fast operation is not merely worse
    // here, it is incorrect, and no amount of benchmarking would reveal it. Only a test
    // that asserts the ORDER of the queue catches it, which is why the tests below
    // compare queue contents element by element rather than just totals.
    void remove_slot(std::size_t slot) {
        total_quantity_ -= orders_[slot].remaining;
        orders_.erase(orders_.begin() + static_cast<std::ptrdiff_t>(slot));
    }

    Price price_;
    std::size_t capacity_;
    std::vector<RestingOrder> orders_;  // front = best priority
    Quantity total_quantity_ = 0;       // denormalised sum, verified by audit()
};

// =============================================================================
// SECTION 3: tests.
// =============================================================================
namespace {

// Renders the queue as "id(remaining) id(remaining) ...", front first. Comparing this
// string is how the tests assert ORDER rather than just aggregates.
[[nodiscard]] std::string queue_string(const SingleLevelBook& book) {
    std::string out;
    for (const RestingOrder& order : book.queue()) {
        if (!out.empty()) {
            out += " ";
        }
        out += std::to_string(order.id);
        out += "(";
        out += std::to_string(order.remaining);
        out += ")";
    }
    return out;
}

void test_resting_appends_to_the_back() {
    harness::section("resting appends to the back, so arrival order is queue order");
    SingleLevelBook book(10000, 8);
    CHECK(book.empty());
    CHECK(book.total_quantity() == 0);
    CHECK(book.front() == nullptr);
    CHECK(book.price() == 10000);

    CHECK(ok(book.rest(1, 100, 10, 1000)));
    CHECK(ok(book.rest(2, 101, 20, 1001)));
    CHECK(ok(book.rest(3, 102, 30, 1002)));

    CHECK(book.order_count() == 3);
    CHECK(book.total_quantity() == 60);
    CHECK(queue_string(book) == "1(10) 2(20) 3(30)");
    CHECK(book.front() != nullptr);
    CHECK(book.front()->id == 1);  // first in is first to be filled
    CHECK(book.audit());
}

void test_validation_rejects_before_touching_state() {
    harness::section("every rejection leaves the book byte-identical");
    SingleLevelBook book(10000, 3);
    CHECK(ok(book.rest(1, 100, 10, 1000)));
    const std::string before = queue_string(book);
    const Quantity total_before = book.total_quantity();

    CHECK(book.rest(2, 100, 0, 1001) == Status::ZeroQuantity);
    CHECK(book.rest(kInvalidOrderId, 100, 5, 1001) == Status::UnknownOrderId);
    CHECK(book.rest(2, kInvalidClientId, 5, 1001) == Status::NotOrderOwner);
    CHECK(book.rest(1, 100, 5, 1001) == Status::DuplicateOrderId);
    // The duplicate check sees the id regardless of which client sends it: an id is
    // unique in the BOOK, not per client. (A venue that scoped ids per session would
    // key the index on (session, id); that is a gateway concern, mentioned so the
    // boundary is explicit.)
    CHECK(book.rest(1, 999, 5, 1001) == Status::DuplicateOrderId);

    CHECK(queue_string(book) == before);
    CHECK(book.total_quantity() == total_before);
    CHECK(book.order_count() == 1);
    CHECK(book.audit());

    // Precedence: an order that is BOTH zero-quantity and a duplicate reports the
    // cheaper check, every time. A stable answer is something a client can code against.
    CHECK(book.rest(1, 100, 0, 1002) == Status::ZeroQuantity);
}

void test_capacity_is_bounded_and_refused_cleanly() {
    harness::section("a full book refuses rather than allocating");
    SingleLevelBook book(10000, 3);
    CHECK(ok(book.rest(1, 100, 10, 1000)));
    CHECK(ok(book.rest(2, 100, 10, 1001)));
    CHECK(ok(book.rest(3, 100, 10, 1002)));
    CHECK(book.order_count() == book.capacity());
    CHECK(book.rest(4, 100, 10, 1003) == Status::BookFull);
    CHECK(book.order_count() == 3);
    CHECK(book.total_quantity() == 30);
    CHECK(queue_string(book) == "1(10) 2(10) 3(10)");
    // Cancelling one frees exactly one slot: capacity is a live-order count, not a
    // high-water mark.
    CHECK(ok(book.cancel(2, 100)));
    CHECK(ok(book.rest(4, 100, 7, 1004)));
    CHECK(queue_string(book) == "1(10) 3(10) 4(7)");
    CHECK(book.audit());
}

void test_cancel_preserves_the_order_of_the_survivors() {
    harness::section("cancel from the MIDDLE must not reorder anybody (the swap-and-pop trap)");
    SingleLevelBook book(10000, 8);
    CHECK(ok(book.rest(1, 100, 10, 1000)));
    CHECK(ok(book.rest(2, 101, 20, 1001)));
    CHECK(ok(book.rest(3, 102, 30, 1002)));
    CHECK(ok(book.rest(4, 103, 40, 1003)));

    CHECK(ok(book.cancel(2, 101)));
    // If remove_slot used swap-and-pop, this would read "1(10) 4(40) 3(30)": order 4
    // would have jumped ahead of order 3 despite arriving later. The total quantity
    // would be identical in both cases, which is exactly why asserting only totals is
    // not enough.
    CHECK(queue_string(book) == "1(10) 3(30) 4(40)");
    CHECK(book.total_quantity() == 80);
    CHECK(book.front()->id == 1);

    CHECK(ok(book.cancel(1, 100)));  // cancel the FRONT
    CHECK(queue_string(book) == "3(30) 4(40)");
    CHECK(book.front()->id == 3);
    CHECK(ok(book.cancel(4, 103)));  // cancel the BACK
    CHECK(queue_string(book) == "3(30)");
    CHECK(book.total_quantity() == 30);
    CHECK(book.audit());
}

void test_cancel_authorisation_and_unknown_ids() {
    harness::section("cancel needs the right owner, and an absent order is not an error state");
    SingleLevelBook book(10000, 8);
    CHECK(ok(book.rest(1, 100, 10, 1000)));
    CHECK(ok(book.rest(2, 101, 20, 1001)));

    CHECK(book.cancel(1, 999) == Status::NotOrderOwner);
    CHECK(book.order_count() == 2);  // the failed cancel changed nothing
    CHECK(book.cancel(77, 100) == Status::UnknownOrderId);
    CHECK(book.order_count() == 2);

    CHECK(ok(book.cancel(1, 100)));
    // The SECOND cancel of the same id. This is the shape of the cancel-versus-fill
    // race, without a fill yet: the engine has no memory of order 1, so it cannot say
    // "you already cancelled that". Idempotence is the client's problem, and the
    // engine's job is to answer honestly and cheaply.
    CHECK(book.cancel(1, 100) == Status::UnknownOrderId);
    CHECK(queue_string(book) == "2(20)");
    CHECK(book.audit());
}

void test_reduce_retains_priority() {
    harness::section("a quantity DECREASE keeps its place in the queue");
    SingleLevelBook book(10000, 8);
    CHECK(ok(book.rest(1, 100, 10, 1000)));
    CHECK(ok(book.rest(2, 101, 20, 1001)));
    CHECK(ok(book.rest(3, 102, 30, 1002)));

    CHECK(ok(book.reduce(1, 100, 4)));  // the FRONT order shrinks
    CHECK(queue_string(book) == "1(4) 2(20) 3(30)");  // still at the front
    CHECK(book.total_quantity() == 54);
    CHECK(book.front()->id == 1);

    CHECK(ok(book.reduce(3, 102, 1)));  // the BACK order shrinks
    CHECK(queue_string(book) == "1(4) 2(20) 3(1)");
    CHECK(book.total_quantity() == 25);

    // Refusals: not the owner, not present, not actually a reduction, and not zero.
    CHECK(book.reduce(1, 999, 2) == Status::NotOrderOwner);
    CHECK(book.reduce(77, 100, 2) == Status::UnknownOrderId);
    CHECK(book.reduce(1, 100, 4) == Status::ZeroQuantity);  // equal: no change
    CHECK(book.reduce(1, 100, 9) == Status::ZeroQuantity);  // larger: an increase
    CHECK(book.reduce(1, 100, 0) == Status::ZeroQuantity);  // zero: say "cancel" instead
    CHECK(queue_string(book) == "1(4) 2(20) 3(1)");
    CHECK(book.total_quantity() == 25);
    CHECK(book.audit());
}

void test_consumption_is_strictly_from_the_front() {
    harness::section("consuming quantity walks the queue front to back and stops exactly");
    SingleLevelBook book(10000, 8);
    CHECK(ok(book.rest(1, 100, 10, 1000)));
    CHECK(ok(book.rest(2, 101, 20, 1001)));
    CHECK(ok(book.rest(3, 102, 30, 1002)));

    // Partial fill of the front order only.
    CHECK(book.consume_from_front(4) == 4);
    CHECK(queue_string(book) == "1(6) 2(20) 3(30)");
    CHECK(book.total_quantity() == 56);

    // Exactly finishing the front order removes it and touches nothing else. The
    // fill-to-exactly-zero boundary.
    CHECK(book.consume_from_front(6) == 6);
    CHECK(queue_string(book) == "2(20) 3(30)");
    CHECK(book.order_count() == 2);

    // Spanning two orders: the first is finished, the second partially filled.
    CHECK(book.consume_from_front(25) == 25);
    CHECK(queue_string(book) == "3(25)");
    CHECK(book.total_quantity() == 25);

    // Asking for more than exists: consume everything, report the truth, leave an empty
    // but VALID book. A remainder is the caller's problem, which is what time-in-force
    // eventually formalises.
    CHECK(book.consume_from_front(1000) == 25);
    CHECK(book.empty());
    CHECK(book.total_quantity() == 0);
    CHECK(book.front() == nullptr);
    CHECK(book.audit());

    // Consuming from an empty book is a no-op that reports zero, not a crash.
    CHECK(book.consume_from_front(5) == 0);
    CHECK(book.audit());
}

void test_a_longer_session_stays_consistent() {
    harness::section("a deterministic mixed session, audited after every command");
    SingleLevelBook book(10000, 64);
    OrderId next_id = 1;
    Quantity expected_total = 0;
    std::vector<OrderId> live;

    // A fixed pseudo-random schedule. A hand-rolled linear congruential generator, NOT
    // std::mt19937 with a random_device seed: the sequence must be identical on every
    // machine and every run, or a failure cannot be reproduced. Determinism in the TEST
    // matters for the same reason it matters in the engine.
    std::uint64_t rng = 12345;
    const auto next_rand = [&rng]() {
        rng = rng * 6364136223846793005ull + 1442695040888963407ull;
        return static_cast<std::uint32_t>(rng >> 33);
    };

    int audit_failures = 0;
    int consistency_failures = 0;
    for (int step = 0; step < 2000; ++step) {
        const std::uint32_t action = next_rand() % 100;
        if (action < 55 && book.order_count() < book.capacity()) {
            const Quantity q = 1 + (next_rand() % 50);
            const OrderId id = next_id++;
            if (ok(book.rest(id, 100 + (id % 4), q, 1000 + static_cast<Timestamp>(step)))) {
                live.push_back(id);
                expected_total += q;
            }
        } else if (action < 80 && !live.empty()) {
            const std::size_t victim = next_rand() % live.size();
            const OrderId id = live[victim];
            // Find the order's remaining so the expected total can be maintained
            // independently of the book's own cached number - the whole point is to
            // cross-check the book against a total computed elsewhere.
            Quantity removed = 0;
            for (const RestingOrder& o : book.queue()) {
                if (o.id == id) {
                    removed = o.remaining;
                    break;
                }
            }
            if (ok(book.cancel(id, 100 + (id % 4)))) {
                expected_total -= removed;
                live.erase(live.begin() + static_cast<std::ptrdiff_t>(victim));
            }
        } else if (!book.empty()) {
            const Quantity wanted = 1 + (next_rand() % 80);
            const Quantity consumed = book.consume_from_front(wanted);
            expected_total -= consumed;
            // Rebuild the live list from the book: consumption may have removed several
            // orders, and guessing which would be reimplementing the engine inside the
            // test.
            live.clear();
            for (const RestingOrder& o : book.queue()) {
                live.push_back(o.id);
            }
        }
        if (!book.audit()) {
            ++audit_failures;
        }
        if (book.total_quantity() != expected_total) {
            ++consistency_failures;
        }
    }
    CHECK(audit_failures == 0);
    CHECK(consistency_failures == 0);
    CHECK(book.audit());
    // The session actually did something, so the two zeros above are not vacuous.
    CHECK(next_id > 100);
    std::printf("        (session issued %llu orders; final book holds %zu, total %llu)\n",
                static_cast<unsigned long long>(next_id - 1), book.order_count(),
                static_cast<unsigned long long>(book.total_quantity()));
}

}  // namespace

int main() {
    std::printf("=============================================================\n");
    std::printf(" STEP 1: one side, one price. Resting and cancelling only.\n");
    std::printf(" Learning: what a queue promises, and why time priority is a\n");
    std::printf(" structural property rather than a comparison on timestamps.\n");
    std::printf("=============================================================\n");

    test_resting_appends_to_the_back();
    test_validation_rejects_before_touching_state();
    test_capacity_is_bounded_and_refused_cleanly();
    test_cancel_preserves_the_order_of_the_survivors();
    test_cancel_authorisation_and_unknown_ids();
    test_reduce_retains_priority();
    test_consumption_is_strictly_from_the_front();
    test_a_longer_session_stays_consistent();

    const int rc = harness::report("STEP 1");
    std::printf("\nWhat step 2 must add, and why this step cannot get there:\n");
    std::printf("  There is only one side, so no order in this file can ever TRADE.\n");
    std::printf("  Matching needs a counterparty, which means a second queue and a\n");
    std::printf("  rule for deciding when a buy and a sell are compatible. That rule\n");
    std::printf("  is where the words 'aggressor' and 'crossing' start to mean\n");
    std::printf("  something, and it is the whole content of step 2.\n");
    return rc;
}
