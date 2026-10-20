#pragma once
// ---------------------------------------------------------------------------
// exchange_session.hpp
//
// Single-writer ownership model: many strategy/OMS/risk threads may call
// submit(); exactly one owner thread (whoever drives onInbound/onWritable/
// onTimer) touches SessionStateMachine, OrderStateStore, OutboundScheduler,
// SequenceNumberManager, MessageEncoder and the transport. This removes the
// need for locks around the most correctness-sensitive state in the gateway.
//
// This is the class to put on the whiteboard first: everything else is a
// subordinate component wired in through its constructor.
// ---------------------------------------------------------------------------
#include "backpressure_policy.hpp"
#include "heartbeat_controller.hpp"
#include "hierarchical_rate_policy.hpp"
#include "journal_and_recovery.hpp"
#include "message_encoder.hpp"
#include "order_command.hpp"
#include "order_state_store.hpp"
#include "outbound_scheduler.hpp"
#include "ring_buffer.hpp"
#include "sequence_number_manager.hpp"
#include "session_state_machine.hpp"
#include "transport_writer.hpp"
#include "types.hpp"
#include <cstdint>
#include <optional>

namespace gw {

// Many producers, one consumer (the session owner thread).
using CommandIngress = MpscBoundedRing<OrderCommand, 1 << 14>;

class ExchangeSession {
public:
    struct Config {
        RatePolicyConfig rate_policy{};
        SchedulerCapacity scheduler_capacity{};
        OutboundScheduler::Config scheduler{};
        std::chrono::seconds heartbeat_interval{30};
    };

    ExchangeSession(Config config, ITransportWriter& transport, MessageEncoder& encoder,
                     OutboundJournal& journal, TimePoint now)
        : encoder_(encoder),
          transport_(transport),
          journal_(journal),
          heartbeat_(config.heartbeat_interval, now),
          rate_policy_(config.rate_policy, now),
          backpressure_(config.scheduler_capacity),
          scheduler_(config.scheduler, rate_policy_, backpressure_) {}

    // Thread-safe producer-facing entry point. Never mutates session state
    // directly -- only pushes into the bounded ingress ring.
    [[nodiscard]] bool submit(OrderCommand command) { return ingress_.try_push(std::move(command)); }

    // ---- Inbound events -----------------------------------------------------
    // The protocol-agnostic result of decoding one inbound message. A real
    // decoder is a separate component (the mirror of MessageEncoder); this
    // struct is the hand-off contract, deliberately carrying no wire types.
    struct InboundEvent {
        enum class Kind : std::uint8_t {
            Ack,                // NewOrder acknowledged: order is live
            Reject,             // The in-flight REQUEST was refused
            Execution,          // Full or partial fill
            CancelConfirmed,    // Our cancel was applied
            UnsolicitedCancel,  // Exchange pulled the order; exchange id only
            SessionLevel        // Heartbeat/TestRequest/Logon: no order state
        };

        Kind            kind{Kind::SessionLevel};
        std::uint64_t   inbound_sequence{0};
        ClientOrderId   client_order_id{0};
        ExchangeOrderId exchange_order_id{0};
        RequestId       request_id{0};
        Quantity        last_quantity{0};
        Quantity        leaves_quantity{0};
    };

    // Session-level transitions (connect, logon, logout, recovery complete).
    // Without this the state machine is unreachable from outside and the
    // session could never leave Disconnected.
    void onSessionEvent(SessionEvent event, TimePoint now) {
        state_machine_.onEvent(event);
        if (event == SessionEvent::LogonReceived) {
            // Logon restarts the keep-alive clock in both directions.
            heartbeat_.onInboundActivity(now);
            heartbeat_.onOutboundActivity(now);
        }
    }

