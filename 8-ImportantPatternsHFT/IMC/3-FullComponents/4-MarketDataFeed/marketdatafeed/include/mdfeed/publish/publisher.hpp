// =============================================================================
// mdfeed/publish/publisher.hpp
//
// PURPOSE
//   The downstream publication boundary: the interface the feed handler calls when
//   local market state changes, plus a fan-out helper.
//
// RESPONSIBILITY BOUNDARY
//   Delivery of already-built, owning event values. A publisher does not query the
//   book, does not decode, and must not call back into the feed handler.
//
// OWNERSHIP
//   Events are passed as `const T&`. The publisher may read them during the call;
//   if it wants to keep one, it must COPY it (see RecordingPublisher). Rationale
//   for const-reference rather than by value: TopOfBook is 56 bytes and
//   DepthSnapshot is a few hundred, so passing by value would copy on every call
//   even for consumers that only read one field. Rationale for not passing a
//   pointer into the book: the book mutates immediately after the call returns.
//
//   Nothing in this interface exposes book internals. That is the whole point of
//   the boundary: a consumer cannot accidentally hold a reference to a price level
//   that the next packet erases.
//
// CONCURRENCY MODEL
//   Called synchronously on the feed thread. A publisher implementation is
//   therefore *on the hot path* and must not block, allocate, lock or do I/O. A
//   consumer that needs to do any of those must hand the event to its own thread —
//   which is what the SPSC ring in spsc_ring.hpp is for.
//
// HOT-PATH STATUS
//   Hot: one virtual call per event. Acceptable and easy to remove later (template
//   the handler on the publisher type, or make the sink a `std::function`-free
//   compile-time list).
//
// ALLOCATION BEHAVIOUR
//   The interface never allocates. FanoutPublisher is fixed-capacity.
//
// KEY INVARIANTS
//   * `noexcept`: an exception escaping a publisher would unwind through the
//     middle of packet application, leaving the pipeline in an unknown state.
//     Consumers must handle their own failures.
//   * The feed handler publishes the BookUpdate for an event only after the book
//     mutation succeeded, so a consumer never sees an event that was rejected.
//
// EVENT ROUTER vs DISRUPTOR vs QUEUE — these are three different things and
// conflating them is a common interview error:
//   * An event *router* is a RESPONSIBILITY: given an event, decide which
//     consumers should receive it (by instrument, by subscription, by class of
//     event). FanoutPublisher below is the simplest possible router: "everyone
//     gets everything".
//   * A *queue* (e.g. an SPSC ring buffer) is a MECHANISM for moving an event
//     between threads with a defined ownership handover.
//   * The *Disruptor* is a specific IMPLEMENTATION TECHNIQUE: a preallocated ring
//     of slots plus published sequence numbers, allowing multiple consumers to read
//     the same slot with no copying and no per-consumer queue. It is one way to
//     build a router, not a synonym for one.
//   This project uses direct synchronous dispatch as the default because with one
//   consumer it is the lowest-latency option available: no queue, no handover, no
//   second cache line touched. The ring buffer exists as an opt-in for the case
//   where a consumer genuinely needs its own thread.
//
// DESIGN ALTERNATIVES
//   * `std::function<void(const TopOfBook&)>` callbacks: flexible, but may allocate
//     and defeats inlining. Rejected for a hot path.
//   * Template policy sink: zero-cost, chosen against for compile-time reasons but
//     the recommended production evolution.
// =============================================================================
#pragma once

#include <array>
#include <cstddef>

#include "mdfeed/publish/market_data_events.hpp"

namespace mdfeed::publish {

class MarketDataPublisher {
public:
    MarketDataPublisher() = default;
    MarketDataPublisher(const MarketDataPublisher&) = delete;
    MarketDataPublisher& operator=(const MarketDataPublisher&) = delete;
    virtual ~MarketDataPublisher() = default;

    virtual void on_top_of_book(const TopOfBook& tob) noexcept = 0;
    virtual void on_depth(const DepthSnapshot& depth) noexcept = 0;
    virtual void on_book_update(const BookUpdate& update) noexcept = 0;
};

// Discards everything. Useful for benchmarking the pipeline without a consumer
// and as a default sink.
class NullPublisher final : public MarketDataPublisher {
public:
    void on_top_of_book(const TopOfBook&) noexcept override {}
    void on_depth(const DepthSnapshot&) noexcept override {}
    void on_book_update(const BookUpdate&) noexcept override {}
};

// The minimal event router: a fixed-capacity list of non-owning subscribers.
// Fixed capacity, because a router that allocates while routing is a latency bug,
// and non-owning, because the subscribers outlive the router in every sane wiring.
class FanoutPublisher final : public MarketDataPublisher {
public:
    static constexpr std::size_t kMaxSubscribers = 8;

    [[nodiscard]] bool subscribe(MarketDataPublisher* sink) noexcept {
        if (sink == nullptr || count_ >= kMaxSubscribers) {
            return false;
        }
        sinks_[count_++] = sink;
        return true;
    }

    void on_top_of_book(const TopOfBook& tob) noexcept override {
        for (std::size_t i = 0; i < count_; ++i) {
            sinks_[i]->on_top_of_book(tob);
        }
    }
    void on_depth(const DepthSnapshot& depth) noexcept override {
        for (std::size_t i = 0; i < count_; ++i) {
            sinks_[i]->on_depth(depth);
        }
    }
    void on_book_update(const BookUpdate& update) noexcept override {
        for (std::size_t i = 0; i < count_; ++i) {
            sinks_[i]->on_book_update(update);
        }
    }

    [[nodiscard]] std::size_t subscribers() const noexcept { return count_; }

private:
    std::array<MarketDataPublisher*, kMaxSubscribers> sinks_{};
    std::size_t count_{0};
};

}  // namespace mdfeed::publish
