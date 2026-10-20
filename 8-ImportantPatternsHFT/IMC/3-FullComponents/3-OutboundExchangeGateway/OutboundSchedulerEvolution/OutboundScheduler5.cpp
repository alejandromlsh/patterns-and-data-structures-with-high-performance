// =============================================================================
// STEP 5 — COALESCING + WAKE-UP SCHEDULING: THE FULL OutboundScheduler
// =============================================================================
//
// This is the last step. Everything from step 4 (TokenBucket,
// HierarchicalRatePolicy, FixedFifo, BackpressurePolicy) is unchanged
// below. What's added here is exactly what turns step 4's scheduler into
// the one actually saved in the project's outbound_gateway/include/
// (outbound_scheduler.hpp, coalescing_index.hpp) — simplified only by
// dropping the in-place-slot-update optimization (noted below) so this
// stays in one readable file.
//
// PROBLEM THIS STEP SOLVES: WASTED RATE BUDGET ON STALE COMMANDS
//   Imagine the Replace lane is throttled and two Replaces for the SAME
//   order get queued while waiting: Replace(price=100) then, moments
//   later, Replace(price=105). Only the second one reflects what the
//   strategy actually wants NOW. Without coalescing, step 4's scheduler
//   would eventually send BOTH — burning a rate-limited slot and, worse,
//   very briefly telling the exchange "I want price=100" (technically
//   correct in send order, but pointless: the strategy already changed its
//   mind and is charged for both).
//
// THE DATA STRUCTURE: CoalescingIndex
//   A hash map from ClientOrderId -> "where is this order's newest live
//   pending command (which priority lane, which generation number)." When
//   a new Replace arrives for an order that already has an unsent Replace
//   queued, we scan that one priority lane (FixedFifo::for_each_mutable(),
//   added below) to find the exact old entry by matching client_order_id
//   AND generation, and flip its `cancelled` flag to true -- then push the
//   new Replace and point the index at it instead. The drain loop pops
//   tombstoned entries and silently skips them WITHOUT spending any rate
//   budget on them — a cheap boolean check, no rate-policy call. The
//   generation number is what makes this safe: matching on generation (not
//   just client_order_id) prevents ever tombstoning the wrong slot if IDs
//   were somehow reused.
//
// THE SECOND ADDITION: nextEligibleTime()
//   Without this, the only way for the owning thread to know when to try
//   draining again after a full lane gets throttled is to busy-spin,
//   burning a full CPU core doing nothing. nextEligibleTime() looks at the
//   head of every non-empty lane, asks the rate policy "how long until
//   THIS one could go," and returns the soonest such time. A real session
//   event loop uses this to sleep (or set an epoll/timerfd timeout) for
//   exactly that long instead of spinning — this is the detail that
//   separates "have I heard of token buckets" from "have I actually
//   thought about how this integrates into a real event loop," which is
//   exactly the kind of follow-up an interviewer asks after the queue
//   logic works.
//
// THIS IS THE FULL PICTURE.  What you have at the end of this file is,
// component for component, everything in the saved outbound_scheduler.hpp
// + hierarchical_rate_policy.hpp + token_bucket.hpp + coalescing_index.hpp
// + ring_buffer.hpp (FixedFifo part) + backpressure_policy.hpp: the same
// six ideas, assembled in the same order you just learned them.
//
// COMPILE & RUN:
//   g++ -std=c++20 -Wall -Wextra -o step5 OutboundScheduler5.cpp && ./step5
// =============================================================================

#include <algorithm>
#include <array>
#include <chrono>
#include <cstdint>
#include <iostream>
#include <optional>
#include <unordered_map>

// ---- unchanged from step 4 --------------------------------------------------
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
  double replace_price{0.0};  // only meaningful for Replace; used to show WHICH replace won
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

  // NEW IN STEP 5: exposed as const so nextEligibleTime() can call it
  // without mutating any bucket -- pure "when could this go" projection.
  [[nodiscard]] std::chrono::nanoseconds retryAfter(const OrderCommand& command, TimePoint now) const {
    constexpr Credits cost = 1;
    return std::max(session_bucket_.retryAfter(cost, now),
                     class_buckets_[toIndex(classifyCommand(command))].retryAfter(cost, now));
  }

 private:
  TokenBucket session_bucket_;
  std::array<TokenBucket, toIndex(RateClass::Count)> class_buckets_{};
};

