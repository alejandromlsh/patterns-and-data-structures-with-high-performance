// =============================================================================
// mdfeed/src/sequence/sequence_tracker.cpp — see header for the contract.
// =============================================================================
#include "mdfeed/sequence/sequence_tracker.hpp"

namespace mdfeed::sequence {

Status SequenceTracker::observe(ChannelId channel, SeqNum sequence, std::uint16_t message_count,
                                SequenceObservation& out) noexcept {
    if (channel >= channels_.size()) {
        return Status::ChannelOutOfRange;
    }
    ChannelStats& c = channels_[channel];
    ++c.packets;

    out.received = sequence;
    out.expected = c.next_expected;
    out.missing = 0;

    if (!c.initialised) {
        // First packet on this channel defines the origin. A stricter production
        // policy is "do not adopt an origin from the incremental feed; require a
        // snapshot first", because adopting mid-stream means the book starts with
        // whatever resting orders happened to be added after we joined. Both
        // behaviours are legitimate; this one keeps the reference design runnable
        // from an incremental-only capture.
        c.initialised = true;
        c.next_expected = sequence + message_count;
        ++c.in_order;
        out.outcome = SequenceOutcome::FirstPacket;
        out.expected = sequence;
        return Status::Ok;
    }

    if (sequence == c.next_expected) {
        c.next_expected = sequence + message_count;
        ++c.in_order;
        out.outcome = SequenceOutcome::InOrder;
        return Status::Ok;
    }

    if (sequence < c.next_expected) {
        // Either a genuine duplicate (redundant A/B feed) or a late retransmission.
        // A partially-overlapping packet is also treated as a duplicate: applying
        // only its tail would require message-level sequencing, which this protocol
        // does not provide, and applying all of it would double-count.
        ++c.duplicates;
        out.outcome = SequenceOutcome::Duplicate;
        return Status::Ok;
    }

    // sequence > next_expected: packets are missing.
    ++c.gaps;
    out.missing = sequence - c.next_expected;
    c.missing_total += out.missing;
    out.outcome = SequenceOutcome::Gap;
    // Deliberately do NOT advance next_expected here. The recovery controller
    // decides whether to jump forward (accept the loss) or to recover the hole;
    // silently advancing would hide the gap from that decision.
    return Status::Ok;
}

Status SequenceTracker::resynchronise(ChannelId channel, SeqNum next_expected) noexcept {
    if (channel >= channels_.size()) {
        return Status::ChannelOutOfRange;
    }
    ChannelStats& c = channels_[channel];
    c.initialised = true;
    c.next_expected = next_expected;
    return Status::Ok;
}

}  // namespace mdfeed::sequence
