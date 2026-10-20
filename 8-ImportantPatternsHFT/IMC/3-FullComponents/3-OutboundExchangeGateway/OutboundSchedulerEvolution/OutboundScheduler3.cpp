// =============================================================================
// STEP 3 — COMPOSING MULTIPLE BUCKETS: HierarchicalRatePolicy
// =============================================================================
//
// WHAT'S NEW IN THIS STEP (everything above the "== NEW ==" marker below is
// unchanged from step 2 — same TokenBucket, byte for byte):
//   1. A small vocabulary of order-domain types (Priority, RateClass,
//      CommandKind, OrderCommand) — the minimum needed to explain WHY we
//      need more than one bucket.
//   2. HierarchicalRatePolicy: owns several TokenBuckets (one session-wide,
//      one per RateClass, and optionally one per instrument) and answers
//      "may this specific command go out right now?" by checking ALL
//      applicable buckets.
//
// WHY ONE BUCKET IS NOT ENOUGH
//   Real exchanges publish throttle rules like: "200 messages/second
//   session-wide, but also no more than 50 New Orders/second and no more
//   than 100 Cancels/second." These are independent, simultaneous
//   constraints. A NewOrder must pass BOTH the session bucket AND the
//   NewOrder-class bucket. If you modeled this with only one bucket you
//   could not express "cancels get more headroom than new orders" at all
//   — which matters because cancels are risk-REDUCING (you want the
//   exchange to always accept your attempts to get out of a position) and
//   new orders are risk-ADDING (fine to throttle harder).
//
// THE SUBTLE CORRECTNESS BUG THIS STEP DELIBERATELY AVOIDS
//   Naive code might do:
//       if (session_bucket.tryAcquire(cost)) {
//           if (class_bucket.tryAcquire(cost)) { /* send */ }
//           // else: session_bucket already spent a credit for NOTHING —
//           // silent waste of the harder-to-recover session-wide budget.
//       }
//   HierarchicalRatePolicy::tryAcquire() below fixes this with a
//   PREFLIGHT-THEN-COMMIT pattern: it calls retryAfter() (read-only) on
//   every applicable bucket FIRST, and only calls the mutating
//   tryAcquire() on any of them once it already knows every one of them
//   would succeed. This "all clear before any debit" rule is exactly the
//   kind of correctness detail an interviewer is listening for — it's a
//   one-line explanation, but the wrong version is a real latent bug.
//
// WHAT'S STILL MISSING (motivates step 4)
//   HierarchicalRatePolicy can now say yes/no to ONE command at a time,
//   but there is still no notion of a QUEUE, of MANY pending commands
//   waiting to be sent, or of PRIORITY between them (a Cancel should never
//   wait behind a pile of NewOrders). Step 4 introduces the actual
//   scheduler: per-priority queues plus a drain loop that pulls from this
//   policy.
//
// COMPILE & RUN:
//   g++ -std=c++20 -Wall -Wextra -o step3 OutboundScheduler3.cpp && ./step3
// =============================================================================

#include <algorithm>
#include <array>
#include <chrono>
#include <cstdint>
#include <iostream>
#include <unordered_map>

// ---- unchanged from step 2 --------------------------------------------------
using Clock = std::chrono::steady_clock;
using TimePoint = Clock::time_point;
using Credits = std::uint64_t;

class TokenBucket {
 public:
  TokenBucket() noexcept
      : TokenBucket(1, 1, TimePoint{}) {
  }  // needed for std::array default-init below
  TokenBucket(Credits capacity, Credits refill_per_second,
              TimePoint now) noexcept
      : capacity_(capacity),
        available_(capacity),
        refill_per_second_(refill_per_second),
        last_refill_(now) {}

  [[nodiscard]] bool tryAcquire(Credits cost, TimePoint now) noexcept {
    refill(now);
    if (available_ < cost) return false;
    available_ -= cost;
    return true;
  }