template <typename T, std::size_t Capacity>
class FixedFifo {
 public:
  [[nodiscard]] bool push_back(T value) {
    if (full()) return false;
    buffer_[index(head_ + count_)] = std::move(value);
    ++count_;
    return true;
  }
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
  // NEW IN STEP 5: peek without removing -- nextEligibleTime() needs to
  // inspect the head of every lane without committing to send it.
  [[nodiscard]] const T* front() const noexcept { return empty() ? nullptr : &buffer_[head_]; }
  [[nodiscard]] bool empty() const noexcept { return count_ == 0; }
  [[nodiscard]] bool full() const noexcept { return count_ == Capacity; }

  // NEW IN STEP 5: scan every currently-live element in FIFO order and let
  // the caller mutate it in place. This is exactly what the real project's
  // scheduler uses to flip a superseded Replace's `cancelled` flag to true
  // without physically removing it from the middle of the ring (removing
  // from the middle would require shifting every element after it).
  template <typename Fn>
  void for_each_mutable(Fn&& fn) {
    for (std::size_t n = 0; n < count_; ++n) {
      fn(buffer_[index(head_ + n)]);
    }
  }

 private:
  [[nodiscard]] static constexpr std::size_t index(std::size_t i) noexcept { return i % Capacity; }
  std::array<T, Capacity> buffer_{};
  std::size_t head_{0};
  std::size_t count_{0};
};

enum class BackpressureAction : std::uint8_t { Accept, RejectUpstream, EscalateRisk };

class BackpressurePolicy {
 public:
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

// ============================== NEW IN STEP 5 ===============================

// ---- CoalescingIndex: "where is the newest live pending command for this
// order?" so a superseded Replace can be tombstoned instead of sent. -------
struct CoalescingHandle { Priority priority{}; std::uint64_t generation{0}; };

class CoalescingIndex {
 public:
  [[nodiscard]] std::optional<CoalescingHandle> find(ClientOrderId id) const {
    auto it = latest_.find(id);
    return it == latest_.end() ? std::nullopt : std::optional<CoalescingHandle>(it->second);
  }
  void insert(ClientOrderId id, CoalescingHandle handle) { latest_[id] = handle; }
  void erase(ClientOrderId id) { latest_.erase(id); }

 private:
  std::unordered_map<ClientOrderId, CoalescingHandle> latest_;
};

// ---- the full scheduler ------------------------------------------------
class OutboundScheduler {
 public:
  static constexpr std::size_t kLaneCapacity = 64;
  enum class EnqueueResult : std::uint8_t { Accepted, Coalesced, RejectedQueueFull };

  OutboundScheduler(HierarchicalRatePolicy& rate_policy, BackpressurePolicy& backpressure)
      : rate_policy_(rate_policy), backpressure_(backpressure) {}

  [[nodiscard]] EnqueueResult enqueue(OrderCommand command) {
    auto& queue = queues_[toIndex(command.priority)];
    const ClientOrderId id = command.client_order_id;
    const bool is_replace = command.kind == CommandKind::Replace;

    // Coalescing: a Replace for an order that already has an unsent
    // Replace pending tombstones the old one instead of growing the queue.
    bool coalesced = false;
    if (is_replace) {
      if (auto handle = coalescing_.find(id)) {
        auto& old_lane = queues_[toIndex(handle->priority)];
        old_lane.for_each_mutable([&](PendingCommand& p) {
          if (!p.cancelled && p.command.client_order_id == id &&
              p.command.kind == CommandKind::Replace && p.generation == handle->generation) {
            p.cancelled = true;  // superseded: drain() will skip it for free
          }
        });
        coalesced = true;
      }
    }

    const auto action = backpressure_.decide(command, pending_, kLaneCapacity);
    if (action != BackpressureAction::Accept) return EnqueueResult::RejectedQueueFull;

    const Priority prio = command.priority;
    PendingCommand pending{std::move(command), /*cancelled=*/false, ++generation_};
    const std::uint64_t gen = pending.generation;
    if (!queue.push_back(std::move(pending))) return EnqueueResult::RejectedQueueFull;
    ++pending_;

    if (is_replace) {
      // Track this command's generation so a LATER Replace on the same
      // order can find and tombstone THIS one, if it arrives first.
      coalescing_.insert(id, {prio, gen});
    }
    return coalesced ? EnqueueResult::Coalesced : EnqueueResult::Accepted;
  }