    // Everything below is called ONLY by the single owner/event-loop thread.
    void onInbound(const InboundEvent& event, TimePoint now) {
        heartbeat_.onInboundActivity(now);

        const auto result = sequences_.observeInbound(event.inbound_sequence);
        if (result == SequenceNumberManager::InboundResult::GapDetected) {
            state_machine_.onEvent(SessionEvent::SequenceGapDetected);
            // Deliberate choice: we still apply this event. The message we
            // received is valid data about a real order; discarding it would
            // lose a fill. Recovering state blocks new application traffic and
            // the resend request backfills what we missed. What we must never
            // do is apply it and pretend no gap happened.
        }

        switch (event.kind) {
            case InboundEvent::Kind::Ack:
                orders_.onExchangeAck(event.client_order_id, event.exchange_order_id,
                                       event.inbound_sequence);
                break;
            case InboundEvent::Kind::Reject:
                orders_.onExchangeReject(event.client_order_id, event.request_id,
                                          event.inbound_sequence);
                break;
            case InboundEvent::Kind::Execution:
                orders_.onExecution(event.client_order_id, event.last_quantity,
                                     event.leaves_quantity, event.inbound_sequence);
                break;
            case InboundEvent::Kind::CancelConfirmed:
                orders_.onCancelConfirmed(event.client_order_id, event.inbound_sequence);
                break;
            case InboundEvent::Kind::UnsolicitedCancel:
                // Identified only by the exchange's id, so it must be routed
                // through the secondary index. An unattributable id is an
                // operational alarm, not something to drop silently.
                if (!orders_.onUnsolicitedCancel(event.exchange_order_id, event.inbound_sequence)) {
                    ++unattributable_inbound_;
                }
                break;
            case InboundEvent::Kind::SessionLevel:
                break; // heartbeat bookkeeping above is the whole effect
        }
    }

    void onTimer(TimePoint now) {
        drainIngress();
        scheduleOutbound(now);
        handleHeartbeat(now);
    }

    [[nodiscard]] SessionState sessionState() const noexcept { return state_machine_.state(); }
    [[nodiscard]] std::size_t pendingOutbound() const noexcept { return scheduler_.pending(); }
    [[nodiscard]] const OrderStateStore& orders() const noexcept { return orders_; }

    // Earliest time any queued command becomes rate-eligible. The event loop
    // sleeps until then instead of busy-spinning on a throttled queue.
    // nullopt == nothing queued, so wait on I/O and the heartbeat timer only.
    [[nodiscard]] std::optional<TimePoint> nextWakeup(TimePoint now) const {
        return scheduler_.nextEligibleTime(now);
    }

    // Operational counters.
    [[nodiscard]] std::size_t rejectedAtIngress() const noexcept { return rejected_at_ingress_; }
    [[nodiscard]] std::size_t locallyResolved() const noexcept { return locally_resolved_; }
    [[nodiscard]] std::size_t unattributableInbound() const noexcept { return unattributable_inbound_; }

private:
    void drainIngress() {
        while (auto command = ingress_.try_pop()) {
            if (!orders_.canSend(*command)) {
                ++rejected_at_ingress_; // In production: notify the producer.
                continue;
            }

            const ClientOrderId client_order_id = command->clientOrderId();
            const bool is_new_order = command->kind == CommandKind::NewOrder;

            if (is_new_order) {
                orders_.onAcceptedLocally(*command);
            }

            // A Cancel for an order that has NEVER been transmitted can be
            // satisfied without touching the exchange at all: tombstone the
            // still-queued NewOrder and forget the order. Zero round trips,
            // zero rate budget. This is only legal because nothing for this
            // order has reached the wire -- once it has, the exchange may
            // already be working it and the Cancel must be sent.
            if (command->kind == CommandKind::Cancel && client_order_id != 0 &&
                !orders_.hasReachedWire(client_order_id)) {
                if (scheduler_.cancelPendingFor(client_order_id) > 0) {
                    (void)orders_.forgetLocally(client_order_id);
                    ++locally_resolved_;
                    continue;
                }
            }

            switch (scheduler_.enqueue(std::move(*command))) {
                case OutboundScheduler::EnqueueResult::Accepted:
                case OutboundScheduler::EnqueueResult::Coalesced:
                    break;
                case OutboundScheduler::EnqueueResult::ResolvedLocally:
                    (void)orders_.forgetLocally(client_order_id);
                    ++locally_resolved_;
                    break;
                case OutboundScheduler::EnqueueResult::RejectedQueueFull:
                case OutboundScheduler::EnqueueResult::RejectedInvalidState:
                    // Roll back the local acceptance. Without this a rejected
                    // NewOrder would leave a Pending record forever, which
                    // permanently burns that client order id: canSend() would
                    // refuse every future NewOrder reusing it.
                    if (is_new_order) (void)orders_.forgetLocally(client_order_id);
                    ++rejected_at_ingress_;
                    break;
            }
        }
    }

