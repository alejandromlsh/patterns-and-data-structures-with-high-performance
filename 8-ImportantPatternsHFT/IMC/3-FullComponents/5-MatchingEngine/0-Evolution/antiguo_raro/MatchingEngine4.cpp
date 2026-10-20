// =============================================================================
// MatchingEngine4.cpp - STEP 4: the production data structures.
//   flat level array + occupancy bitmap + cached best tick
//   intrusive doubly linked FIFO per level + fixed-capacity node pool
//   order id -> node index, open addressed, no allocation
//
// Build and run alone:
//   g++ -std=c++20 -Wall -Wextra -Werror -o step4 MatchingEngine4.cpp && ./step4
//
// -----------------------------------------------------------------------------
// WHAT PROBLEM THIS STEP SOLVES THAT STEP 3 COULD NOT
//
// Step 3 gives the RIGHT ANSWERS. Every trade, every priority decision, every event in
// step 3 is correct, and none of the code below changes any of them. What step 3 cannot
// do is answer FAST AND PREDICTABLY, and in this business that is a functional
// requirement rather than a nicety, because the product being sold is the tail of the
// latency distribution.
//
// Three specific costs, each of which has to be named before it can be removed:
//
//   1. std::map ALLOCATES a red-black tree node every time a price level appears, on the
//      order-entry path. malloc is where an unbounded pause comes from: it can take a
//      lock, it can touch a new page, it can trigger an arena refill. A burst of orders
//      at fresh prices - which is exactly what happens when the market moves - turns into
//      a burst of allocations at the worst possible moment.
//   2. Walking from one level to the next in a tree is a POINTER CHASE. The next node is
//      wherever the allocator put it, so the sweep takes a probable cache miss per level,
//      and it cannot prefetch because it cannot know the address until the current load
//      returns. A ten-level sweep is ten serialised memory round trips.
//   3. Cancel is a LINEAR SEARCH over the whole book. On a real venue most orders are
//      cancelled rather than filled, so this is the hottest path there is, and its cost
//      grows with book depth - the opposite of what you want, since a deep book is a busy
//      market.
//
// WHAT I AM LEARNING IN THIS STEP
//
//   1. Flat array indexed by tick: turning a SEARCH into ARITHMETIC.
//   2. Hierarchical bitmaps: finding the next occupied level with a couple of word scans
//      instead of a tree descent, and why a cached best tick still pays on top of that.
//   3. Intrusive linked lists: the list pointers live INSIDE the payload, so linking and
//      unlinking allocate nothing and an unlink from the middle is O(1).
//   4. A fixed-capacity node pool with a free list threaded through the unused nodes, and
//      why the free list costs zero extra memory.
//   5. INDICES INSTEAD OF POINTERS, and the four separate reasons that is better here.
//   6. Open addressing with BACKWARD-SHIFT DELETION: a hash map with no allocation, no
//      tombstones, and a bounded probe length.
//   7. How to argue that a rewrite is behaviour-preserving: this file runs a std::map
//      reference model alongside the fast engine and asserts the two event streams are
//      identical, which is a much stronger claim than "the tests still pass".
//
// WHY THIS STEP CONTAINS TWO SUBSTITUTIONS AND IS STILL ONE IDEA
//
// It replaces the level container AND the order container. That looks like two steps, and
// the reason it is one is that both replacements are forced by the SAME pressure and are
// coupled by the SAME mechanism: once orders live in a pool addressed by index, a level is
// just a pair of indices, which is what makes a level small enough (24 bytes) for a flat
// array over the whole price band to be affordable. Doing only half of it would mean a
// flat array of levels each owning a std::vector - which still allocates - or an intrusive
// list per level inside a std::map - which still chases pointers to find the level. The
// two changes are one decision: EVERY hot-path lookup becomes arithmetic on memory that
// already exists.
//
// WHAT IS DELIBERATELY STILL MISSING
//
//   - No time in force: a remainder still always rests. IOC and FOK are step 5.
//   - No amend, no market orders: step 5.
//   - No self-trade prevention, no sequence numbers, no overflow-checked arithmetic, and
//     no full invariant checker with named violations: step 6.
//   - The bitmap here is TWO levels, which covers tick counts up to 64*64*64 = 262144 with
//     a short linear scan of the top level. A third level would push that to 16.7 million
//     with no scan at all. Two is enough for any single instrument's realistic band and
//     keeps the code readable; the extension is mechanical.
//   - Memory is proportional to the BAND, not to the number of live levels. That is the
//     price of this structure and it must be volunteered: at 24 bytes per level a 65536-
//     tick band costs about 1.6 MB per side, so about 3.1 MB per instrument. That is
//     nothing for one instrument and it is 31 GB for ten thousand, which is exactly where
//     this structure stops being the right answer.
//
// WAS STEP 3 WRONG, OR MERELY NARROWER?
//
//   NEITHER, and this is the most interesting answer in the series. Step 3 is not narrower
//   in FUNCTION - it does everything this file does, with the same results. It is narrower
//   in NON-FUNCTIONAL scope: it is correct for any book size and acceptable only while
//   allocation and cache misses are affordable. So the honest sentence is: "step 3 is a
//   correct implementation of the semantics, and step 4 is a different implementation of
//   the SAME semantics under a latency budget." The differential test at the end of this
//   file is what turns that sentence from a claim into a demonstration.
//
//   That also makes step 3 genuinely useful rather than discarded: it is the ORACLE. When
//   the fast structure disagrees with the simple one, the simple one is presumed right.
// =============================================================================

#include <cstdint>
#include <cstdio>
#include <map>
#include <string>
#include <vector>

// =============================================================================
// SECTION 0: minimal self-verifying test harness (reproduced).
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
// SECTION 1: types (reproduced from steps 1 to 3, plus the index types).
// =============================================================================
using Price = std::int64_t;
using Quantity = std::uint64_t;
using OrderId = std::uint64_t;
using ClientId = std::uint32_t;
using Timestamp = std::int64_t;

