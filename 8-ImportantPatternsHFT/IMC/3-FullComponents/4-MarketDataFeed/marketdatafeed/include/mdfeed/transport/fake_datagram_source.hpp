// =============================================================================
// mdfeed/transport/fake_datagram_source.hpp
//
// PURPOSE
//   Deterministic in-memory DatagramSource: a scripted queue of byte buffers.
//   It is the workhorse of the test suite and of the demo, and it is how loss,
//   duplication and reordering are injected without a network.
//
// RESPONSIBILITY BOUNDARY
//   Replay of pre-built datagrams in a fixed order, with a synthetic receive
//   timestamp that advances by a configurable step so latency plumbing can be
//   exercised deterministically.
//
// OWNERSHIP
//   Owns every queued datagram (each is copied into a std::vector<std::byte> at
//   push time). `next()` returns a view into the currently-served element, which
//   stays alive for the lifetime of the source — stricter than the interface
//   requires, which is fine: a fake may be more generous than the contract, never
//   less. Tests must still not rely on that, because the Linux adapter is not.
//
// CONCURRENCY MODEL
//   Single-threaded.
//
// HOT-PATH STATUS
//   Test/demo only. Allocation at push time is deliberate and irrelevant.
//
// ALLOCATION BEHAVIOUR
//   Allocates on push (setup), never on next() (replay).
//
// KEY INVARIANTS
//   * Replay order equals push order, always. Determinism is the whole point:
//     a failing book test must fail identically on every machine and every run.
//
// DESIGN ALTERNATIVES
//   * Reading a pcap file: closer to production capture-replay workflows and
//     worth building for soak testing. Rejected for the reference tests because
//     a fixture file hides the scenario from the reader of the test.
// =============================================================================
#pragma once

#include <cstddef>
#include <span>
#include <utility>
#include <vector>

#include "mdfeed/transport/datagram_source.hpp"

namespace mdfeed::transport {

class FakeDatagramSource final : public DatagramSource {
public:
    explicit FakeDatagramSource(ChannelId channel = 1, Timestamp start_time = 1'000'000,
                                Timestamp step = 1'000) noexcept
        : channel_(channel), now_(start_time), step_(step) {}

    // Copies the datagram into the queue. `bytes` is a view: taking it by value
    // is correct (pointer+size) and the copy into the queue is what gives the
    // fake its ownership.
    void push(std::span<const std::byte> bytes) {
        queue_.emplace_back(bytes.begin(), bytes.end());
    }

    // Rvalue overload: the caller already has an owning buffer and does not want
    // it any more, so move instead of copying. `std::move` here is meaningful —
    // it transfers a heap allocation. Contrast with the span overload above,
    // where moving a pointer+size pair would buy nothing.
    void push(std::vector<std::byte>&& bytes) { queue_.emplace_back(std::move(bytes)); }

    // Convenience for loss/duplication scenarios: queue the same datagram twice.
    void push_duplicate_of_last() {
        if (!queue_.empty()) {
            queue_.push_back(queue_.back());
        }
    }

    [[nodiscard]] bool next(std::span<const std::byte>& out, DatagramMetadata& meta) noexcept override {
        if (cursor_ >= queue_.size()) {
            return false;
        }
        const std::vector<std::byte>& d = queue_[cursor_++];
        out = std::span<const std::byte>(d.data(), d.size());
        now_ += step_;
        meta.receive_timestamp = now_;
        meta.channel = channel_;
        meta.hardware_timestamp = false;
        return true;
    }

    [[nodiscard]] std::size_t remaining() const noexcept { return queue_.size() - cursor_; }
    [[nodiscard]] std::size_t size() const noexcept { return queue_.size(); }
    void rewind() noexcept { cursor_ = 0; }
    void clear() noexcept {
        queue_.clear();
        cursor_ = 0;
    }

private:
    std::vector<std::vector<std::byte>> queue_;
    std::size_t cursor_{0};
    ChannelId channel_;
    Timestamp now_;
    Timestamp step_;
};

}  // namespace mdfeed::transport