    void scheduleOutbound(TimePoint now) {
        if (!state_machine_.canSendApplicationTraffic() && !state_machine_.canSendSessionTraffic()) {
            return;
        }
        scheduler_.drain(now, [this, now](OrderCommand command) { sendCommand(std::move(command), now); });
    }

    void sendCommand(OrderCommand command, TimePoint now) {
        if (isApplicationCommand(command.kind) && !state_machine_.canSendApplicationTraffic()) {
            return; // Should not happen if scheduleOutbound gated correctly; defensive check.
        }

        const std::uint64_t sequence = sequences_.allocateOutbound();
        EncodedMessage message = encode(command, sequence, now);

        journal_.appendOutbound(sequence, message);

        if (!transport_.enqueue(std::move(message))) {
            // Transport rejected/blocked after sequence allocation: in a
            // real system this forces a defined recovery path (the
            // allocated sequence is now "spent" and must be accounted for
            // in reconciliation), not a silent retry.
            state_machine_.onEvent(SessionEvent::SocketClosed);
            return;
        }

        orders_.onCommittedToWire(command, sequence);
        heartbeat_.onOutboundActivity(now);
    }

    // NOTE on Priority::Session: heartbeats deliberately BYPASS the scheduler
    // and go straight to sendCommand. This is not an oversight. drain() stops
    // at the first rate-throttled lane so that lower priorities cannot jump
    // ahead, and Session is the LOWEST lane -- so a throttled Cancel would
    // block heartbeats, the exchange would declare a heartbeat timeout, and we
    // would lose the session precisely when we were busy trying to reduce
    // risk. Session keep-alive must not be schedulable behind order flow.

    [[nodiscard]] EncodedMessage encode(const OrderCommand& command, std::uint64_t sequence, TimePoint now) {
        switch (command.kind) {
            case CommandKind::NewOrder:
                return encoder_.encodeNewOrder(std::get<NewOrderRequest>(command.payload), sequence, now);
            case CommandKind::Cancel:
                return encoder_.encodeCancel(std::get<CancelRequest>(command.payload), sequence, now);
            case CommandKind::Replace:
                return encoder_.encodeReplace(std::get<ReplaceRequest>(command.payload), sequence, now);
            default:
                return encoder_.encodeHeartbeat(sequence, now);
        }
    }

    void handleHeartbeat(TimePoint now) {
        const auto action = heartbeat_.poll(now);
        switch (action.kind) {
            case HeartbeatController::Action::Kind::SendHeartbeat:
            case HeartbeatController::Action::Kind::SendTestRequest: {
                OrderCommand heartbeat{};
                heartbeat.kind = CommandKind::Heartbeat;
                heartbeat.priority = Priority::Session;
                heartbeat.enqueue_time = now;
                sendCommand(std::move(heartbeat), now);
                break;
            }
            case HeartbeatController::Action::Kind::DeclareTimeout:
                state_machine_.onEvent(SessionEvent::HeartbeatTimeout);
                break;
            case HeartbeatController::Action::Kind::None:
                break;
        }
    }

    CommandIngress ingress_;

    SessionStateMachine state_machine_;
    OrderStateStore orders_;
    SequenceNumberManager sequences_;
    MessageEncoder& encoder_;
    ITransportWriter& transport_;
    OutboundJournal& journal_;
    HeartbeatController heartbeat_;

    HierarchicalRatePolicy rate_policy_;
    BackpressurePolicy backpressure_;
    OutboundScheduler scheduler_;

    std::size_t rejected_at_ingress_{0};
    std::size_t locally_resolved_{0};
    std::size_t unattributable_inbound_{0};
};

} // namespace gw
