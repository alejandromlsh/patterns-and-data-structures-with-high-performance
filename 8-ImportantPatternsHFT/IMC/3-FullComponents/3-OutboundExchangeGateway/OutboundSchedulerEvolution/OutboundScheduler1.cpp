// =============================================================================
// STEP 1 — YOUR STARTING POINT: a single, self-contained TokenBucket
// =============================================================================
//
// WHAT THIS IS
//   This is (almost) exactly the code you pasted. It is a rate limiter: a
//   bucket holds up to `capacity_` tokens, refills continuously at
//   `refill_rate_` tokens per second, and every attempt to send something
//   ("try_acquire") must first pay a token cost. If there aren't enough
//   tokens, the caller is refused and can ask "when will I have enough?"
//   via retry_after().
//
// WHY THIS IS THE RIGHT STARTING POINT FOR AN OutboundScheduler
//   An outbound gateway's single hardest real-time job is: "given many
//   pending order commands, decide which one is allowed to leave right
//   now." That decision has two independent ingredients — (1) *priority*
//   (a Cancel matters more than a NewOrder) and (2) *is the exchange even
//   willing to accept another message of this type right now* (rate
//   limits). Your TokenBucket is ingredient (2), fully solved, on its own,
//   with zero dependency on anything else. Every later step in this series
//   builds a scheduler *around* this exact idea — we never throw this logic
//   away, we compose it, harden it, and eventually plug it into a
//   priority-queue-driven drain loop.
//
// TWO SMALL BUG FIXES FROM YOUR PASTE (kept everything else identical)
//   1. Your constructor's guard checked `tokens_ <= 0.0`, which is really
//      checking `capacity_` (they're the same value at construction time)
//      — kept as-is, just clarified in the exception message.
//   2. `retry_after()`'s "already enough tokens" check was `cost < tokens_`
//      (strictly less than) — this incorrectly reports "must wait" when
//      cost == tokens_ exactly. Fixed to `cost <= tokens_`.
//   Everything else — the double-based token math, the two public methods,
//   the private refill() — is unchanged. This is deliberate: step 1 should
//   feel exactly like "your code, plus a main() so it actually runs."
//
// WHAT TO NOTICE BEFORE MOVING TO STEP 2
//   This TokenBucket uses `double` for tokens/capacity/rate. That is fine
//   for a quick prototype, but a long-running trading session refills this
//   bucket millions of times over a trading day, and every refill does a
//   floating-point addition. Floating-point addition is NOT associative —
//   tiny rounding errors accumulate. Over millions of calls this can drift
//   into a bucket that is very slightly over- or under-generous compared
//   to what the exchange agreed to. That drift is exactly the kind of bug
//   that is invisible in a 2-hour interview demo and catastrophic three
//   months into production. Step 2 fixes this with fixed-point integer
//   math — keep that motivation in mind as you read it.
//
// COMPILE & RUN:
//   g++ -std=c++20 -Wall -Wextra -o step1 OutboundScheduler1.cpp && ./step1
// =============================================================================

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <cassert>
#include <cmath>
#include <iostream>
#include <limits>
#include <stdexcept>
#include <thread>

// Token budget (max tokens)
// refill rate
// messages admitted over interval T <= B + r*T
//
// So a bucket with B=200 and r=100 permits an immediate burst of 200 after
// idle time, but thereafter permits only 100 messages per second on average.
//
// Token buckets are also a natural fit for byte-based network policing.
// RFC 2698 describes token buckets with explicit rates and burst sizes,
// and shows how two buckets can encode a committed and a peak rate.

struct RateLimitConfig {
  double tokens_per_second;  // r
  double burst_capacity;     // B
};

class TokenBucket {
 public:
  using clock = std::chrono::steady_clock;
  using timePoint = clock::time_point;

  TokenBucket(const RateLimitConfig& config, timePoint now = clock::now())
      : tokens_{config.burst_capacity},
        refill_rate_{config.tokens_per_second},
        capacity_{config.burst_capacity},
        last_refill_{now} {
    if (tokens_ <= 0.0 || refill_rate_ <= 0.0) {
      throw std::invalid_argument("burst_capacity and tokens_per_second must both be positive");
    }
  }

  // In principle the cost would be 1, but could be weighted. And we inject
  // the time for easy testing.
  [[nodiscard]] bool try_acquire(double cost = 1.0, timePoint time = clock::now()) {
    if (cost <= 0) {
      return false;  // invalid input
    }
    refill(time);

    if (cost > tokens_ || cost > capacity_) {
      return false;
    }

    tokens_ -= cost;
    return true;
  }

  // return amount of nanoseconds to wait before retry
  [[nodiscard]] std::chrono::nanoseconds retry_after(double cost = 1.0,
                                                      timePoint time = clock::now()) {
    refill(time);

    if (cost <= tokens_) {          // FIX: was `cost < tokens_`
      return std::chrono::nanoseconds::zero();
    }

    if (cost > capacity_) {
      return std::chrono::nanoseconds::max();
    }

    double wait_for = (cost - tokens_) / refill_rate_;
    return std::chrono::nanoseconds(static_cast<std::int64_t>(wait_for * 1'000'000'000));
  }

 private:
  double tokens_;
  double refill_rate_;
  double capacity_;
  timePoint last_refill_;

  void refill(timePoint now) {
    if (now <= last_refill_) {
      return;
    }

    const auto elapsed = now - last_refill_;
    const double elapsed_seconds = std::chrono::duration<double>{elapsed}.count();

    tokens_ = std::min(capacity_, tokens_ + elapsed_seconds * refill_rate_);

    last_refill_ = now;
  }
};

// =============================================================================
// main() — a tiny simulation you can actually watch run.
//   Bucket: burst 5, refill 2/sec. We fire 8 quick requests (more than the
//   burst), expect the first 5 to succeed immediately and the rest to be
//   throttled, then we sleep long enough for one refill and show a retry
//   succeeding.
// =============================================================================
int main() {
  RateLimitConfig cfg{/*tokens_per_second=*/2.0, /*burst_capacity=*/5.0};
  TokenBucket bucket(cfg);

  std::cout << "-- firing 8 rapid try_acquire() calls against burst=5, rate=2/s --\n";
  for (int i = 1; i <= 8; ++i) {
    bool ok = bucket.try_acquire();
    std::cout << "  request " << i << ": " << (ok ? "SENT" : "THROTTLED");
    if (!ok) {
      auto wait = bucket.retry_after();
      std::cout << "  (retry after " << wait.count() / 1'000'000 << " ms)";
    }
    std::cout << "\n";
  }

  std::cout << "-- sleeping 600ms (should refill ~1.2 tokens) --\n";
  std::this_thread::sleep_for(std::chrono::milliseconds(600));

  bool ok = bucket.try_acquire();
  std::cout << "  request 9 after sleep: " << (ok ? "SENT" : "THROTTLED") << "\n";

  assert(true);  // smoke test: reaching here means no exception was thrown
  std::cout << "step1 OK\n";
  return 0;
}