// NEW IN STEP 4. Both are 32-bit on purpose, and the choice is worth defending.
//
// WHY INDICES INSTEAD OF POINTERS - four independent reasons:
//
//   1. SIZE. 4 bytes instead of 8. A node carrying prev and next saves 8 bytes, and at
//      24 or 32 bytes per node that is a real fraction of a cache line. More orders per
//      line means fewer misses walking a queue.
//   2. RELOCATABILITY. The pool can be moved, copied, snapshotted, or mapped at a
//      different address, and every link still means what it meant. A structure full of
//      pointers is welded to one address space, so it cannot be memcpy'd to a warm spare
//      or written to a file for post-trade analysis.
//   3. DETECTABILITY. A corrupt index can be bounds-checked in one comparison. A corrupt
//      pointer is only detectable by dereferencing it, which is to say by crashing, or
//      worse by not crashing.
//   4. SERIALISABILITY. Indices survive a write to disk or a wire. This is how a venue
//      hands its book to a recovery process.
//
// The cost, which must be volunteered: every dereference becomes pool[index], so the code
// is slightly noisier, and a stale index is a silent aliasing bug where a stale pointer
// would at least be likely to fault. That is why released nodes are scrubbed below.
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

enum class Status : std::uint8_t {
    Ok = 0,
    ZeroQuantity,
    DuplicateOrderId,
    UnknownOrderId,
    NotOrderOwner,
    PoolExhausted,        // NEW: no free node. Replaces step 3's BookFull.
    PriceOutOfBand,
    PriceNotTickAligned,  // NEW: the price is not a multiple of the tick size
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
    }
    return "??";
}

enum class CancelReason : std::uint8_t { UserRequest = 0, EngineCapacity };

[[nodiscard]] constexpr const char* to_string(CancelReason r) noexcept {
    switch (r) {
        case CancelReason::UserRequest: return "UserRequest";
        case CancelReason::EngineCapacity: return "EngineCapacity";
    }
    return "??";
}

struct NewOrder {
    OrderId id = kInvalidOrderId;
    ClientId client = kInvalidClientId;
    Side side = Side::Buy;
    Price limit_price = 0;
    Quantity quantity = 0;
    Timestamp ts = 0;
};

// =============================================================================
// SECTION 2: events and the sink (reproduced from step 3, unchanged).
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
    Quantity quantity = 0;
    Quantity resting_quantity = 0;
    Status status = Status::Ok;
    CancelReason reason = CancelReason::UserRequest;
    bool resting_fully_filled = false;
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

    void clear() { events.clear(); }

    std::vector<Event> events;
};

// =============================================================================
// SECTION 3: TickRange - price to array index, by arithmetic.
//
// The mapping is index = (price - base) / tick_size, with two refusals:
//
//   OUT OF BAND        - the price is outside [base, base + (count-1)*tick]. Rejected,
//                        never clamped: clamping silently moves a participant's order to
//                        a price they never named and then fills them at it.
//   NOT TICK ALIGNED   - the price is not on the grid. Rejected rather than rounded, for
//                        the same reason. Real venues enforce a tick size; an order at a
//                        sub-tick price is a malformed order.
//
// This class is why the flat array is legal. A bounded, aligned price space is exactly
// what makes "index = arithmetic" possible, and it is the thing you must be willing to
// impose in order to buy the performance.
// =============================================================================
class TickRange {
public:
    // No default constructor on purpose: a tick range with a zero tick size or zero ticks
    // is not a degraded object, it is a nonsense object, and allowing it to exist means
    // every user has to check. Construction validates and there is no way to skip it.
    TickRange(Price base_price, Price tick_size, std::uint32_t tick_count)
        : base_(base_price), tick_(tick_size), count_(tick_count) {
        // Interview-scale choice, stated as such: this throws, because it is a
        // CONFIGURATION error detected at startup, not a per-command outcome. Nothing on
        // the hot path can reach it. In production it would be a factory returning an
        // expected-style result so that the venue cannot be started with a bad config at
        // all, but the important property - no exception can escape from a command - is
        // already true here.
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

    // The inverse. No validation: the caller holds an index that came from this range, so
    // a bad one is a programming error rather than a bad message, and the audit is where
    // that class of error is caught.
    [[nodiscard]] Price to_price(TickIndex index) const noexcept {
        return base_ + static_cast<Price>(index) * tick_;
    }

private:
    Price base_;
    Price tick_;
    std::uint32_t count_;
};

// =============================================================================
// SECTION 4: LevelBitmap - a two-level occupancy summary.
//
// THE PROBLEM IT SOLVES: with a flat array of 65536 levels, "what is the best occupied
// level" cannot be answered by scanning the array - that is 65536 loads for one question
// asked on every single order.
//
// THE STRUCTURE: one bit per tick in level 0 (1024 words for 65536 ticks), and one bit per
// level-0 WORD in level 1 (16 words). Finding the next occupied tick above i is then:
// mask off the bits below i in i's own word and scan forward; if that word is empty, ask
// level 1 for the next non-empty word, which is itself a masked word scan. Two or three
// dependent loads and a couple of count-trailing-zeros instructions.
//
// ALTERNATIVES CONSIDERED:
//   A single flat bitmap with no summary - 1024 words to scan in the worst case, which is
//     16 KB of loads to find one bit. Better than 65536 levels, still not good.
//   A tree of counts (a Fenwick tree) - answers rank and select queries too, which nothing
//     here needs, at the cost of O(log n) dependent loads instead of 2.
//   Three levels - pushes the no-scan capacity to 16.7 million ticks. Mechanical to add
//     and unnecessary for one instrument, so two levels it is, with the top level scanned
//     linearly over at most a few words.
//
// __builtin_ctzll / __builtin_clzll are GCC and Clang builtins that compile to a single
// instruction (TZCNT / LZCNT). std::countr_zero from <bit> is the portable C++20
// equivalent and would be the production choice; the builtins are used here so the file
// has exactly one header dependency less and so the mapping to the instruction is obvious.
// =============================================================================
class LevelBitmap {
public:
    explicit LevelBitmap(std::uint32_t bit_count)
        : bit_count_(bit_count), l0_((bit_count + 63) / 64, 0), l1_(((bit_count + 63) / 64 + 63) / 64, 0) {}

    void set(TickIndex i) noexcept {
        l0_[i / 64] |= (1ull << (i % 64));
        const std::uint32_t w = i / 64;
        l1_[w / 64] |= (1ull << (w % 64));
    }