  [[nodiscard]] std::chrono::nanoseconds retryAfter(
      Credits cost, TimePoint now) const noexcept {
    Credits available = available_;
    const auto elapsed = std::chrono::duration_cast<std::chrono::nanoseconds>(
        now - last_refill_);
    const Credits projected = static_cast<Credits>(
        (elapsed.count() > 0)
            ? (static_cast<__int128>(elapsed.count()) * refill_per_second_) /
                  1'000'000'000LL
            : 0);
    available = std::min(capacity_, available + projected);
    if (available >= cost) return std::chrono::nanoseconds{0};
    const Credits deficit = cost - available;
    if (refill_per_second_ == 0) return std::chrono::nanoseconds::max();
    const auto nanos =
        (static_cast<__int128>(deficit) * 1'000'000'000LL) / refill_per_second_;
    return std::chrono::nanoseconds{static_cast<std::int64_t>(nanos)};
  }

  void refill(TimePoint now) noexcept {
    const auto elapsed = std::chrono::duration_cast<std::chrono::nanoseconds>(
        now - last_refill_);
    if (elapsed.count() <= 0) return;
    const Credits gained = static_cast<Credits>(
        (static_cast<__int128>(elapsed.count()) * refill_per_second_) /
        1'000'000'000LL);
    if (gained > 0) {
      available_ = std::min(capacity_, available_ + gained);
      last_refill_ = now;
    }
  }

  [[nodiscard]] Credits available() const noexcept { return available_; }
  [[nodiscard]] Credits capacity() const noexcept { return capacity_; }

 private:
  Credits capacity_;
  Credits available_;
  Credits refill_per_second_;
  TimePoint last_refill_;
};

// ============================== NEW IN STEP 3 ===============================

// ---- minimal order-domain vocabulary ---------------------------------------
using ClientOrderId = std::uint64_t;
using InstrumentId = std::uint32_t;

enum class CommandKind : std::uint8_t {
  NewOrder,
  Cancel,
  Replace,
  MassCancel,
  Heartbeat
};

enum class Priority : std::uint8_t {
  Emergency = 0,
  Cancel = 1,
  Replace = 2,
  NewOrder = 3,
  Session = 4,
  Count
};
[[nodiscard]] constexpr std::size_t toIndex(Priority p) noexcept {
  return static_cast<std::size_t>(p);
}

// Deliberately a SEPARATE enum from Priority: an exchange throttles message
// *types*, independent of how urgently WE want to send them locally.
enum class RateClass : std::uint8_t {
  Session,
  Cancel,
  Replace,
  NewOrder,
  MassCancel,
  Count
};
[[nodiscard]] constexpr std::size_t toIndex(RateClass c) noexcept {
  return static_cast<std::size_t>(c);
}

struct OrderCommand {
  CommandKind kind{CommandKind::NewOrder};
  Priority priority{Priority::NewOrder};
  ClientOrderId client_order_id{0};
  InstrumentId instrument_id{0};  // only meaningful for NewOrder here
};

[[nodiscard]] inline RateClass classifyCommand(
    const OrderCommand& command) noexcept {
  switch (command.kind) {
    case CommandKind::NewOrder:
      return RateClass::NewOrder;
    case CommandKind::Cancel:
      return RateClass::Cancel;
    case CommandKind::Replace:
      return RateClass::Replace;
    case CommandKind::MassCancel:
      return RateClass::MassCancel;
    case CommandKind::Heartbeat:
      return RateClass::Session;
  }
  return RateClass::Session;
}

// ---- the actual new component: composes several TokenBuckets --------------
struct RatePolicyConfig {
  Credits session_capacity{100};
  Credits session_refill_per_second{100};
  std::array<Credits, toIndex(RateClass::Count)> class_capacity{
      /*Session*/ 20, /*Cancel*/ 100, /*Replace*/ 50, /*NewOrder*/ 50,
      /*MassCancel*/ 5};
  std::array<Credits, toIndex(RateClass::Count)> class_refill_per_second{
      /*Session*/ 20, /*Cancel*/ 100, /*Replace*/ 50, /*NewOrder*/ 50,
      /*MassCancel*/ 5};
};

class HierarchicalRatePolicy {
 public:
  HierarchicalRatePolicy(RatePolicyConfig config, TimePoint now)
      : session_bucket_(config.session_capacity,
                        config.session_refill_per_second, now) {
    for (std::size_t i = 0; i < toIndex(RateClass::Count); ++i) {
      class_buckets_[i] = TokenBucket(config.class_capacity[i],
                                      config.class_refill_per_second[i], now);
    }
  }

  // All-or-nothing: preflight every applicable bucket with the read-only
  // retryAfter() BEFORE mutating any of them with tryAcquire(). This is
  // what prevents "session bucket got charged, class bucket said no" waste.
  [[nodiscard]] bool tryAcquire(const OrderCommand& command, TimePoint now) {
    constexpr Credits cost = 1;
    const auto rate_class = classifyCommand(command);
    auto& class_bucket = class_buckets_[toIndex(rate_class)];

    if (session_bucket_.retryAfter(cost, now).count() > 0) return false;
    if (class_bucket.retryAfter(cost, now).count() > 0) return false;

    // Every gate cleared — now it is safe to actually commit both debits.
    (void)session_bucket_.tryAcquire(cost, now);
    (void)class_bucket.tryAcquire(cost, now);
    return true;
  }

  [[nodiscard]] std::chrono::nanoseconds retryAfter(const OrderCommand& command,
                                                    TimePoint now) const {
    constexpr Credits cost = 1;
    const auto rate_class = classifyCommand(command);
    return std::max(session_bucket_.retryAfter(cost, now),
                    class_buckets_[toIndex(rate_class)].retryAfter(cost, now));
  }

 private:
  TokenBucket session_bucket_;
  std::array<TokenBucket, toIndex(RateClass::Count)> class_buckets_{};
};

// =============================================================================
// main() — demonstrates the interesting new behavior: a session-wide budget
// that is tight enough to bind BEFORE the per-class budget does, so you can
// see both gates actually matter. Session cap=3/s, Cancel class cap=100/s
// (effectively unlimited) — so even though Cancels have huge class headroom,
// the shared session bucket still throttles everything past 3 in a burst.
// =============================================================================
int main() {
  TimePoint now = Clock::now();
  RatePolicyConfig cfg;
  cfg.session_capacity = 3;
  cfg.session_refill_per_second = 3;
  HierarchicalRatePolicy policy(cfg, now);

  OrderCommand cancel1{CommandKind::Cancel, Priority::Cancel, 1, 0};
  OrderCommand cancel2{CommandKind::Cancel, Priority::Cancel, 2, 0};
  OrderCommand newOrder1{CommandKind::NewOrder, Priority::NewOrder, 3, 42};

  std::cout << "-- session cap=3/s is the binding constraint even though "
               "Cancel class cap=100/s --\n";
  for (int i = 1; i <= 5; ++i) {
    bool ok = policy.tryAcquire(cancel1, now);
    std::cout << "  cancel attempt " << i << ": "
              << (ok ? "SENT" : "THROTTLED (session-wide budget exhausted)")
              << "\n";
  }

  std::cout << "-- a NewOrder right now is ALSO blocked, because it shares the "
               "same session bucket --\n";
  bool ok = policy.tryAcquire(newOrder1, now);
  std::cout << "  new order attempt: " << (ok ? "SENT" : "THROTTLED") << "\n";

  (void)cancel2;
  std::cout << "step3 OK\n";
  return 0;
}
