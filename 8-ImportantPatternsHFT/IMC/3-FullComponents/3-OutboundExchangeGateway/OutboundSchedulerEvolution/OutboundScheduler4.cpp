// =============================================================================
// STEP 4 — FROM "CAN I SEND ONE COMMAND?" TO A REAL SCHEDULER WITH QUEUES
// =============================================================================
//
// Steps 1-3 answered "given ONE command, is it allowed to go out right
// now?" That's necessary but nowhere near sufficient: a real gateway has
// MANY commands piling up while parts of the rate budget are exhausted, and
// they must leave in an order consistent with PRIORITY (Cancel before
// NewOrder), not arrival order. This step adds:
//
//   1. FixedFifo<T,N> — a fixed-capacity, single-threaded FIFO with
//      push_front(). The push_front is not a cosmetic extra: when the
//      drain loop pops a command and finds the rate policy says "not
//      eligible yet," it must put that EXACT command back at the FRONT of
//      its own queue (not the back!) so that FIFO ordering within that
//      priority lane is preserved — otherwise commands could be silently
//      reordered relative to each other, which is a correctness bug for
//      anything order-dependent (e.g. two replaces on the same order).
//
//   2. BackpressurePolicy — what happens when a queue is nearly full is a
//      RISK decision, not a plumbing detail. Losing a Cancel silently is
//      much worse than losing a NewOrder: a dropped Cancel could leave you
//      holding a position you were trying to exit. So different command
//      kinds get different backpressure treatment (see decide() below).
//
//   3. OutboundScheduler — the actual object: one FixedFifo PER PRIORITY
//      LANE (an array indexed by Priority, not a single priority_queue/
//      heap). enqueue() places a command in its priority's lane, honoring
//      backpressure. drain() walks priority lanes from highest (index 0)
//      to lowest, and for each lane, keeps popping and sending as long as
//      the rate policy allows — the MOMENT one command in a lane is
//      throttled, draining STOPS ENTIRELY for that call (it does not skip
//      down to a lower priority), because letting a low-priority NewOrder
//      jump ahead of a throttled high-priority Cancel would invert the
//      whole point of having priorities.
//
// WHY AN ARRAY OF FIFOs INSTEAD OF ONE std::priority_queue
//   Priority has a small, FIXED number of values known at compile time
//   (Emergency/Cancel/Replace/NewOrder/Session). A heap gives you O(log n)
//   insertion/removal for an unbounded, dynamic set of priority levels —
//   machinery you don't need here, and it reorders elements *within* the
//   same priority (heaps are not stable), which would break FIFO fairness
//   between two Cancels. An array of 5 FixedFifos gives O(1) enqueue,
//   guaranteed intra-priority FIFO order, zero allocation, and the
//   priority-selection loop is a 5-iteration linear scan — in practice
//   faster than a heap for a fixed handful of buckets.
//
// WHAT'S STILL MISSING (motivates step 5)
//   Right now, if two Replaces get queued for the same order while
//   throttled, BOTH sit in the queue and BOTH eventually get sent — wasting
//   rate budget on a stale Replace whose effect the newer one will
//   immediately override anyway. Step 5 adds coalescing: keep only the
//   newest unsent command per order.
//
// COMPILE & RUN:
//   g++ -std=c++20 -Wall -Wextra -o step4 OutboundScheduler4.cpp && ./step4
// =============================================================================

#include <algorithm>
#include <array>
#include <chrono>
#include <cstdint>
#include <iostream>
#include <optional>

// ---- unchanged from step 3 (TokenBucket) -----------------------------------
using Clock     = std::chrono::steady_clock;
using TimePoint = Clock::time_point;
using Credits   = std::uint64_t;

class TokenBucket {
 public:
  TokenBucket() noexcept : TokenBucket(1, 1, TimePoint{}) {}
  TokenBucket(Credits capacity, Credits refill_per_second, TimePoint now) noexcept
      : capacity_(capacity), available_(capacity), refill_per_second_(refill_per_second), last_refill_(now) {}

  [[nodiscard]] bool tryAcquire(Credits cost, TimePoint now) noexcept {
    refill(now);
    if (available_ < cost) return false;
    available_ -= cost;
    return true;
  }