    void clear(TickIndex i) noexcept {
        const std::uint32_t w = i / 64;
        l0_[w] &= ~(1ull << (i % 64));
        // The summary bit is only cleared when the whole word became empty. Forgetting
        // this is a silent bug: the summary would say "something here" forever, and every
        // search would visit an empty word - correct answers, slowly, degrading over time
        // in a way no test notices unless it inspects the bitmap. This is why the audit
        // below re-derives the summary from level 0.
        if (l0_[w] == 0) {
            l1_[w / 64] &= ~(1ull << (w % 64));
        }
    }

    [[nodiscard]] bool test(TickIndex i) const noexcept {
        return (l0_[i / 64] & (1ull << (i % 64))) != 0;
    }

    // The lowest set bit at or above `from`, or kNoTick.
    [[nodiscard]] TickIndex lowest_at_or_above(TickIndex from) const noexcept {
        if (from >= bit_count_) {
            return kNoTick;
        }
        std::uint32_t w = from / 64;
        // Mask off the bits BELOW `from` in its own word, then scan.
        std::uint64_t word = l0_[w] & (~0ull << (from % 64));
        if (word != 0) {
            return static_cast<TickIndex>(w * 64 + static_cast<std::uint32_t>(__builtin_ctzll(word)));
        }
        // Use level 1 to skip empty words wholesale.
        ++w;
        while (w < l0_.size()) {
            const std::uint32_t sw = w / 64;
            std::uint64_t summary = l1_[sw] & (~0ull << (w % 64));
            if (summary != 0) {
                const std::uint32_t next_word =
                    sw * 64 + static_cast<std::uint32_t>(__builtin_ctzll(summary));
                const std::uint64_t target = l0_[next_word];
                if (target != 0) {
                    return static_cast<TickIndex>(next_word * 64 +
                                                  static_cast<std::uint32_t>(__builtin_ctzll(target)));
                }
            }
            // Advance to the first word of the next summary word.
            w = (sw + 1) * 64;
        }
        return kNoTick;
    }

    // The highest set bit at or below `from`, or kNoTick. The mirror image, and it is
    // written out separately rather than being expressed in terms of the other one,
    // because "reverse the bits and reuse" is clever, slower, and much harder to read at
    // 3am. Both directions are needed because the best BID is the highest occupied tick
    // and the best ASK is the lowest.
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
                    return static_cast<TickIndex>(prev_word * 64 + 63 -
                                                  static_cast<std::uint32_t>(__builtin_clzll(target)));
                }
            }
            if (sw == 0) {
                break;
            }
            w = sw * 64;  // continue with the last word of the previous summary word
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

    // Re-derive the summary from level 0 and compare. Every denormalised value needs one
    // of these, or it drifts and nothing notices.
    [[nodiscard]] bool audit() const {
        for (std::size_t w = 0; w < l0_.size(); ++w) {
            const bool summary_bit = (l1_[w / 64] & (1ull << (w % 64))) != 0;
            if (summary_bit != (l0_[w] != 0)) {
                return false;
            }
        }
        // Bits beyond bit_count_ must never be set, or a search could return a tick that
        // does not exist and the caller would index the level array out of range.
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
// SECTION 5: the order node and the NodePool.
//
// An intrusive node: the list links live INSIDE the order record rather than in separate
// list nodes that point at it. Consequences, all of them the point of the exercise:
//   - linking and unlinking allocate NOTHING
//   - the order and its links are in the same cache line, so following the queue touches
//     one line per order instead of two
//   - an order can be unlinked in O(1) given only its index, with no search, because it
//     knows its own neighbours. That is what makes cancel O(1) once the id index finds
//     the node.
//
// THE POOL: one contiguous vector of nodes, allocated once at startup, plus a FREE LIST
// threaded through the `next` field of the unused nodes. The free list costs zero extra
// memory - it reuses a field that is meaningless while the node is free - and both
// allocate and release are a handful of instructions with no branching beyond the
// empty check.
//
// ALTERNATIVES CONSIDERED:
//   new/delete per order - the thing this whole step exists to remove.
//   A std::vector<Order> with an index map and swap-and-pop compaction - no allocation
//     after reserve, but compaction MOVES an order, which invalidates any index anyone
//     else holds, and the whole design depends on indices being stable while an order
//     lives. Rejected on that alone.
//   A bump allocator with no reuse - trivially fast and leaks a slot per cancelled order,
//     so a session of cancels exhausts it. Unusable for a venue where most orders are
//     cancelled.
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
        // Thread the free list through every node, front to back, so that a fresh pool
        // hands out index 0, 1, 2, ... which makes tests and dumps readable. Building it
        // backwards would be equally correct and much harder to debug.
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

    // Returns kNullNode when exhausted. Not an exception and not an abort: a full book is
    // an ordinary market condition that the caller must turn into a participant-visible
    // outcome, so it has to be a value.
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
        // SCRUB before returning to the free list. This is not hygiene theatre: it is the
        // mitigation for the one real disadvantage of indices over pointers. A stale index
        // into a recycled node would otherwise read a DIFFERENT LIVE ORDER's fields and
        // look plausible; with the node scrubbed and `live` false, the audit and the
        // lookups can detect the mistake.
        node = OrderNode{};
        node.live = false;
        node.next = free_head_;
        free_head_ = index;
        ++free_count_;
    }

    [[nodiscard]] NodeIndex free_head() const noexcept { return free_head_; }

    // The free list must contain exactly free_count_ distinct indices, all of dead nodes,
    // and must not contain a cycle. A corrupted free list is the worst failure mode in the
    // whole design - it hands the same node to two orders - so it gets its own check.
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
// SECTION 6: OrderIndex - order id to node index, open addressed, no allocation.
//
// THE PROBLEM: cancel arrives with an order id and must find the node in O(1) without
// touching the book.
//
// WHY NOT std::unordered_map: it allocates a node per insertion (the thing this step
// exists to remove), it chains through pointers so a lookup is a pointer chase, and its
// iteration order depends on the allocator - which matters because determinism is a
// requirement, and "the container decides the order" is exactly how non-determinism leaks
// into a venue.
//
// THE STRUCTURE: a power-of-two array of slots, linear probing, and BACKWARD-SHIFT
// DELETION. Linear probing is chosen over quadratic or double hashing because a probe walk
// is sequential memory, which is the one access pattern hardware is best at, and the load
// factor is kept low enough that walks are short.
//
// DELETION - the part everybody gets wrong. You cannot simply empty a slot in an open
// addressed table: a later key that probed PAST that slot becomes unreachable. Two fixes:
//
//   TOMBSTONES: mark the slot deleted-but-occupied. Simple, and the table degrades as
//     tombstones accumulate until it must be rehashed - and on a venue where every order
//     is eventually cancelled, tombstones accumulate at the full order rate. Rehashing on
//     the hot path is exactly the unbounded pause we are removing.
//   BACKWARD-SHIFT (used here): after emptying a slot, walk forward and move any entry
//     that can legally live in the hole. No tombstones ever, so the table never degrades
//     and never needs a rehash. The cost is a slightly longer erase.
//
// The hash: an id multiplied by a 64-bit odd constant, taking the HIGH bits. Order ids
// are usually sequential, and sequential integers into a modulo-power-of-two bucket are
// perfectly distributed, which sounds ideal and means that a burst of ids that differ by
// the table size all collide. The multiply-shift spreads them. It is also branch-free and
// one instruction on any modern core.
// =============================================================================
class OrderIndex {
public:
    explicit OrderIndex(std::uint32_t min_capacity) {
        // Two slots per expected entry: a load factor of 0.5 keeps the expected probe
        // length near 1.5 and the worst case bounded in practice. Memory is cheap here;
        // a long probe walk on the cancel path is not.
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
        // Fibonacci-style multiplicative hashing: multiply by 2^64/phi and take the top
        // bits, which mixes even for sequential ids.
        const std::uint64_t mixed = id * 11400714819323198485ull;
        return static_cast<std::uint32_t>(mixed >> 32) & mask_;
    }

