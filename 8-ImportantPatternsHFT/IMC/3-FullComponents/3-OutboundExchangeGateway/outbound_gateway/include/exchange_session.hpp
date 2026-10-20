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

    // Everything below is called ONLY by the single owner/event-loop thread.
    void onInbound(ClientOrderId /*client_order_id*/, std::uint64_t inbound_sequence, TimePoint now) {
        heartbeat_.onInboundActivity(now);
        const auto result = sequences_.observeInbound(inbound_sequence);
        if (result == SequenceNumberManager::InboundResult::GapDetected) {
            state_machine_.onEvent(SessionEvent::SequenceGapDetected);
        }
        // Dispatch to OrderStateStore::onExchangeAck/onExecution/... based
        // on the decoded message type -- omitted here; this method is the
        // integration point where a real decoder hands off events.
    }

    void onTimer(TimePoint now) {
        drainIngress(now);
        scheduleOutbound(now);
        handleHeartbeat(now);
    }

    [[nodiscard]] SessionState sessionState() const noexcept { return state_machine_.state(); }
    [[nodiscard]] std::size_t pendingOutbound() const noexcept { return scheduler_.pending(); }
    [[nodiscard]] const OrderStateStore& orders() const noexcept { return orders_; }

private:
    void drainIngress(TimePoint /*now*/) {
        while (auto command = ingress_.try_pop()) {
            if (!orders_.canSend(*command)) {
                continue; // In production: notify the producer of the rejection.
            }
            orders_.onAcceptedLocally(*command);
            (void)scheduler_.enqueue(std::move(*command));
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
};

} // namespace gw
