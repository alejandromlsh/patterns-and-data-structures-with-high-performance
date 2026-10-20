// =============================================================================
// mdfeed/core/clock.hpp
//
// PURPOSE
//   A minimal clock seam so that latency instrumentation and recovery timeouts
//   can be driven deterministically from tests.
//
// RESPONSIBILITY BOUNDARY
//   Supplies "now" in nanoseconds. It does not measure, aggregate or report
//   latency; metrics/counters.hpp does that.
//
// OWNERSHIP
//   The pipeline holds a non-owning `const Clock*`/reference supplied by the
//   caller. Lifetime of the clock must exceed the lifetime of the pipeline —
//   in practice both are stack objects in main()/tests, in the same scope.
//
// CONCURRENCY MODEL
//   SteadyClock::now_nanos() is thread-safe and lock-free. ManualClock is
//   single-threaded by design: tests drive it explicitly.
//
// HOT-PATH STATUS
//   Warm. A virtual call per *batch* (not per message) is acceptable; a virtual
//   call per message on a real receive loop would not be, which is why the
//   production evolution described in DESIGN_GUIDE.md replaces this seam with
//   a template parameter or with NIC hardware timestamps carried in the
//   datagram metadata.
//
// ALLOCATION BEHAVIOUR
//   None.
//
// KEY INVARIANTS
//   * now_nanos() is monotonically non-decreasing for both implementations.
//
// DESIGN ALTERNATIVES
//   * `template <class ClockT>` on the pipeline: zero-overhead, but templates
//     leak into every header and slow compilation. Chosen against for clarity.
//   * rdtsc/TSC counters: what a production feed actually uses for intra-host
//     latency histograms, because it costs ~20 cycles versus ~25ns for
//     clock_gettime. Documented, not implemented, since it needs calibration
//     and invariant-TSC checks that add no interview value.
// =============================================================================
#pragma once

#include <chrono>

#include "mdfeed/core/types.hpp"

namespace mdfeed {

class Clock {
public:
    Clock() = default;
    Clock(const Clock&) = delete;
    Clock& operator=(const Clock&) = delete;
    virtual ~Clock() = default;

    [[nodiscard]] virtual Timestamp now_nanos() const noexcept = 0;
};

class SteadyClock final : public Clock {
public:
    [[nodiscard]] Timestamp now_nanos() const noexcept override {
        const auto d = std::chrono::steady_clock::now().time_since_epoch();
        return std::chrono::duration_cast<std::chrono::nanoseconds>(d).count();
    }
};

// Test double: time only advances when a test says so, which makes every
// timeout-driven recovery transition reproducible.
class ManualClock final : public Clock {
public:
    explicit ManualClock(Timestamp start = 0) noexcept : now_(start) {}

    [[nodiscard]] Timestamp now_nanos() const noexcept override { return now_; }

    void advance(Timestamp delta) noexcept { now_ += delta; }
    void set(Timestamp t) noexcept { now_ = t; }

private:
    Timestamp now_;
};

}  // namespace mdfeed
