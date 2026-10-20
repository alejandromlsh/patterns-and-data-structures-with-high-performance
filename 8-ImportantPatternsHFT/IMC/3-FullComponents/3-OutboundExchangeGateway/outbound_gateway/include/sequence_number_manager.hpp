#pragma once
// ---------------------------------------------------------------------------
// sequence_number_manager.hpp
//
// SPECIAL EXPLANATION:
//
// Real session protocols (FIX's MsgSeqNum is the canonical example) maintain
// two INDEPENDENT counters: one for what we send (outbound) and one for what
// we expect to receive next (inbound). They are not the same sequence space.
//
// The single most important invariant, and a classic interview trap:
//
//     Do NOT allocate/increment the outbound sequence when a command enters
//     the scheduler. Throttling, coalescing, local rejection, or a
//     disconnect can all mean the command is never actually sent -- and an
//     allocated-but-unused sequence number creates a permanent, unrecoverable
//     gap in the outbound stream from the exchange's point of view.
//
// Correct place to allocate: exactly once, at the moment the gateway commits
// to transmitting a specific encoded message --
//     validate -> rate/session eligible -> allocate sequence -> encode
//     -> journal -> hand to transport -> mark sent
//
// The manager itself does not decide protocol recovery (resend vs gap-fill
// vs disconnect) -- it only detects the condition (InOrder / GapDetected /
// DuplicateOrOld) and reports it; SessionStateMachine + a recovery module
// decide what to do about it.
// ---------------------------------------------------------------------------
#include <cstdint>

namespace gw {

struct SequenceSnapshot {
    std::uint64_t next_outbound{1};
    std::uint64_t next_expected_inbound{1};
};

class SequenceNumberManager {
public:
    explicit SequenceNumberManager(SequenceSnapshot initial = {})
        : next_outbound_(initial.next_outbound),
          next_expected_inbound_(initial.next_expected_inbound) {}

    [[nodiscard]] std::uint64_t peekNextOutbound() const noexcept { return next_outbound_; }

    // Call ONLY when this specific outbound message is committed to the
    // session's durable/transport send path -- never earlier.
    std::uint64_t allocateOutbound() noexcept { return next_outbound_++; }

    enum class InboundResult : std::uint8_t { InOrder, GapDetected, DuplicateOrOld };

    [[nodiscard]] InboundResult observeInbound(std::uint64_t received_sequence) noexcept {
        if (received_sequence == next_expected_inbound_) {
            ++next_expected_inbound_;
            return InboundResult::InOrder;
        }
        if (received_sequence > next_expected_inbound_) {
            return InboundResult::GapDetected;
        }
        return InboundResult::DuplicateOrOld;
    }

    [[nodiscard]] std::uint64_t nextExpectedInbound() const noexcept { return next_expected_inbound_; }

    [[nodiscard]] SequenceSnapshot snapshot() const noexcept {
        return SequenceSnapshot{next_outbound_, next_expected_inbound_};
    }

    void restore(SequenceSnapshot snapshot) noexcept {
        next_outbound_ = snapshot.next_outbound;
        next_expected_inbound_ = snapshot.next_expected_inbound;
    }

    void reset(std::uint64_t outbound, std::uint64_t inbound) noexcept {
        next_outbound_ = outbound;
        next_expected_inbound_ = inbound;
    }

private:
    std::uint64_t next_outbound_;
    std::uint64_t next_expected_inbound_;
};

} // namespace gw
