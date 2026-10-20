// =============================================================================
// mdfeed/sequence/sequence_tracker.hpp
//
// PURPOSE
//   Decides, per channel, whether an arriving packet is the next expected one, a
//   duplicate/old one, or evidence of a gap. This is the component that turns an
//   unreliable UDP stream into a statement about local state validity.
//
// RESPONSIBILITY BOUNDARY
//   Pure sequence arithmetic and counters. It does NOT decide policy: it never
//   halts the book, never requests recovery, never drops anything. Those are the
//   pipeline's and the recovery controller's jobs. Keeping the arithmetic separate
//   is what makes gap handling unit-testable in ten lines.
//
// OWNERSHIP
//   Owns a small fixed-size array of per-channel state. No references escape.
//
// CONCURRENCY MODEL
//   One tracker instance per feed thread. If two threads consumed the same
//   channel (e.g. an A and a B receiver on separate cores) they must either share
//   one tracker under a lock — unacceptable on the hot path — or, as this design
//   recommends, both feed a single owning thread that arbitrates. Redundant-feed
//   arbitration falls out for free: point both physical feeds at the same logical
//   channel and the second copy of every packet is reported as Duplicate.
//
// HOT-PATH STATUS
//   Hot: one call per datagram. Branch-light, no allocation, no virtual calls.
//
// ALLOCATION BEHAVIOUR
//   One allocation at construction for the channel array.
//
// KEY INVARIANTS
//   * A packet header carries the sequence number of its FIRST message and a
//     message count, so the packet covers [seq, seq + count - 1] and the next
//     expected value is seq + count. Modelling packet sequence numbers as
//     "one per message" is the most common sequencing mistake, because it makes
//     gap sizes wrong whenever a packet carries more than one message.
//   * A packet with count == 0 (heartbeat) consumes no sequence space.
//   * received == expected                 -> InOrder      (safe to apply)
//   * received <  expected                 -> Duplicate    (must NOT be applied)
//   * received >  expected                 -> Gap of (received - expected)
//   * Applying a duplicate would double-count quantity and corrupt the book, so
//     duplicate suppression is a correctness requirement, not an optimisation.
//
// DESIGN ALTERNATIVES
//   * Buffering out-of-order packets and applying them once the hole fills:
//     correct and used by real feed handlers, at the cost of a reorder buffer and
//     of unbounded worst-case latency. Deliberately not the default here; the
//     reference design halts and recovers instead, which is simpler to prove
//     correct and is what many venues' own guidance recommends.
//   * Per-instrument sequence numbers instead of per-channel: some venues do this;
//     it isolates gaps to one instrument but multiplies the amount of state.
//   * 32-bit sequence numbers with wrap handling: real, and a good interview
//     follow-up question; 64-bit avoids the whole issue for a session-length feed.
// =============================================================================
#pragma once

#include <cstdint>
#include <vector>

#include "mdfeed/core/status.hpp"
#include "mdfeed/core/types.hpp"

namespace mdfeed::sequence {

enum class SequenceOutcome : std::uint8_t {
    FirstPacket,  // channel had no prior state; sequence adopted as the origin
    InOrder,
    Duplicate,  // already seen, or entirely below the expected value
    Gap,        // one or more packets were lost or reordered ahead
};

[[nodiscard]] constexpr const char* to_string(SequenceOutcome o) noexcept {
    switch (o) {
        case SequenceOutcome::FirstPacket: return "FirstPacket";
        case SequenceOutcome::InOrder: return "InOrder";
        case SequenceOutcome::Duplicate: return "Duplicate";
        case SequenceOutcome::Gap: return "Gap";
    }
    return "Unknown";
}

struct SequenceObservation {
    SequenceOutcome outcome{SequenceOutcome::FirstPacket};
    SeqNum expected{0};
    SeqNum received{0};
    // Number of sequence numbers missing when outcome == Gap; 0 otherwise.
    std::uint64_t missing{0};
};

struct ChannelStats {
    SeqNum next_expected{0};
    bool initialised{false};
    std::uint64_t packets{0};
    std::uint64_t in_order{0};
    std::uint64_t duplicates{0};
    std::uint64_t gaps{0};
    std::uint64_t missing_total{0};
};

class SequenceTracker {
public:
    explicit SequenceTracker(std::size_t max_channels = 8) : channels_(max_channels) {}

    // `out` is an out-parameter so the hot path returns a Status by value and
    // never allocates. Status::ChannelOutOfRange when the channel id exceeds the
    // configured capacity — a configuration error, surfaced rather than ignored.
    [[nodiscard]] Status observe(ChannelId channel, SeqNum sequence, std::uint16_t message_count,
                                 SequenceObservation& out) noexcept;

    // Forces the expected value, used after a snapshot establishes a known state.
    [[nodiscard]] Status resynchronise(ChannelId channel, SeqNum next_expected) noexcept;

    [[nodiscard]] const ChannelStats* stats(ChannelId channel) const noexcept {
        return channel < channels_.size() ? &channels_[channel] : nullptr;
    }

    [[nodiscard]] std::size_t max_channels() const noexcept { return channels_.size(); }

private:
    std::vector<ChannelStats> channels_;
};

}  // namespace mdfeed::sequence
