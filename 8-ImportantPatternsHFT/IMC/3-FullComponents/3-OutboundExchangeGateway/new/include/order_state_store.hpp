#pragma once
// ---------------------------------------------------------------------------
// order_state_store.hpp
//
// SPECIAL EXPLANATION (see accompanying guide for full prose):
//
// OrderStateStore is the gateway's local source of truth for what it
// believes is true about each order IT sent through THIS session. It is:
//   - NOT a firm-wide OMS or execution database.
//   - NOT a source of truth about fills for accounting/PnL.
//   - the only thing allowed to answer "can I legally send this command?"
//     and the only thing mutated by exchange acknowledgements/rejects/fills.
//
// Two enums instead of one: PendingAction tracks "what did we just ask the
// exchange to do" separately from ExchangeOrderStatus ("what does the
// exchange currently say about the order"). A single combined enum explodes
// combinatorially (e.g. "Live-with-cancel-in-flight",
// "PartiallyFilled-with-replace-in-flight", ...). Two orthogonal enums keep
// every combination representable without special-casing.
// ---------------------------------------------------------------------------
#include "order_command.hpp"
#include "types.hpp"
#include <cstdint>
#include <optional>
#include <unordered_map>

namespace gw {

enum class ExchangeOrderStatus : std::uint8_t {
    Unknown,          // Not yet acknowledged, or state lost (pre-recovery)
    Pending,          // Locally created, not yet confirmed live by exchange
    Live,             // Exchange confirmed resting/working
    PartiallyFilled,
    Filled,
    Cancelled,
    Rejected,
    Expired
};

[[nodiscard]] constexpr bool isTerminal(ExchangeOrderStatus status) noexcept {
    return status == ExchangeOrderStatus::Filled ||
           status == ExchangeOrderStatus::Cancelled ||
           status == ExchangeOrderStatus::Rejected ||
           status == ExchangeOrderStatus::Expired;
}

enum class PendingAction : std::uint8_t {
    None,     // No outstanding request in flight for this order
    New,      // NewOrder sent, awaiting ack/reject
    Replace,  // Replace sent, awaiting confirm/reject
    Cancel    // Cancel sent, awaiting confirm/reject
};

struct OrderRecord {
    ClientOrderId       client_order_id{0};
    ExchangeOrderId     exchange_order_id{0};
    InstrumentId        instrument_id{0};
    Side                side{Side::Buy};
    PriceTicks          price{0};
    Quantity            original_quantity{0};
    Quantity            leaves_quantity{0};   // Remaining unfilled quantity
    Quantity            cum_quantity{0};      // Cumulative filled quantity

    ExchangeOrderStatus status{ExchangeOrderStatus::Pending};
    PendingAction       pending_action{PendingAction::New};

    RequestId    last_request_id{0};
    std::uint64_t last_outbound_sequence{0};
    std::uint64_t last_inbound_sequence{0};
    std::uint32_t version{0}; // Bumped on every mutation; useful for optimistic checks/logging
};

class OrderStateStore {
public:
    // Called by ExchangeSession/OutboundScheduler before allowing a command
    // to proceed. Encodes the legal-transition rules, e.g.:
    //   - Cancel/Replace require a known, non-terminal order.
    //   - A second Cancel is refused while one is already in flight, unless
    //     the protocol/recovery policy explicitly allows retransmission.
    [[nodiscard]] bool canSend(const OrderCommand& command) const {
        switch (command.kind) {
            case CommandKind::NewOrder:
                return by_client_id_.find(command.clientOrderId()) == by_client_id_.end();
            case CommandKind::Cancel:
            case CommandKind::Replace: {
                const auto* record = find(command.clientOrderId());
                if (!record) return false;
                if (isTerminal(record->status)) return false;
                if (command.kind == CommandKind::Cancel && record->pending_action == PendingAction::Cancel) {
                    return false; // already cancelling
                }
                return true;
            }
            default:
                return true; // Session-level traffic governed by SessionStateMachine, not here
        }
    }

