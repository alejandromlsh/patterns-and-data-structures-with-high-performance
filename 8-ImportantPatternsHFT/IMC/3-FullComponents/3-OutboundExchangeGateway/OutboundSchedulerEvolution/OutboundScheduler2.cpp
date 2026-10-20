// =============================================================================
// STEP 2 — FROM double TOKENS TO INTEGER "CREDITS" (fixed-point)
// =============================================================================
//
// EVERYTHING BELOW STEP-1's TokenBucket IS GONE — REPLACED, not appended.
// This is the first real evolution: same public contract (tryAcquire /
// retryAfter), completely different internal number representation.
//
// THE PROBLEM WITH STEP 1's double
//   `tokens_ = std::min(capacity_, tokens_ + elapsed_seconds * refill_rate_);`
//   This line runs on every single try_acquire() call. In a live trading
//   session this can run millions of times over many hours. Floating point
//   addition is NOT associative: (a+b)+c can differ from a+(b+c) by a tiny
//   amount, and those tiny amounts compound. Two consequences that matter
//   for a real exchange connection:
//     1. Drift: after enough calls, your bucket might believe it has
//        200.00000047 tokens or 199.99999981 — usually harmless, but if an
//        exchange's compliance systems ever audit "did you send more than
//        your contracted rate", you want your accounting to be exact, not
//        approximately right.
//     2. Non-determinism across platforms/compilers: the exact rounding
//        behavior of floating point math can differ by optimization level
//        or CPU, so a "clean" unit test on your laptop is not a guarantee
//        of exchange-side behavior in production. Integer arithmetic gives
//        bit-for-bit identical results everywhere.
//
// THE FIX: model tokens as an integer "Credits" count with nanosecond-
// precision refill math done in a wider integer type. We calculate exactly
// how many whole credits should have been added since the last refill,
// using integer multiplication and division — no rounding drift, ever.
//
//   gained = (elapsed_nanoseconds * refill_per_second) / 1'000'000'000
//
// This is a division, so it truncates — you can lose fractional credits
// if you refill too often with very small elapsed times. That's fine: it
// is a deterministic, provable *undercount* (we never accidentally *credit
// too much*), and any lost fractional credit is simply picked up on the
// next call because `last_refill_` only advances when `gained > 0`. We
// used `__int128` for the intermediate product so that `elapsed_nanoseconds
// * refill_per_second` cannot silently overflow a 64-bit integer for
// realistic values (a session can run for hours: elapsed_nanoseconds can be
// ~10^13, refill_per_second up to ~10^5 — the product needs more than
// 63 bits of headroom to be safe).
//
// NOTICE THE ONE CONTRACT CHANGE
//   TokenBucket now takes an explicit `Credits capacity` and
//   `Credits refill_per_second` (both unsigned integers) instead of a
//   `RateLimitConfig` of doubles. This is a deliberate design statement for
//   the interview: exchange throttle rules are always specified as
//   "N messages per second/minute", i.e. naturally integer. Modeling them
//   with doubles was solving a problem we didn't have.
//
// WHAT'S STILL MISSING (motivates step 3)
//   A real exchange session doesn't have ONE limit. It typically enforces a
//   session-wide cap AND a separate cap per message type (cancels get more
//   headroom than new orders, because canceling is risk-reducing). One
//   TokenBucket cannot express "clear two independent gates before
//   sending." Step 3 introduces a policy object that COMPOSES several of
//   these buckets and only admits a command if every applicable bucket
//   agrees.
//
// COMPILE & RUN:
//   g++ -std=c++20 -Wall -Wextra -o step2 OutboundScheduler2.cpp && ./step2
// =============================================================================

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <iostream>
#include <thread>

using Clock     = std::chrono::steady_clock;
using TimePoint = Clock::time_point;
using Credits   = std::uint64_t;

class TokenBucket {
 public:
  // capacity: max burst size, in credits (usually 1 credit == 1 message).
  // refill_per_second: sustained steady-state rate, in credits/second.
  TokenBucket(Credits capacity, Credits refill_per_second, TimePoint now) noexcept
      : capacity_(capacity),
        available_(capacity),
        refill_per_second_(refill_per_second),
        last_refill_(now) {}

  [[nodiscard]] bool tryAcquire(Credits cost, TimePoint now) noexcept {
    refill(now);
    if (available_ < cost) {
      return false;
    }
    available_ -= cost;
    return true;
  }

  // Returns 0 if acquiring `cost` right now would already succeed.
  [[nodiscard]] std::chrono::nanoseconds retryAfter(Credits cost, TimePoint now) const noexcept {
    // Project availability forward WITHOUT mutating state — callers may
    // want to check "when could I send this" without committing to it.
    Credits available = available_;
    const auto elapsed = std::chrono::duration_cast<std::chrono::nanoseconds>(now - last_refill_);
    const Credits projected = static_cast<Credits>(
        (elapsed.count() > 0)
            ? (static_cast<__int128>(elapsed.count()) * refill_per_second_) / 1'000'000'000LL
            : 0);
    available = std::min(capacity_, available + projected);

    if (available >= cost) {
      return std::chrono::nanoseconds{0};
    }
    const Credits deficit = cost - available;
    if (refill_per_second_ == 0) {
      return std::chrono::nanoseconds::max();  // never refills: policy misconfigured
    }
    const auto nanos = (static_cast<__int128>(deficit) * 1'000'000'000LL) / refill_per_second_;
    return std::chrono::nanoseconds{static_cast<std::int64_t>(nanos)};
  }

  void refill(TimePoint now) noexcept {
    const auto elapsed = std::chrono::duration_cast<std::chrono::nanoseconds>(now - last_refill_);
    if (elapsed.count() <= 0) return;
    const Credits gained = static_cast<Credits>(
        (static_cast<__int128>(elapsed.count()) * refill_per_second_) / 1'000'000'000LL);
    if (gained > 0) {
      available_ = std::min(capacity_, available_ + gained);
      last_refill_ = now;  // only advance the clock when we actually credited something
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

// =============================================================================
// main() — same rate-limit scenario as step 1 (burst=5, rate=2/s), but now
// with exact integer accounting. We also print available()/capacity() after
// each call so you can SEE there is never a fractional credit anywhere.
// =============================================================================
int main() {
  TimePoint start = Clock::now();
  TokenBucket bucket(/*capacity=*/5, /*refill_per_second=*/2, start);

  std::cout << "-- firing 8 rapid tryAcquire() calls against capacity=5, rate=2/s --\n";
  for (int i = 1; i <= 8; ++i) {
    TimePoint now = Clock::now();
    bool ok = bucket.tryAcquire(1, now);
    std::cout << "  request " << i << ": " << (ok ? "SENT" : "THROTTLED")
               << "  (available=" << bucket.available() << "/" << bucket.capacity() << ")";
    if (!ok) {
      auto wait = bucket.retryAfter(1, now);
      std::cout << "  retry after " << wait.count() / 1'000'000 << " ms";
    }
    std::cout << "\n";
  }

  std::cout << "-- sleeping 600ms (should refill exactly 1 whole credit; 0.2 is truncated away) --\n";
  std::this_thread::sleep_for(std::chrono::milliseconds(600));

  TimePoint after_sleep = Clock::now();
  bool ok = bucket.tryAcquire(1, after_sleep);
  std::cout << "  request 9 after sleep: " << (ok ? "SENT" : "THROTTLED")
             << "  (available=" << bucket.available() << "/" << bucket.capacity() << ")\n";

  std::cout << "step2 OK\n";
  return 0;
}
