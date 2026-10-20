#pragma once
// ---------------------------------------------------------------------------
// journal_and_recovery.hpp
//
// Journal:        durable append-only record of what was sent/received and
//                 how sequence numbers progressed.
// Recovery:       reconstruct local state after a restart/disconnect,
//                 replay outbound data if the protocol requires it, restore
//                 sequence counters.
// Reconciliation: query or consume exchange-reported status to determine
//                 what the exchange actually believes about live orders,
//                 then repair local divergence.
//
// Why they're separate: a socket write succeeding proves nothing about
// exchange acceptance. After a disconnect, an outbound message may have
// been (1) never sent, (2) accepted by the OS but not the exchange,
// (3) received by the exchange but its ack was lost in transit, or
// (4) fully processed and even filled before reconnect. A production
// gateway needs an exchange-specific recovery/reconciliation procedure
// instead of blindly resending every "unacknowledged" order.
// ---------------------------------------------------------------------------
#include "message_encoder.hpp"
#include "sequence_number_manager.hpp"
#include "types.hpp"
#include <cstddef>
#include <cstdint>
#include <span>
#include <utility>
#include <vector>

namespace gw {

enum class JournalRecordType : std::uint8_t {
    OutboundCommitted,
    InboundReceived,
    SequenceSnapshotRecord,
    SessionTransition
};

struct JournalRecord {
    JournalRecordType type;
    std::uint64_t outbound_sequence{0};
    std::uint64_t inbound_sequence{0};
    TimePoint timestamp{};
    // Fixed-size payload, or an offset into a durable byte log, in a real
    // implementation. Omitted here for brevity.
};

class OutboundJournal {
public:
    virtual ~OutboundJournal() = default;
    virtual void appendOutbound(std::uint64_t sequence, const EncodedMessage& message) = 0;
    virtual void appendInbound(std::uint64_t sequence, std::span<const std::byte> message) = 0;
    virtual void persistSequence(SequenceSnapshot snapshot) = 0;
    virtual void flush() = 0;
};

// In a 2-hour interview: implement this, not a durable file-backed journal.
class InMemoryJournal final : public OutboundJournal {
public:
    void appendOutbound(std::uint64_t sequence, const EncodedMessage& message) override {
        outbound_.push_back({sequence, message});
    }
    void appendInbound(std::uint64_t sequence, std::span<const std::byte> /*message*/) override {
        inbound_sequences_.push_back(sequence);
    }
    void persistSequence(SequenceSnapshot snapshot) override { last_snapshot_ = snapshot; }
    void flush() override {}

    [[nodiscard]] std::size_t outboundCount() const noexcept { return outbound_.size(); }
    [[nodiscard]] SequenceSnapshot lastSnapshot() const noexcept { return last_snapshot_; }

private:
    std::vector<std::pair<std::uint64_t, EncodedMessage>> outbound_;
    std::vector<std::uint64_t> inbound_sequences_;
    SequenceSnapshot last_snapshot_{};
};

// Sketch only -- explain the shape verbally, do not build a full
// implementation in the interview unless asked. Real reconciliation reacts
// to exchange-specific "open orders" / "order status" query responses.
class ReconciliationEngine {
public:
    void startRecovery() { complete_ = false; }
    void onExchangeOpenOrder(/* decoded open-order snapshot */) { /* update OrderStateStore */ }
    void onExchangeExecution(/* decoded execution report */) { /* update OrderStateStore */ }
    void markComplete() { complete_ = true; }
    [[nodiscard]] bool complete() const noexcept { return complete_; }

private:
    bool complete_{false};
};

} // namespace gw