  [[nodiscard]] std::chrono::nanoseconds retryAfter(Credits cost, TimePoint now) const noexcept {
    Credits available = available_;
    const auto elapsed = std::chrono::duration_cast<std::chrono::nanoseconds>(now - last_refill_);
    const Credits projected = static_cast<Credits>(
        (elapsed.count() > 0) ? (static_cast<__int128>(elapsed.count()) * refill_per_second_) / 1'000'000'000LL : 0);
    available = std::min(capacity_, available + projected);
    if (available >= cost) return std::chrono::nanoseconds{0};
    const Credits deficit = cost - available;
    if (refill_per_second_ == 0) return std::chrono::nanoseconds::max();
    const auto nanos = (static_cast<__int128>(deficit) * 1'000'000'000LL) / refill_per_second_;
    return std::chrono::nanoseconds{static_cast<std::int64_t>(nanos)};
  }

  void refill(TimePoint now) noexcept {
    const auto elapsed = std::chrono::duration_cast<std::chrono::nanoseconds>(now - last_refill_);
    if (elapsed.count() <= 0) return;
    const Credits gained = static_cast<Credits>(
        (static_cast<__int128>(elapsed.count()) * refill_per_second_) / 1'000'000'000LL);
    if (gained > 0) { available_ = std::min(capacity_, available_ + gained); last_refill_ = now; }
  }

  [[nodiscard]] Credits available() const noexcept { return available_; }
  [[nodiscard]] Credits capacity() const noexcept { return capacity_; }

 private:
  Credits capacity_, available_, refill_per_second_;
  TimePoint last_refill_;
};

// ---- unchanged from step 3 (vocabulary + HierarchicalRatePolicy) ----------
using ClientOrderId = std::uint64_t;
using InstrumentId  = std::uint32_t;

enum class CommandKind : std::uint8_t { NewOrder, Cancel, Replace, MassCancel, Heartbeat };
enum class Priority : std::uint8_t { Emergency = 0, Cancel = 1, Replace = 2, NewOrder = 3, Session = 4, Count };
[[nodiscard]] constexpr std::size_t toIndex(Priority p) noexcept { return static_cast<std::size_t>(p); }
enum class RateClass : std::uint8_t { Session, Cancel, Replace, NewOrder, MassCancel, Count };
[[nodiscard]] constexpr std::size_t toIndex(RateClass c) noexcept { return static_cast<std::size_t>(c); }

struct OrderCommand {
  CommandKind kind{CommandKind::NewOrder};
  Priority priority{Priority::NewOrder};
  ClientOrderId client_order_id{0};
  InstrumentId instrument_id{0};
};

[[nodiscard]] inline RateClass classifyCommand(const OrderCommand& command) noexcept {
  switch (command.kind) {
    case CommandKind::NewOrder:   return RateClass::NewOrder;
    case CommandKind::Cancel:     return RateClass::Cancel;
    case CommandKind::Replace:    return RateClass::Replace;
    case CommandKind::MassCancel: return RateClass::MassCancel;
    case CommandKind::Heartbeat:  return RateClass::Session;
  }
  return RateClass::Session;
}

struct RatePolicyConfig {
  Credits session_capacity{100};
  Credits session_refill_per_second{100};
  std::array<Credits, toIndex(RateClass::Count)> class_capacity{20, 100, 50, 50, 5};
  std::array<Credits, toIndex(RateClass::Count)> class_refill_per_second{20, 100, 50, 50, 5};
};

class HierarchicalRatePolicy {
 public:
  HierarchicalRatePolicy(RatePolicyConfig config, TimePoint now)
      : session_bucket_(config.session_capacity, config.session_refill_per_second, now) {
    for (std::size_t i = 0; i < toIndex(RateClass::Count); ++i)
      class_buckets_[i] = TokenBucket(config.class_capacity[i], config.class_refill_per_second[i], now);
  }

  [[nodiscard]] bool tryAcquire(const OrderCommand& command, TimePoint now) {
    constexpr Credits cost = 1;
    auto& class_bucket = class_buckets_[toIndex(classifyCommand(command))];
    if (session_bucket_.retryAfter(cost, now).count() > 0) return false;
    if (class_bucket.retryAfter(cost, now).count() > 0) return false;
    (void)session_bucket_.tryAcquire(cost, now);
    (void)class_bucket.tryAcquire(cost, now);
    return true;
  }

 private:
  TokenBucket session_bucket_;
  std::array<TokenBucket, toIndex(RateClass::Count)> class_buckets_{};
};

// ============================== NEW IN STEP 4 ===============================

// ---- a fixed-capacity FIFO with push_front (no allocation after ctor) -----
template <typename T, std::size_t Capacity>
class FixedFifo {
 public:
  [[nodiscard]] bool push_back(T value) {
    if (full()) return false;
    buffer_[index(head_ + count_)] = std::move(value);
    ++count_;
    return true;
  }
  // Re-insert at the front — used to "un-pop" a command that lost a race
  // against the rate limit, so it keeps its place ahead of what's behind it.
  [[nodiscard]] bool push_front(T value) {
    if (full()) return false;
    head_ = index(head_ + Capacity - 1);
    buffer_[head_] = std::move(value);
    ++count_;
    return true;
  }
  [[nodiscard]] std::optional<T> pop_front() {
    if (empty()) return std::nullopt;
    T value = std::move(buffer_[head_]);
    head_ = index(head_ + 1);
    --count_;
    return value;
  }
  [[nodiscard]] bool empty() const noexcept { return count_ == 0; }
  [[nodiscard]] bool full() const noexcept { return count_ == Capacity; }

 private:
  [[nodiscard]] static constexpr std::size_t index(std::size_t i) noexcept { return i % Capacity; }
  std::array<T, Capacity> buffer_{};
  std::size_t head_{0};
  std::size_t count_{0};
};

// ---- backpressure: what to do when a lane is (nearly) full ----------------
enum class BackpressureAction : std::uint8_t { Accept, RejectUpstream, EscalateRisk };

class BackpressurePolicy {
 public:
  // Toy thresholds for the demo; the real header keeps separate reserved
  // capacities per lane so a NewOrder flood physically cannot fill the
  // space reserved for Cancels.
  [[nodiscard]] BackpressureAction decide(const OrderCommand& command, std::size_t pending, std::size_t capacity) const noexcept {
    switch (command.kind) {
      case CommandKind::Cancel:
      case CommandKind::MassCancel:
        return pending < capacity ? BackpressureAction::Accept : BackpressureAction::EscalateRisk;
      default:
        return pending < capacity ? BackpressureAction::Accept : BackpressureAction::RejectUpstream;
    }
  }
};

// ---- the scheduler itself: one FixedFifo per priority lane -----------------
class OutboundScheduler {
 public:
  static constexpr std::size_t kLaneCapacity = 64;

  enum class EnqueueResult : std::uint8_t { Accepted, RejectedQueueFull };

  OutboundScheduler(HierarchicalRatePolicy& rate_policy, BackpressurePolicy& backpressure)
      : rate_policy_(rate_policy), backpressure_(backpressure) {}

  [[nodiscard]] EnqueueResult enqueue(OrderCommand command) {
    auto& queue = queues_[toIndex(command.priority)];
    const auto action = backpressure_.decide(command, pending_, kLaneCapacity);
    if (action != BackpressureAction::Accept) return EnqueueResult::RejectedQueueFull;
    if (!queue.push_back(std::move(command))) return EnqueueResult::RejectedQueueFull;
    ++pending_;
    return EnqueueResult::Accepted;
  }

  // Drains highest-priority-first. Within a lane, stops the ENTIRE drain
  // the instant one command is throttled -- lower priorities must not
  // jump ahead of a blocked higher priority.
  template <typename SendFn>
  std::size_t drain(TimePoint now, SendFn&& send) {
    std::size_t sent = 0;
    for (std::size_t i = 0; i < toIndex(Priority::Count); ++i) {
      auto& queue = queues_[i];
      for (;;) {
        auto maybe_cmd = queue.pop_front();
        if (!maybe_cmd) break;  // this lane is empty, move to the next lane
        OrderCommand cmd = std::move(*maybe_cmd);
        if (!rate_policy_.tryAcquire(cmd, now)) {
          (void)queue.push_front(std::move(cmd));  // preserve its place, stop draining entirely
          return sent;
        }
        --pending_;
        send(cmd);
        ++sent;
      }
    }
    return sent;
  }

  [[nodiscard]] std::size_t pending() const noexcept { return pending_; }

 private:
  HierarchicalRatePolicy& rate_policy_;
  BackpressurePolicy& backpressure_;
  std::array<FixedFifo<OrderCommand, kLaneCapacity>, toIndex(Priority::Count)> queues_;
  std::size_t pending_{0};
};

// =============================================================================
// main() — a session-wide budget of 2/s so we can watch throttling actually
// stop the drain mid-lane, and watch a queued Cancel STILL leave before any
// NewOrder even though the NewOrder was enqueued first.
// =============================================================================
int main() {
  TimePoint now = Clock::now();
  RatePolicyConfig cfg;
  cfg.session_capacity = 2;
  cfg.session_refill_per_second = 2;
  HierarchicalRatePolicy rate_policy(cfg, now);
  BackpressurePolicy backpressure;
  OutboundScheduler scheduler(rate_policy, backpressure);

  // Enqueue a NewOrder FIRST, then a Cancel -- priority must still win.
  (void)scheduler.enqueue({CommandKind::NewOrder, Priority::NewOrder, 1, 100});
  (void)scheduler.enqueue({CommandKind::Cancel, Priority::Cancel, 2, 0});
  (void)scheduler.enqueue({CommandKind::Cancel, Priority::Cancel, 3, 0});
  (void)scheduler.enqueue({CommandKind::NewOrder, Priority::NewOrder, 4, 101});

  std::cout << "-- enqueued NewOrder(1), Cancel(2), Cancel(3), NewOrder(4) in that ARRIVAL order --\n";
  std::cout << "-- session budget is only 2/s, so drain() can send exactly 2 before throttling --\n";

  std::size_t sent = scheduler.drain(now, [](const OrderCommand& c) {
    std::cout << "  SENT client_order_id=" << c.client_order_id
               << (c.kind == CommandKind::Cancel ? "  (Cancel)" : "  (NewOrder)") << "\n";
  });
  std::cout << "  drained " << sent << " commands this pass, " << scheduler.pending() << " still pending\n";
  std::cout << "  -> notice: BOTH Cancels went out before any NewOrder, despite arriving after NewOrder(1)\n";

  std::cout << "step4 OK\n";
  return 0;
}
