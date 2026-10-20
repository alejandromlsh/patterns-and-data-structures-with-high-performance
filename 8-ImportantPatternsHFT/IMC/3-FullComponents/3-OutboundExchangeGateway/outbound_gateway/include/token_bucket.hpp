#pragma once
// ---------------------------------------------------------------------------
// token_bucket.hpp
//
// TokenBucket answers exactly two questions, deterministically and without
// reading the clock internally (the caller always passes `now`, which makes
// it trivially unit-testable with a fake clock):
//
//   tryAcquire(cost, now) -> may I send `cost` credits worth of message now?
//   retryAfter(cost, now) -> if not, how long until I could?
//
// Kept as a fixed-point integer "credits" model instead of double: exchange
// throttle rules are almost always expressible as "N messages per T", and
// integer arithmetic avoids floating point drift over long-running sessions.
// ---------------------------------------------------------------------------
#include "types.hpp"
#include <algorithm>
#include <chrono>
#include <cstdint>

namespace gw {

using Credits = std::uint64_t;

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
        // Project availability forward without mutating state.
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
            return std::chrono::nanoseconds::max(); // never refills: policy misconfigured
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

} // namespace gw