    // Local acceptance, before anything touches the wire (queued in scheduler).
    void onAcceptedLocally(const OrderCommand& command) {
        if (command.kind != CommandKind::NewOrder) return;
        const auto& request = std::get<NewOrderRequest>(command.payload);
        OrderRecord record{};
        record.client_order_id   = request.client_order_id;
        record.instrument_id     = request.instrument_id;
        record.side              = request.side;
        record.price             = request.price;
        record.original_quantity = request.quantity;
        record.leaves_quantity   = request.quantity;
        record.status            = ExchangeOrderStatus::Pending;
        record.pending_action    = PendingAction::New;
        record.last_request_id   = command.request_id;
        by_client_id_.emplace(record.client_order_id, record);
    }

    // Called once the command has actually been handed to the transport and
    // been assigned a sequence number -- this is the "committed to wire" edge.
    void onCommittedToWire(const OrderCommand& command, std::uint64_t outbound_sequence) {
        auto* record = find(command.clientOrderId());
        if (!record) return;
        record->last_outbound_sequence = outbound_sequence;
        record->pending_action = command.kind == CommandKind::Cancel  ? PendingAction::Cancel
                                : command.kind == CommandKind::Replace ? PendingAction::Replace
                                                                        : PendingAction::New;
        record->last_request_id = command.request_id;
        ++record->version;
    }

    // True once a command for this order has actually been transmitted.
    // While false, a Cancel for the order can be resolved entirely locally
    // (drop the queued NewOrder) instead of spending an exchange round trip.
    // last_outbound_sequence == 0 is the sentinel: SequenceNumberManager
    // allocates from 1, so 0 can never be a real transmitted sequence.
    [[nodiscard]] bool hasReachedWire(ClientOrderId client_order_id) const noexcept {
        const auto* record = find(client_order_id);
        return record != nullptr && record->last_outbound_sequence != 0;
    }

    // Drops an order that was annihilated before transmission (the queued
    // NewOrder was tombstoned by a Cancel). Refuses if anything for this
    // order already reached the wire, because the exchange may be working it
    // and a reply is still owed to us.
    [[nodiscard]] bool forgetLocally(ClientOrderId client_order_id) {
        const auto* record = find(client_order_id);
        if (!record || record->last_outbound_sequence != 0) return false;
        if (record->exchange_order_id != 0) by_exchange_id_.erase(record->exchange_order_id);
        by_client_id_.erase(client_order_id);
        return true;
    }

    void onExchangeAck(ClientOrderId client_order_id, ExchangeOrderId exchange_order_id,
                        std::uint64_t inbound_sequence) {
        auto* record = find(client_order_id);
        if (!record) return;
        if (isTerminal(record->status)) { ++anomaly_count_; return; } // late/duplicate ack
        record->exchange_order_id = exchange_order_id;
        record->status = ExchangeOrderStatus::Live;
        record->pending_action = PendingAction::None;
        record->last_inbound_sequence = inbound_sequence;
        // The exchange id does not exist until this moment, which is why the
        // primary key is OURS and this index is secondary and lazily filled.
        // This is the only place that writes it.
        by_exchange_id_[exchange_order_id] = client_order_id;
        ++record->version;
    }

    void onExchangeReject(ClientOrderId client_order_id, RequestId request_id,
                           std::uint64_t inbound_sequence) {
        auto* record = find(client_order_id);
        if (!record) return;
        if (isTerminal(record->status)) { ++anomaly_count_; return; }
        record->last_request_id = request_id;
        // A reject on a pending New terminates the order; a reject on a
        // pending Cancel/Replace leaves the underlying order live -- a reject
        // answers the in-flight REQUEST, not the order itself. Treating a
        // rejected cancel as a dead order would make us believe we are flat
        // while still holding a live order.
        if (record->pending_action == PendingAction::New) {
            record->status = ExchangeOrderStatus::Rejected;
            record->leaves_quantity = 0; // nothing is working: keep exposure honest
        }
        record->pending_action = PendingAction::None;
        record->last_inbound_sequence = inbound_sequence;
        ++record->version;
    }