  template <typename SendFn>
  std::size_t drain(TimePoint now, SendFn&& send) {
    std::size_t sent = 0;
    for (std::size_t i = 0; i < toIndex(Priority::Count); ++i) {
      auto& queue = queues_[i];
      for (;;) {
        auto maybe_pending = queue.pop_front();
        if (!maybe_pending) break;
        PendingCommand pending = std::move(*maybe_pending);

        if (pending.cancelled) {
          --pending_;
          continue;  // tombstoned: skip WITHOUT spending any rate budget
        }
        if (!rate_policy_.tryAcquire(pending.command, now)) {
          (void)queue.push_front(std::move(pending));
          return sent;  // stop this whole drain call; do not let lower lanes jump ahead
        }
        --pending_;
        coalescing_.erase(pending.command.client_order_id);
        send(pending.command);
        ++sent;
      }
    }
    return sent;
  }

  // NEW: lets the owning event loop sleep instead of busy-spinning while
  // waiting for the rate budget to refill.
  [[nodiscard]] std::optional<TimePoint> nextEligibleTime(TimePoint now) const {
    std::optional<std::chrono::nanoseconds> soonest;
    for (std::size_t i = 0; i < toIndex(Priority::Count); ++i) {
      const auto* pending = queues_[i].front();
      if (!pending || pending->cancelled) continue;
      const auto wait = rate_policy_.retryAfter(pending->command, now);
      if (!soonest || wait < *soonest) soonest = wait;
    }
    return soonest ? std::optional<TimePoint>(now + *soonest) : std::nullopt;
  }

  [[nodiscard]] std::size_t pending() const noexcept { return pending_; }

 private:
  struct PendingCommand { OrderCommand command; bool cancelled{false}; std::uint64_t generation{0}; };

  HierarchicalRatePolicy& rate_policy_;
  BackpressurePolicy& backpressure_;
  std::array<FixedFifo<PendingCommand, kLaneCapacity>, toIndex(Priority::Count)> queues_;
  CoalescingIndex coalescing_;
  std::size_t pending_{0};
  std::uint64_t generation_{0};
};

// =============================================================================
// main() — two Replaces queued back-to-back for the SAME order while the
// Replace class budget is fully exhausted (capacity 0 momentarily), so both
// sit pending before either can be sent, then we lift the throttle and drain.
// You should see the field `replace_price=105` (the newer one) is what
// ultimately reaches "the exchange" -- and only ONE Replace consumes rate
// budget, not two.
// =============================================================================
int main() {
  TimePoint now = Clock::now();
  RatePolicyConfig cfg;
  // Make Replace's own class bucket the binding constraint, and start it
  // fully drained (capacity 0 for a moment is unrealistic to construct
  // directly, so instead we exhaust it with one throwaway acquire first).
  cfg.class_capacity[toIndex(RateClass::Replace)] = 1;
  cfg.class_refill_per_second[toIndex(RateClass::Replace)] = 1;
  HierarchicalRatePolicy rate_policy(cfg, now);
  BackpressurePolicy backpressure;
  OutboundScheduler scheduler(rate_policy, backpressure);

  // Exhaust the Replace budget with a throwaway command first so our two
  // real Replaces below are forced to queue instead of sending instantly.
  OrderCommand warmup{CommandKind::Replace, Priority::Replace, 999, 0, 0.0};
  (void)rate_policy.tryAcquire(warmup, now);

  std::cout << "-- queuing Replace(price=100) then Replace(price=105) for the SAME order while throttled --\n";
  auto r1 = scheduler.enqueue({CommandKind::Replace, Priority::Replace, /*client_order_id=*/7, 0, 100.0});
  auto r2 = scheduler.enqueue({CommandKind::Replace, Priority::Replace, /*client_order_id=*/7, 0, 105.0});
  std::cout << "  enqueue #1 result: " << (r1 == OutboundScheduler::EnqueueResult::Accepted ? "Accepted" : "Coalesced") << "\n";
  std::cout << "  enqueue #2 result: " << (r2 == OutboundScheduler::EnqueueResult::Coalesced ? "Coalesced (correctly detected as superseding #1)" : "Accepted") << "\n";
  std::cout << "  pending count in scheduler: " << scheduler.pending() << " (old Replace is tombstoned in-place, only the new one is live)\n";

  std::cout << "-- advancing the simulated clock 1100ms so the Replace class bucket refills (1/s), then draining --\n";
  TimePoint later = now + std::chrono::milliseconds(1100);
  std::size_t sent = scheduler.drain(later, [](const OrderCommand& c) {
    std::cout << "  SENT Replace client_order_id=" << c.client_order_id << " price=" << c.replace_price << "\n";
  });
  std::cout << "  drained " << sent << " command(s)\n";

  auto wake = scheduler.nextEligibleTime(later);
  std::cout << "  nextEligibleTime() after drain: " << (wake ? "some future time (lane not empty)" : "nullopt (all lanes empty, event loop can block indefinitely)") << "\n";

  std::cout << "step5 OK\n";
  return 0;
}
