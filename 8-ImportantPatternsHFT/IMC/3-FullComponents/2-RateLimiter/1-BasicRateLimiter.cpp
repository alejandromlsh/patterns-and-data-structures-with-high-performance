
#include <algorithm>
#include <chrono>
#include <cstdint>

#include <cassert>
#include <cmath>
#include <iostream>
#include <limits>
#include <stdexcept>

// Token budget (max tokens)
// refill rate
// messages admitted over interval T≤B+rT

// So a bucket with B=200B=200 and r=100r=100 permits an immediate burst of 200 after idle time,
// but thereafter permits only 100 messages per second on average.

// Token buckets are also a natural fit for byte-based network policing.
//  RFC 2698 describes token buckets with explicit rates and burst sizes,
//   and shows how two buckets can encode a committed and a peak rate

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
      throw std::invalid_argument("Neither tokens per second or burst capacity cant be zero");
    }
  }
  // In principle the cost would be 1, but could be weighted. And we inject the time for easy
  // testing
  [[nodiscard]] bool try_acquire(double cost = 1.0, timePoint time = clock::now()) {
    // input check
    if (cost <= 0) {
      //invalid input
      return false;
    }
    // refill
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

    if (cost < tokens_) {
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













namespace {

using namespace std::chrono_literals;
using Bucket = TokenBucket;
using TimePoint = Bucket::timePoint;

constexpr TimePoint t0{};

void require(bool condition, const char* message) {
    if (!condition) {
        std::cerr << "FAILED: " << message << '\n';
        std::abort();
    }
}

void require_equal(std::chrono::nanoseconds actual,
                   std::chrono::nanoseconds expected,
                   const char* message) {
    if (actual != expected) {
        std::cerr << "FAILED: " << message
                  << "\nExpected: " << expected.count() << " ns"
                  << "\nActual:   " << actual.count() << " ns\n";
        std::abort();
    }
}

template <typename Fn>
void require_throws_invalid_argument(Fn&& fn, const char* message) {
    try {
        fn();
    } catch (const std::invalid_argument&) {
        return;
    } catch (...) {
        std::cerr << "FAILED: " << message
                  << "\nWrong exception type thrown\n";
        std::abort();
    }

    std::cerr << "FAILED: " << message
              << "\nExpected std::invalid_argument\n";
    std::abort();
}

void test_constructor_starts_full() {
    Bucket bucket{
        RateLimitConfig{
            .tokens_per_second = 100.0,
            .burst_capacity = 3.0
        },
        t0
    };

    require(bucket.try_acquire(1.0, t0),
            "A full bucket must admit first token");

    require(bucket.try_acquire(1.0, t0),
            "A full bucket must admit second token");

    require(bucket.try_acquire(1.0, t0),
            "A full bucket must admit third token");

    require(!bucket.try_acquire(1.0, t0),
            "Bucket must reject when initial capacity is exhausted");
}

void test_exact_capacity_can_be_consumed() {
    Bucket bucket{
        RateLimitConfig{
            .tokens_per_second = 10.0,
            .burst_capacity = 5.0
        },
        t0
    };

    require(bucket.try_acquire(5.0, t0),
            "A request costing exactly capacity must succeed");

    require(!bucket.try_acquire(1.0, t0),
            "No tokens must remain after consuming exact capacity");
}

void test_request_larger_than_capacity_is_always_rejected() {
    Bucket bucket{
        RateLimitConfig{
            .tokens_per_second = 100.0,
            .burst_capacity = 5.0
        },
        t0
    };

    require(!bucket.try_acquire(5.1, t0),
            "A request larger than capacity must be rejected");

    require(!bucket.try_acquire(6.0, t0 + 1h),
            "A request larger than capacity remains impossible after refill");

    require(bucket.try_acquire(5.0, t0 + 1h),
            "Impossible request must not consume bucket tokens");
}

void test_zero_and_negative_cost_are_rejected_without_consuming_tokens() {
    Bucket bucket{
        RateLimitConfig{
            .tokens_per_second = 10.0,
            .burst_capacity = 3.0
        },
        t0
    };

    require(!bucket.try_acquire(0.0, t0),
            "Zero cost must be rejected");

    require(!bucket.try_acquire(-1.0, t0),
            "Negative cost must be rejected");

    require(bucket.try_acquire(3.0, t0),
            "Invalid requests must not consume available tokens");
}

void test_no_refill_without_elapsed_time() {
    Bucket bucket{
        RateLimitConfig{
            .tokens_per_second = 100.0,
            .burst_capacity = 2.0
        },
        t0
    };

    require(bucket.try_acquire(2.0, t0),
            "Initial capacity should be available");

    require(!bucket.try_acquire(1.0, t0),
            "No time elapsed means no token must be regenerated");

    require(!bucket.try_acquire(1.0, t0),
            "Repeated checks at same timestamp must not refill");
}

void test_full_token_refill() {
    Bucket bucket{
        RateLimitConfig{
            .tokens_per_second = 100.0,
            .burst_capacity = 3.0
        },
        t0
    };

    require(bucket.try_acquire(3.0, t0),
            "Consume all initial capacity");

    require(!bucket.try_acquire(1.0, t0),
            "Bucket should be empty");

    require(bucket.try_acquire(1.0, t0 + 10ms),
            "At 100 tokens/sec, 10ms must regenerate one token");

    require(!bucket.try_acquire(1.0, t0 + 10ms),
            "The regenerated token must have been consumed");
}

void test_partial_refill_accumulates_fractional_tokens() {
    Bucket bucket{
        RateLimitConfig{
            .tokens_per_second = 10.0,
            .burst_capacity = 2.0
        },
        t0
    };

    require(bucket.try_acquire(2.0, t0),
            "Consume all initial capacity");

    require(!bucket.try_acquire(1.0, t0 + 50ms),
            "50ms at 10 tokens/sec regenerates only 0.5 token");

    require(bucket.try_acquire(1.0, t0 + 100ms),
            "100ms at 10 tokens/sec regenerates exactly one token");

    require(!bucket.try_acquire(1.0, t0 + 100ms),
            "Only one full token should have been regenerated");
}

void test_refill_is_capped_at_capacity() {
    Bucket bucket{
        RateLimitConfig{
            .tokens_per_second = 100.0,
            .burst_capacity = 3.0
        },
        t0
    };

    require(bucket.try_acquire(3.0, t0),
            "Consume all initial capacity");

    const auto much_later = t0 + 24h;

    require(bucket.try_acquire(3.0, much_later),
            "Long idle period must refill bucket to capacity");

    require(!bucket.try_acquire(1.0, much_later),
            "Long idle period must not accumulate more than capacity");
}

void test_cost_can_be_fractional() {
    Bucket bucket{
        RateLimitConfig{
            .tokens_per_second = 10.0,
            .burst_capacity = 2.0
        },
        t0
    };

    require(bucket.try_acquire(0.5, t0),
            "First fractional acquisition must succeed");

    require(bucket.try_acquire(0.5, t0),
            "Second fractional acquisition must succeed");

    require(bucket.try_acquire(1.0, t0),
            "Fractional costs should sum to full capacity");

    require(!bucket.try_acquire(0.1, t0),
            "No capacity should remain after consuming exactly two tokens");
}

void test_refill_after_failed_request_is_retained() {
    Bucket bucket{
        RateLimitConfig{
            .tokens_per_second = 10.0,
            .burst_capacity = 2.0
        },
        t0
    };

    require(bucket.try_acquire(2.0, t0),
            "Consume all initial capacity");

    require(!bucket.try_acquire(1.0, t0 + 50ms),
            "0.5 tokens is insufficient for a cost of one");

    require(bucket.try_acquire(1.0, t0 + 100ms),
            "The previous 0.5 token plus next 0.5 token must accumulate");
}

void test_past_time_does_not_refill() {
    const auto t1 = t0 + 1s;

    Bucket bucket{
        RateLimitConfig{
            .tokens_per_second = 100.0,
            .burst_capacity = 2.0
        },
        t1
    };

    require(bucket.try_acquire(2.0, t1),
            "Consume all initial capacity");

    require(!bucket.try_acquire(1.0, t0),
            "Passing an earlier timestamp must not generate tokens");

    require(!bucket.try_acquire(1.0, t1),
            "Earlier timestamp must not move limiter state backwards");
}

void test_retry_after_is_zero_when_request_is_immediately_possible() {
    Bucket bucket{
        RateLimitConfig{
            .tokens_per_second = 100.0,
            .burst_capacity = 3.0
        },
        t0
    };

    require_equal(
        bucket.retry_after(1.0, t0),
        0ns,
        "retry_after must be zero if one token is available"
    );

    require_equal(
        bucket.retry_after(3.0, t0),
        0ns,
        "retry_after must be zero if exact capacity is available"
    );
}

void test_retry_after_when_bucket_is_empty() {
    Bucket bucket{
        RateLimitConfig{
            .tokens_per_second = 100.0,
            .burst_capacity = 3.0
        },
        t0
    };

    require(bucket.try_acquire(3.0, t0),
            "Consume all initial capacity");

    require_equal(
        bucket.retry_after(1.0, t0),
        10ms,
        "At 100 tokens/sec, one missing token takes 10ms"
    );

    require_equal(
        bucket.retry_after(2.0, t0),
        20ms,
        "At 100 tokens/sec, two missing tokens take 20ms"
    );

    require_equal(
        bucket.retry_after(3.0, t0),
        30ms,
        "At 100 tokens/sec, three missing tokens take 30ms"
    );
}

void test_retry_after_accounts_for_partial_tokens() {
    Bucket bucket{
        RateLimitConfig{
            .tokens_per_second = 100.0,
            .burst_capacity = 2.0
        },
        t0
    };

    require(bucket.try_acquire(2.0, t0),
            "Consume all initial capacity");

    require_equal(
        bucket.retry_after(1.0, t0 + 5ms),
        5ms,
        "After 5ms, 0.5 tokens exist and another 5ms is needed"
    );

    require_equal(
        bucket.retry_after(1.0, t0 + 10ms),
        0ns,
        "After 10ms, one full token must be available"
    );
}

void test_retry_after_for_impossible_cost_is_max() {
    Bucket bucket{
        RateLimitConfig{
            .tokens_per_second = 100.0,
            .burst_capacity = 3.0
        },
        t0
    };

    require_equal(
        bucket.retry_after(3.1, t0),
        std::chrono::nanoseconds::max(),
        "Cost larger than capacity must have no finite retry time"
    );
}

void test_retry_after_does_not_consume_tokens() {
    Bucket bucket{
        RateLimitConfig{
            .tokens_per_second = 10.0,
            .burst_capacity = 2.0
        },
        t0
    };

    require_equal(
        bucket.retry_after(2.0, t0),
        0ns,
        "A full bucket can service a capacity-sized request immediately"
    );

    require(bucket.try_acquire(2.0, t0),
            "Calling retry_after must not spend tokens");
}

void test_constructor_rejects_invalid_rate() {
    require_throws_invalid_argument(
        [] {
            Bucket{
                RateLimitConfig{
                    .tokens_per_second = 0.0,
                    .burst_capacity = 1.0
                },
                t0
            };
        },
        "Zero refill rate must throw"
    );

    require_throws_invalid_argument(
        [] {
            Bucket{
                RateLimitConfig{
                    .tokens_per_second = -1.0,
                    .burst_capacity = 1.0
                },
                t0
            };
        },
        "Negative refill rate must throw"
    );
}

void test_constructor_rejects_invalid_capacity() {
    require_throws_invalid_argument(
        [] {
            Bucket{
                RateLimitConfig{
                    .tokens_per_second = 1.0,
                    .burst_capacity = 0.0
                },
                t0
            };
        },
        "Zero capacity must throw"
    );

    require_throws_invalid_argument(
        [] {
            Bucket{
                RateLimitConfig{
                    .tokens_per_second = 1.0,
                    .burst_capacity = -1.0
                },
                t0
            };
        },
        "Negative capacity must throw"
    );
}

} // namespace

int main() {
    test_constructor_starts_full();
    test_exact_capacity_can_be_consumed();
    test_request_larger_than_capacity_is_always_rejected();
    test_zero_and_negative_cost_are_rejected_without_consuming_tokens();

    test_no_refill_without_elapsed_time();
    test_full_token_refill();
    test_partial_refill_accumulates_fractional_tokens();
    test_refill_is_capped_at_capacity();
    test_cost_can_be_fractional();
    test_refill_after_failed_request_is_retained();
    test_past_time_does_not_refill();

    test_retry_after_is_zero_when_request_is_immediately_possible();
    test_retry_after_when_bucket_is_empty();
    test_retry_after_accounts_for_partial_tokens();
    test_retry_after_for_impossible_cost_is_max();
    test_retry_after_does_not_consume_tokens();

    test_constructor_rejects_invalid_rate();
    test_constructor_rejects_invalid_capacity();

    std::cout << "All TokenBucket tests passed.\n";
}