    void onExecution(ClientOrderId client_order_id, Quantity last_quantity, Quantity leaves_quantity,
                      std::uint64_t inbound_sequence) {
        auto* record = find(client_order_id);
        if (!record) return;
        // Terminal states are absorbing: a late or duplicated execution report
        // must not re-accumulate cum_quantity. Refuse the mutation, but still
        // count it -- "I will not corrupt my state" and "something impossible
        // happened" are two separate duties.
        if (isTerminal(record->status)) { ++anomaly_count_; return; }
        record->cum_quantity += last_quantity;   // incremental: accumulate, never assign
        record->leaves_quantity = leaves_quantity;
        record->status = (leaves_quantity == 0) ? ExchangeOrderStatus::Filled
                                                  : ExchangeOrderStatus::PartiallyFilled;
        record->last_inbound_sequence = inbound_sequence;
        ++record->version;
        // The redundant third quantity field earns its keep here: cross-check
        // the exchange's arithmetic against our own at the point of
        // application, instead of discovering a break at end of day.
        if (record->cum_quantity + record->leaves_quantity != record->original_quantity) {
            ++anomaly_count_;
        }
    }

    void onCancelConfirmed(ClientOrderId client_order_id, std::uint64_t inbound_sequence) {
        auto* record = find(client_order_id);
        if (!record) return;
        // THE CENTRAL RACE: a fill can cross our cancel. If the order already
        // filled, this confirmation refers to an order that no longer exists,
        // and writing Cancelled here would report a real executed trade as a
        // cancellation. isTerminal() rather than a bespoke `== Filled` check
        // also covers a late duplicate cancel and a cancel landing after an
        // Expired or Rejected.
        if (isTerminal(record->status)) { ++anomaly_count_; return; }
        record->status = ExchangeOrderStatus::Cancelled;
        record->pending_action = PendingAction::None;
        record->leaves_quantity = 0; // nothing is working any more
        record->last_inbound_sequence = inbound_sequence;
        ++record->version;
    }

    // Some inbound messages identify an order ONLY by the exchange's own id:
    // unsolicited cancels (end of session, risk trip), mass-cancel
    // confirmations, or reports arriving after a reconnect. The secondary
    // index is what makes them attributable at all.
    [[nodiscard]] std::optional<ClientOrderId> resolveExchangeId(ExchangeOrderId exchange_order_id) const {
        auto it = by_exchange_id_.find(exchange_order_id);
        if (it == by_exchange_id_.end()) return std::nullopt;
        return it->second;
    }

    // Routes an exchange-id-only cancel back through the client-id path.
    // Returns false if the id was never acknowledged to us, in which case the
    // message is unattributable and must be escalated rather than dropped.
    [[nodiscard]] bool onUnsolicitedCancel(ExchangeOrderId exchange_order_id,
                                            std::uint64_t inbound_sequence) {
        const auto client_order_id = resolveExchangeId(exchange_order_id);
        if (!client_order_id) { ++anomaly_count_; return false; }
        onCancelConfirmed(*client_order_id, inbound_sequence);
        return true;
    }

    // Count of impossible-but-observed events: mutations refused because the
    // order was already terminal, quantity arithmetic that did not reconcile,
    // and unattributable exchange ids. Non-zero is an operational signal.
    [[nodiscard]] std::size_t anomalyCount() const noexcept { return anomaly_count_; }

    [[nodiscard]] std::size_t size() const noexcept { return by_client_id_.size(); }

    [[nodiscard]] const OrderRecord* find(ClientOrderId client_order_id) const noexcept {
        auto it = by_client_id_.find(client_order_id);
        return it == by_client_id_.end() ? nullptr : &it->second;
    }
    [[nodiscard]] OrderRecord* find(ClientOrderId client_order_id) noexcept {
        auto it = by_client_id_.find(client_order_id);
        return it == by_client_id_.end() ? nullptr : &it->second;
    }

private:
    // Primary key is OUR id: the record must exist before the exchange has
    // ever heard of the order. The exchange-id map is therefore secondary.
    std::unordered_map<ClientOrderId, OrderRecord> by_client_id_;
    std::unordered_map<ExchangeOrderId, ClientOrderId> by_exchange_id_;
    std::size_t anomaly_count_{0};
};

} // namespace gw