    // false when the table is full (which cannot happen while the pool is the binding
    // constraint, since the table is sized for twice the pool) or the id is already there.
    [[nodiscard]] bool insert(OrderId id, NodeIndex node) noexcept {
        if (size_ * 2 >= slots_.size()) {
            return false;
        }
        std::uint32_t i = bucket_of(id);
        while (slots_[i].occupied) {
            if (slots_[i].id == id) {
                return false;  // duplicate: the caller must have checked, so this is a bug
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
        // Terminates because the table is never full: an empty slot always exists, and an
        // empty slot means "not present" precisely BECAUSE backward-shift deletion leaves
        // no holes in any probe chain.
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

    // Every entry must be findable from its home bucket by a probe walk that never crosses
    // an empty slot. If backward-shift deletion is wrong, this is what catches it, and it
    // catches it deterministically rather than as a mysterious "cancel says unknown order"
    // once every few million commands.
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

    // Distance from `from` to `to` going forward with wraparound. The whole correctness of
    // backward-shift deletion is expressed in terms of this.
    [[nodiscard]] std::uint32_t distance(std::uint32_t from, std::uint32_t to) const noexcept {
        return (to - from) & mask_;
    }

    void erase_at(std::uint32_t hole) noexcept {
        slots_[hole].occupied = false;
        --size_;
        std::uint32_t i = (hole + 1) & mask_;
        while (slots_[i].occupied) {
            const std::uint32_t home = bucket_of(slots_[i].id);
            // Move the entry back into the hole only if the hole is on its probe path,
            // that is, if the hole is closer to its home bucket than its current position.
            // Moving anything else would make it unreachable from ITS home bucket - which
            // is the exact bug this whole function exists to avoid.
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
// SECTION 7: the flat book side.
//
// A Level is 24 bytes: head index, tail index, total quantity, order count. Storing HEAD
// AND TAIL is what makes both ends O(1) - the head is where fills happen and the tail is
// where new orders join, and a singly linked list with only a head would make every
// insertion an O(n) walk to the end, which is to say it would make joining a busy level
// slower the busier it gets.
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

    // Link a node at the TAIL of its level: newest gets worst priority, exactly as in
    // step 1, now in O(1) with no allocation and no memmove.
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
        // THE CACHED BEST TICK, maintained incrementally on the cheap side: a new level can
        // only IMPROVE the best price, and comparing two integers is cheaper than asking
        // the bitmap. The expensive direction (a level disappearing) is handled in
        // unlink_node, and both are re-derived by the audit.
        if (best_tick_ == kNoTick || is_better_tick(tick, best_tick_)) {
            best_tick_ = tick;
        }
    }

    // Fill from the head of the best level. Same contract as step 3's fill_best so that
    // the engine loop above it barely changes - which is the point: the DATA STRUCTURE
    // changed, the SEMANTICS did not.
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

    // O(1) removal from anywhere in the queue: the node knows its neighbours, so there is
    // no search and no shifting. This is the payoff of the intrusive list, and it is what
    // turns cancel from step 3's whole-book scan into a hash lookup plus a few pointer
    // updates.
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
            // The level died. Clear the occupancy bit FIRST, then repair the cached best
            // tick from the bitmap - in that order, or the search would find the level it
            // is trying to skip.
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

    // Re-derive EVERYTHING denormalised - the level totals and counts, the side
    // aggregates, the occupancy bitmap, the cached best tick, and the list structure
    // itself in both directions - and compare. There are five denormalised values here and
    // any one of them can drift; the whole reason this structure is affordable is that
    // every question has a precomputed answer, and the price of that is a checker.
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
                return false;  // the bitmap and the array disagree about this level
            }
            if (level.empty()) {
                // A dead level must be fully zeroed, or a later resurrection inherits
                // stale totals.
                if (level.tail != kNullNode || level.total_quantity != 0 ||
                    level.order_count != 0) {
                    return false;
                }
                continue;
            }
            // Walk the list forward, checking the links, the ownership, and the totals.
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
                    return false;  // the node disagrees about where it lives
                }
                if (node.prev != previous) {
                    return false;  // the backward links must mirror the forward ones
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
                return false;  // the tail pointer does not match where the walk ended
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
        // The cached best tick must equal what a fresh search would find.
        return best_tick_ == search_best_tick();
    }

private:
    [[nodiscard]] bool is_better_tick(TickIndex a, TickIndex b) const noexcept {
        // A higher tick is a higher price. For a BID a higher price is better; for an ASK a
        // lower price is better. Expressed in terms of better_price so there is exactly one
        // definition of "better" in the whole file.
        return better_price(side_, range_.to_price(a), range_.to_price(b));
    }

    [[nodiscard]] TickIndex search_best_tick() const noexcept {
        // The bitmap answers this in a couple of word scans. The direction is the ONLY
        // asymmetry between the two sides in this class.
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
// SECTION 8: the engine. IDENTICAL SEMANTICS to step 3, new structures underneath.
// =============================================================================
class MatchingEngine {
public:
    MatchingEngine(const TickRange& range, std::uint32_t order_capacity, EventSink& sink)
        : range_(range), pool_(order_capacity), index_(order_capacity),
          bids_(Side::Buy, range, pool_), asks_(Side::Sell, range, pool_), sink_(sink) {}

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

    [[nodiscard]] bool best_bid(Price& out) const noexcept { return bids_.best_price(out); }
    [[nodiscard]] bool best_ask(Price& out) const noexcept { return asks_.best_price(out); }

    [[nodiscard]] Status on_new_order(const NewOrder& cmd) {
        TickIndex limit_tick = kNoTick;
        const Status validation = validate(cmd, limit_tick);
        if (!ok(validation)) {
            emit_rejected(cmd, validation);
            return validation;
        }

        Quantity remaining = cmd.quantity;
        Quantity filled = 0;
        FlatBookSide& other = side_mut(opposite(cmd.side));

        // PHASE 1: the sweep. Structurally identical to step 3 - the three termination
        // conditions are the same three - but every operation inside is now arithmetic on
        // pre-allocated memory.
        Price best_other_price = 0;
        Price level_price = 0;
        bool level_open = false;
        while (remaining > 0 && other.best_price(best_other_price) &&
               crosses(cmd.side, cmd.limit_price, best_other_price)) {
            if (level_open && best_other_price != level_price) {
                emit_level_update(opposite(cmd.side), level_price);
            }
            level_price = best_other_price;
            level_open = true;

            const FlatBookSide::BestFill fill = other.fill_best(remaining);
            // No iterator to invalidate any more: `fill_best` may have released the node
            // and killed the level, and the loop holds nothing but values. The step 3 trap
            // has been designed out of existence rather than merely avoided, which is the
            // better kind of fix. Note that the node index of a released node is now
            // available for reuse by the very next order, which is why the pool scrubs it.
            if (fill.resting_fully_filled) {
                const bool erased = index_.erase(fill.resting_id);
                // The id index and the book must agree. If a filled order were left in the
                // index, a later cancel would find a node that belongs to somebody else -
                // the exact aliasing bug that indices make possible and scrubbing plus this
                // check make detectable.
                if (!erased) {
                    std::printf("FATAL: filled order missing from index\n");
                    std::abort();
                }
            }
            remaining -= fill.filled;
            filled += fill.filled;
            emit_trade(cmd, fill.price, fill.resting_id, fill.resting_client, fill.filled,
                       fill.resting_fully_filled);
            if (fill.filled == 0) {
                break;  // unreachable while the invariants hold; a stall beats a spin
            }
        }
        if (level_open) {
            emit_level_update(opposite(cmd.side), level_price);
        }

        // PHASE 2: rest the remainder, or refuse it because the pool is exhausted.
        Quantity rested = 0;
        if (remaining > 0) {
            const NodeIndex node = pool_.allocate();
            if (node == kNullNode) {
                emit_canceled(cmd.id, cmd.client, cmd.side, cmd.limit_price, remaining,
                              CancelReason::EngineCapacity);
            } else {
                OrderNode& n = pool_[node];
                n.id = cmd.id;
                n.client = cmd.client;
                n.remaining = remaining;
                n.entry_ts = cmd.ts;
                if (!index_.insert(cmd.id, node)) {
                    std::printf("FATAL: order index insert failed\n");
                    std::abort();
                }
                side_mut(cmd.side).rest(limit_tick, node);
                rested = remaining;
                emit_level_update(cmd.side, cmd.limit_price);
            }
        }

        emit_accepted(cmd, filled, rested);
        return Status::Ok;
    }

    // CANCEL, now O(1) and independent of book depth: one hash lookup, one ownership
    // check, one unlink, one release, one index erase. Step 3 scanned the whole book for
    // this; step 1 scanned one queue. The semantics are unchanged, including the answer to
    // the race.
    [[nodiscard]] Status on_cancel(OrderId id, ClientId client) {
        const NodeIndex node = index_.find(id);
        if (node == kNullNode) {
            // Still cannot distinguish "filled a moment ago" from "never existed", and
            // still deliberately does not try: remembering dead orders forever is unbounded
            // state. What makes it safe is that the fill was published BEFORE this cancel
            // was processed, so the client's stream already contains the explanation.
            emit_simple_reject(id, client, Status::UnknownOrderId);
            return Status::UnknownOrderId;
        }
        const OrderNode& n = pool_[node];
        if (n.client != client) {
            // Authorisation before mutation. Nothing has changed at this point.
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
        // The pool, the index and the two sides must all agree about how many live orders
        // there are. Three independent counts of the same thing: if any pair disagrees,
        // something leaked.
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
        const Status tick_status = range_.to_index(cmd.limit_price, tick);
        if (!ok(tick_status)) {
            return tick_status;  // out of band or off the tick grid: refused, never moved
        }
        // Duplicate detection is now a hash lookup instead of step 3's whole-book scan.
        if (index_.find(cmd.id) != kNullNode) {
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
};

// =============================================================================
// SECTION 9: the step 3 reference model, kept as an ORACLE.
//
// std::map of levels, std::vector of orders per level: the structure from step 3, reduced
// to the minimum needed to produce a comparable trade stream. It allocates, it chases
// pointers, and it does not care, because it never runs in production - its only job is to
// be OBVIOUSLY CORRECT and to disagree loudly when the fast engine is wrong.
//
// This is differential testing, and it is how you honestly claim a rewrite preserved
// behaviour. "The unit tests still pass" only says the rewrite did not break the cases
// somebody thought of; an oracle plus a random session explores cases nobody thought of.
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
    Model(Price min_price, Price max_price, std::size_t max_orders)
        : min_price_(min_price), max_price_(max_price), max_orders_(max_orders) {}

    [[nodiscard]] bool new_order(const NewOrder& cmd, std::vector<TradeRecord>& out) {
        if (cmd.quantity == 0 || cmd.id == kInvalidOrderId || cmd.client == kInvalidClientId) {
            return false;
        }
        if (cmd.limit_price < min_price_ || cmd.limit_price > max_price_) {
            return false;
        }
        if (live_.count(cmd.id) != 0) {
            return false;
        }

        std::map<Price, std::vector<Order>>& other =
            cmd.side == Side::Buy ? asks_ : bids_;
        Quantity remaining = cmd.quantity;
        while (remaining > 0 && !other.empty()) {
            // Best price: lowest ask, highest bid. Written with explicit iterators so the
            // model's ordering is visible rather than hidden in a comparator.
            const auto it = (cmd.side == Side::Buy) ? other.begin() : std::prev(other.end());
            const Price price = it->first;
            if (!crosses(cmd.side, cmd.limit_price, price)) {
                break;
            }
            std::vector<Order>& queue = it->second;
            Order& head = queue.front();
            const Quantity fill = head.remaining <= remaining ? head.remaining : remaining;
            head.remaining -= fill;
            remaining -= fill;
            TradeRecord record;
            record.aggressor = cmd.id;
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
        if (remaining > 0 && live_.size() < max_orders_) {
            std::map<Price, std::vector<Order>>& own = cmd.side == Side::Buy ? bids_ : asks_;
            own[cmd.limit_price].push_back(Order{cmd.id, cmd.client, remaining});
            live_[cmd.id] = cmd.client;
        }
        return true;
    }

    [[nodiscard]] bool cancel(OrderId id, ClientId client) {
        const auto it = live_.find(id);
        if (it == live_.end() || it->second != client) {
            return false;
        }
        for (std::map<Price, std::vector<Order>>* book : {&bids_, &asks_}) {
            for (auto level = book->begin(); level != book->end(); ++level) {
                std::vector<Order>& queue = level->second;
                for (std::size_t i = 0; i < queue.size(); ++i) {
                    if (queue[i].id == id) {
                        queue.erase(queue.begin() + static_cast<std::ptrdiff_t>(i));
                        if (queue.empty()) {
                            book->erase(level);
                        }
                        live_.erase(id);
                        return true;
                    }
                }
            }
        }
        return false;
    }

    [[nodiscard]] std::size_t live_count() const noexcept { return live_.size(); }

private:
    Price min_price_;
    Price max_price_;
    std::size_t max_orders_;
    std::map<Price, std::vector<Order>> bids_;
    std::map<Price, std::vector<Order>> asks_;
    std::map<OrderId, ClientId> live_;
};

}  // namespace oracle

// =============================================================================
// SECTION 10: tests.
// =============================================================================
namespace {

constexpr Price kBase = 10000;
constexpr Price kTick = 5;
constexpr std::uint32_t kTicks = 200;  // 10000 .. 10995

TickRange test_range() { return TickRange(kBase, kTick, kTicks); }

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

[[nodiscard]] std::string ladder(const MatchingEngine& engine, Side s) {
    std::string out;
    const std::uint32_t count = engine.range().tick_count();
    // Walk from best to worst, which means opposite directions for the two sides.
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

    // Round trip both ways for every tick: the two conversions must be exact inverses, or
    // an order rests at one price and is reported at another.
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
    // Off the grid: 10002 sits between two ticks. REJECTED rather than rounded, because
    // rounding would fill a participant at a price they never named.
    CHECK(range.to_index(10002, tick) == Status::PriceNotTickAligned);
    CHECK(range.to_index(10001, tick) == Status::PriceNotTickAligned);
    // Band check comes FIRST: an out-of-band AND off-grid price reports out of band, every
    // time. A stable answer is something a client can code against.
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
    CHECK(a == 0 && b == 1 && c == 2 && d == 3);  // readable order, by construction
    CHECK(pool.free_count() == 0);
    CHECK(pool.exhausted());
    CHECK(pool.audit());

    // Exhaustion returns a sentinel rather than throwing or aborting: a full book is an
    // ordinary market condition the caller must turn into a participant-visible outcome.
    CHECK(pool.allocate() == kNullNode);
    CHECK(pool.live_count() == 4);

    pool[b].id = 42;
    pool[b].remaining = 99;
    pool.release(b);
    CHECK(pool.free_count() == 1);
    CHECK(pool.audit());
    // SCRUBBED: the recycled node must not carry the previous order's fields, or a stale
    // index would read plausible-looking data belonging to somebody else.
    CHECK(pool[b].id == kInvalidOrderId);
    CHECK(pool[b].remaining == 0);
    CHECK(!pool[b].live);

    const NodeIndex reused = pool.allocate();
    CHECK(reused == b);  // last released is first reused: a LIFO free list
    CHECK(pool[reused].live);
    CHECK(pool[reused].id == kInvalidOrderId);
    CHECK(pool.audit());

    // Release everything in a scrambled order and check the list survives it.
    pool.release(a);
    pool.release(d);
    pool.release(reused);
    pool.release(c);
    CHECK(pool.free_count() == 4);
    CHECK(pool.live_count() == 0);
    CHECK(pool.audit());
    // And that all four come back.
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

    // Force a collision chain deliberately: find several ids that hash to the same bucket.
    // Testing a hash map with well-spread keys tests nothing, because the interesting code
    // - the probe walk and the backward shift - never runs.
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

    // Erase the entry at the HEAD of the chain. With a naive "just empty the slot" this is
    // where the other three become unreachable, because their probe walk now stops at the
    // hole. Backward-shift deletion moves them up instead.
    CHECK(index.erase(colliding[0]));
    CHECK(index.size() == 3);
    CHECK(index.audit());
    CHECK(index.find(colliding[0]) == kNullNode);
    CHECK(index.find(colliding[1]) == 1);
    CHECK(index.find(colliding[2]) == 2);
    CHECK(index.find(colliding[3]) == 3);

    // Erase from the MIDDLE of what is left, then re-insert, then erase the rest.
    CHECK(index.erase(colliding[2]));
    CHECK(index.find(colliding[1]) == 1);
    CHECK(index.find(colliding[3]) == 3);
    CHECK(index.audit());
    CHECK(index.insert(colliding[2], 22));
    CHECK(index.find(colliding[2]) == 22);
    CHECK(index.audit());

    CHECK(!index.erase(999999));      // absent
    CHECK(!index.insert(colliding[1], 7));  // duplicate

    // A churn loop: insert and erase far more than the table holds, auditing throughout.
    // Tombstones would make this degrade; backward shift keeps it steady, and the audit
    // proves reachability after every single operation.
    int audit_failures = 0;
    for (OrderId id = 100; id < 4000; ++id) {
        if (!index.insert(id, static_cast<NodeIndex>(id % 50))) {
            // Table is at its load limit; drain some.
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
    bitmap.set(63);   // last bit of word 0
    bitmap.set(64);   // first bit of word 1
    bitmap.set(130);  // word 2
    bitmap.set(199);  // the very last tick
    CHECK(bitmap.any());
    CHECK(bitmap.test(0) && bitmap.test(63) && bitmap.test(64) && bitmap.test(130));
    CHECK(!bitmap.test(1) && !bitmap.test(62) && !bitmap.test(65));
    CHECK(bitmap.audit());

    // Forward navigation, including the "at or above" boundary: asking at a set bit must
    // return that bit, not the next one. An off-by-one here silently skips the best level.
    CHECK(bitmap.lowest_at_or_above(0) == 0);
    CHECK(bitmap.lowest_at_or_above(1) == 63);
    CHECK(bitmap.lowest_at_or_above(63) == 63);
    CHECK(bitmap.lowest_at_or_above(64) == 64);
    CHECK(bitmap.lowest_at_or_above(65) == 130);
    CHECK(bitmap.lowest_at_or_above(131) == 199);
    CHECK(bitmap.lowest_at_or_above(199) == 199);
    CHECK(bitmap.lowest_at_or_above(kTicks) == kNoTick);

    // Backward navigation, the mirror image.
    CHECK(bitmap.highest_at_or_below(kTicks - 1) == 199);
    CHECK(bitmap.highest_at_or_below(198) == 130);
    CHECK(bitmap.highest_at_or_below(130) == 130);
    CHECK(bitmap.highest_at_or_below(129) == 64);
    CHECK(bitmap.highest_at_or_below(64) == 64);
    CHECK(bitmap.highest_at_or_below(63) == 63);
    CHECK(bitmap.highest_at_or_below(62) == 0);
    CHECK(bitmap.highest_at_or_below(0) == 0);

    // Clearing must maintain the SUMMARY, and only when a whole word empties.
    bitmap.clear(63);
    CHECK(bitmap.lowest_at_or_above(1) == 64);
    CHECK(bitmap.highest_at_or_below(63) == 0);
    CHECK(bitmap.audit());
    bitmap.clear(0);
    CHECK(bitmap.lowest_at_or_above(0) == 64);  // word 0 is now entirely empty
    CHECK(bitmap.audit());
    bitmap.clear(64);
    bitmap.clear(130);
    bitmap.clear(199);
    CHECK(!bitmap.any());
    CHECK(bitmap.lowest_at_or_above(0) == kNoTick);
    CHECK(bitmap.highest_at_or_below(kTicks - 1) == kNoTick);
    CHECK(bitmap.audit());

    // Exhaustive: set every bit, then walk the whole range in both directions.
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
    // Only one bit left, at the far end: the searches must cross every empty word.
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
        CHECK(ok(engine.on_new_order(order(id, 100, Side::Buy, 10000, 10 * id, 1000 + static_cast<Timestamp>(id)))));
    }
    CHECK(queue_at(engine, Side::Buy, 10000) == "1(10) 2(20) 3(30) 4(40) 5(50)");
    CHECK(engine.audit());

    // Cancel from the MIDDLE: O(1) unlink, and the survivors keep their exact order. The
    // swap-and-pop trap from step 1 is now structurally impossible - an intrusive list has
    // nothing to swap.
    CHECK(ok(engine.on_cancel(3, 100)));
    CHECK(queue_at(engine, Side::Buy, 10000) == "1(10) 2(20) 4(40) 5(50)");
    CHECK(engine.audit());
    CHECK(ok(engine.on_cancel(1, 100)));  // the HEAD
    CHECK(queue_at(engine, Side::Buy, 10000) == "2(20) 4(40) 5(50)");
    CHECK(engine.audit());
    CHECK(ok(engine.on_cancel(5, 100)));  // the TAIL
    CHECK(queue_at(engine, Side::Buy, 10000) == "2(20) 4(40)");
    CHECK(engine.audit());

    // A NEW order after all that churn joins at the tail, on a RECYCLED node. This is the
    // test that catches a pool that hands back a node still linked into a list: the new
    // order would appear in the middle of the queue and jump the priority of everyone
    // behind it.
    CHECK(ok(engine.on_new_order(order(6, 100, Side::Buy, 10000, 60, 2000))));
    CHECK(queue_at(engine, Side::Buy, 10000) == "2(20) 4(40) 6(60)");
    CHECK(engine.audit());

    // Empty the level entirely, then bring it back to life. A resurrected level must not
    // inherit any of the dead one's totals.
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

    CHECK(!engine.best_bid(price));  // an empty side has no best price at all
    CHECK(engine.side(Side::Buy).best_tick() == kNoTick);

    CHECK(ok(engine.on_new_order(order(1, 100, Side::Buy, 10050, 10, 1000))));
    CHECK(engine.best_bid(price) && price == 10050);
    // A WORSE price does not change the best: the cheap incremental update is a comparison.
    CHECK(ok(engine.on_new_order(order(2, 100, Side::Buy, 10000, 10, 1001))));
    CHECK(engine.best_bid(price) && price == 10050);
    // A BETTER price does.
    CHECK(ok(engine.on_new_order(order(3, 100, Side::Buy, 10100, 10, 1002))));
    CHECK(engine.best_bid(price) && price == 10100);
    CHECK(ladder(engine, Side::Buy) == "10100:10(1) 10050:10(1) 10000:10(1)");
    CHECK(engine.audit());

    // Removing the best level forces the EXPENSIVE direction: the cache is invalid and must
    // be recomputed from the bitmap. Getting the ORDER wrong here (repair before clearing
    // the occupancy bit) would find the dying level again and the book would quote a price
    // with nothing behind it.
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

    // The ask side searches in the opposite direction, which is the one asymmetry in the
    // whole class, so it gets its own case.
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
    harness::section("the same sweep behaviour as step 3, on the new structures");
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
    // The three consumed nodes went back to the pool, and the index no longer knows the
    // two dead orders.
    CHECK(engine.pool().live_count() == 1);
    CHECK(engine.index().size() == 1);
    CHECK(engine.audit());

    // Remainder rests at its own limit; the book ends uncrossed.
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
    // The order never entered the index either: a rejected order must leave no trace, or a
    // later cancel would find a phantom.
    CHECK(engine.index().find(3) == kNullNode);
    CHECK(engine.index().size() == 2);
    CHECK(engine.audit());

    // A fill frees a node, and the next remainder can use it.
    sink.clear();
    CHECK(ok(engine.on_new_order(order(4, 200, Side::Sell, 10005, 30, 1003))));
    CHECK(sink.count(EventKind::Trade) == 1);  // takes the 10005 bid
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
    // This refusal is not bureaucracy: it is the CONTRACT that makes the flat array legal.
    // A representable price space is what buys the arithmetic indexing, and the price of
    // that bargain is that anything outside it must be refused rather than approximated.
}

void test_differential_against_the_step_three_oracle() {
    harness::section("differential test: the fast engine and the std::map oracle agree exactly");
    RecordingSink sink;
    const std::uint32_t capacity = 96;
    MatchingEngine engine(test_range(), capacity, sink);
    oracle::Model model(kBase, test_range().max_price(), capacity);

    std::uint64_t rng = 555444333;
    const auto next_rand = [&rng]() {
        rng = rng * 6364136223846793005ull + 1442695040888963407ull;
        return static_cast<std::uint32_t>(rng >> 33);
    };

    OrderId next_id = 1;
    int mismatches = 0;
    int audit_failures = 0;
    int compared_trades = 0;
    int cancel_mismatches = 0;
    int cancels_agreed = 0;
    std::vector<std::pair<OrderId, ClientId>> live;

    for (int step = 0; step < 8000; ++step) {
        if (next_rand() % 100 < 72) {
            const Side s = (next_rand() % 2) == 0 ? Side::Buy : Side::Sell;
            // A tick-aligned price in the middle of the band, so that both engines see
            // exactly the same legal command and neither can reject one the other accepts.
            const TickIndex tick = 40 + static_cast<TickIndex>(next_rand() % 40);
            const Price price = test_range().to_price(tick);
            const Quantity q = 1 + (next_rand() % 25);
            const ClientId client = 100 + static_cast<ClientId>(next_rand() % 4);
            const OrderId id = next_id++;
            const NewOrder cmd = order(id, client, s, price, q, 1000 + step);

            sink.clear();
            const Status st = engine.on_new_order(cmd);
            std::vector<oracle::TradeRecord> expected;
            const bool model_ok = model.new_order(cmd, expected);
            if (ok(st) != model_ok) {
                ++mismatches;
            }
            // Compare the TRADE STREAM element by element: same count, same counterparty,
            // same price, same quantity, same "did the resting order die". That is the
            // observable behaviour of a matching engine; if these agree over thousands of
            // commands the rewrite preserved semantics in a way no set of hand-written
            // cases could establish.
            if (sink.count(EventKind::Trade) != expected.size()) {
                ++mismatches;
            } else {
                for (std::size_t i = 0; i < expected.size(); ++i) {
                    const Event* actual = sink.nth(EventKind::Trade, i);
                    if (actual == nullptr || actual->counterparty_id != expected[i].resting ||
                        actual->price != expected[i].price ||
                        actual->quantity != expected[i].quantity ||
                        actual->resting_fully_filled != expected[i].resting_fully_filled) {
                        ++mismatches;
                    }
                    ++compared_trades;
                }
            }
            live.emplace_back(id, client);
        } else if (!live.empty()) {
            const std::size_t victim = next_rand() % live.size();
            const auto [id, client] = live[victim];
            sink.clear();
            const bool engine_ok = ok(engine.on_cancel(id, client));
            const bool model_ok = model.cancel(id, client);
            if (engine_ok != model_ok) {
                ++cancel_mismatches;
            } else if (engine_ok) {
                ++cancels_agreed;
            }
            live.erase(live.begin() + static_cast<std::ptrdiff_t>(victim));
        }
        if (!engine.audit()) {
            ++audit_failures;
        }
    }

    CHECK(mismatches == 0);
    CHECK(cancel_mismatches == 0);
    CHECK(audit_failures == 0);
    CHECK(engine.audit());
    // Proof the comparison was not vacuous: thousands of trades really were compared, and
    // both implementations really did end up holding the same number of live orders.
    CHECK(compared_trades > 2000);
    CHECK(cancels_agreed > 20);
    CHECK(engine.live_orders() == model.live_count());
    std::printf("        (8000 commands, %d trades compared, %d cancels agreed,\n",
                compared_trades, cancels_agreed);
    std::printf("         both books hold %zu live orders)\n", engine.live_orders());
}

}  // namespace

int main() {
    std::printf("=============================================================\n");
    std::printf(" STEP 4: the production data structures.\n");
    std::printf("   flat level array + two-level bitmap + cached best tick\n");
    std::printf("   intrusive FIFO per level + fixed node pool\n");
    std::printf("   order id -> node index, open addressed, backward-shift\n");
    std::printf(" Learning: turning searches into arithmetic, indices instead\n");
    std::printf(" of pointers, and proving a rewrite kept the semantics.\n");
    std::printf("=============================================================\n");

    test_tick_range_conversion_and_refusals();
    test_node_pool_free_list_and_reuse();
    test_order_index_probing_and_backward_shift_deletion();
    test_level_bitmap_navigation();
    test_intrusive_queue_keeps_fifo_order_through_churn();
    test_cached_best_tick_tracks_the_touch();
    test_sweep_semantics_are_unchanged_from_step_three();
    test_pool_exhaustion_is_reported_not_allocated_around();
    test_off_grid_and_out_of_band_orders_are_refused();
    test_differential_against_the_step_three_oracle();

    const int rc = harness::report("STEP 4");
    std::printf("\nWhat step 5 must add, and why this step cannot get there:\n");
    std::printf("  Every order in this file is implicitly good-til-canceled, and\n");
    std::printf("  every remainder rests. Real participants need to say 'fill what\n");
    std::printf("  you can and cancel the rest', or 'all of it or none of it', or\n");
    std::printf("  'change my order without losing my place in the queue'. Those are\n");
    std::printf("  not extra flags: fill-or-kill needs a read-only feasibility pass\n");
    std::printf("  BEFORE any mutation, which is a different code shape, and amend\n");
    std::printf("  needs a rule for when a change costs you your priority. Step 5.\n");
    return rc;
}
