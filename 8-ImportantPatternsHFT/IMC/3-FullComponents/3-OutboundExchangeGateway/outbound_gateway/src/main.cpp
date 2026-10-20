// ---------------------------------------------------------------------------
// main.cpp -- a vertical-slice demonstration/test harness.
//
// This mirrors the "what to actually build in a 2-hour interview" scenario
// list from the design guide:
//   1. A cancel is transmitted before a queued new order.
//   2. A rate-limited new order remains queued until retry time.
//   3. Outbound sequences advance only for commands actually sent.
//   4. No application order is sent unless the session is Active.
//   5. TokenBucket refills over time and rejects when empty.
//   6. Cancel/replace on an unknown order is rejected by OrderStateStore.
//   7. Inbound sequence gap flips the session into Recovering.
// ---------------------------------------------------------------------------
#include "backpressure_policy.hpp"
#include "exchange_session.hpp"
#include "hierarchical_rate_policy.hpp"
#include "order_command.hpp"
#include "order_state_store.hpp"
#include "outbound_scheduler.hpp"
#include "sequence_number_manager.hpp"
#include "session_state_machine.hpp"
#include "token_bucket.hpp"
#include "transport_writer.hpp"
#include "journal_and_recovery.hpp"

#include <cassert>
#include <chrono>
#include <cstdio>
#include <thread>
#include <vector>

using namespace gw;
using namespace std::chrono_literals;

namespace {

int g_pass = 0;
int g_fail = 0;

void check(bool condition, const char* description) {
    if (condition) {
        ++g_pass;
        std::printf("[PASS] %s\n", description);
    } else {
        ++g_fail;
        std::printf("[FAIL] %s\n", description);
    }
}

OrderCommand makeNewOrder(ClientOrderId id, Priority priority, TimePoint now) {
    OrderCommand command{};
    command.kind = CommandKind::NewOrder;
    command.priority = priority;
    command.enqueue_time = now;
    command.request_id = id;
    command.payload = NewOrderRequest{id, /*instrument_id=*/1, Side::Buy, /*price=*/10'000,
                                       /*quantity=*/100, TimeInForce::Day};
    return command;
}

OrderCommand makeCancel(ClientOrderId id, TimePoint now) {
    OrderCommand command{};
    command.kind = CommandKind::Cancel;
    command.priority = Priority::Cancel;
    command.enqueue_time = now;
    command.request_id = id + 1000;
    command.payload = CancelRequest{id, /*exchange_order_id=*/0};
    return command;
}

void testTokenBucket() {
    auto now = TimePoint{};
    TokenBucket bucket(/*capacity=*/5, /*refill_per_second=*/5, now);

    check(bucket.tryAcquire(5, now), "TokenBucket: full bucket admits a burst up to capacity");
    check(!bucket.tryAcquire(1, now), "TokenBucket: empty bucket rejects immediately");

    const auto wait = bucket.retryAfter(1, now);
    check(wait > 0ns, "TokenBucket: retryAfter reports a positive wait when empty");

    now += std::chrono::duration_cast<TimePoint::duration>(wait) + 1ms;
    check(bucket.tryAcquire(1, now), "TokenBucket: refills after waiting retryAfter()");
}

void testOrderStateStoreTransitions() {
    OrderStateStore store;
    auto now = TimePoint{};

    const ClientOrderId id = 42;
    OrderCommand new_order = makeNewOrder(id, Priority::NewOrder, now);

    check(store.canSend(new_order), "OrderStateStore: unknown order is legal to send as NewOrder");
    store.onAcceptedLocally(new_order);
    store.onCommittedToWire(new_order, /*outbound_sequence=*/1);

    OrderCommand cancel = makeCancel(id, now);
    check(store.canSend(cancel), "OrderStateStore: Cancel is legal once order is known and pending");

    store.onExchangeAck(id, /*exchange_order_id=*/9001, /*inbound_sequence=*/1);
    const auto* record = store.find(id);
    check(record != nullptr && record->status == ExchangeOrderStatus::Live,
          "OrderStateStore: exchange ack transitions order to Live");

    store.onCommittedToWire(cancel, /*outbound_sequence=*/2);
    check(!store.canSend(cancel), "OrderStateStore: a second Cancel is refused while one is in flight");

    store.onCancelConfirmed(id, /*inbound_sequence=*/2);
    check(store.find(id)->status == ExchangeOrderStatus::Cancelled,
          "OrderStateStore: cancel confirmation transitions order to Cancelled");

    OrderCommand unknown_cancel = makeCancel(999, now);
    check(!store.canSend(unknown_cancel), "OrderStateStore: Cancel on an unknown order is rejected");
}

void testSequenceNumberManager() {
    SequenceNumberManager sequences;

    check(sequences.peekNextOutbound() == 1, "SequenceNumberManager: starts at 1");
    const auto first = sequences.allocateOutbound();
    const auto second = sequences.allocateOutbound();
    check(first == 1 && second == 2, "SequenceNumberManager: allocateOutbound increments monotonically");

    check(sequences.observeInbound(1) == SequenceNumberManager::InboundResult::InOrder,
          "SequenceNumberManager: expected inbound sequence reports InOrder");
    check(sequences.observeInbound(5) == SequenceNumberManager::InboundResult::GapDetected,
          "SequenceNumberManager: skipped inbound sequence reports GapDetected");
}

void testSessionStateMachine() {
    SessionStateMachine machine;
    check(!machine.canSendApplicationTraffic(), "SessionStateMachine: Disconnected cannot send application traffic");

    machine.onEvent(SessionEvent::ConnectSucceeded);
    machine.onEvent(SessionEvent::LogonReceived);
    check(machine.state() == SessionState::Active, "SessionStateMachine: Logon received -> Active");
    check(machine.canSendApplicationTraffic(), "SessionStateMachine: Active allows application traffic");

    machine.onEvent(SessionEvent::SequenceGapDetected);
    check(machine.state() == SessionState::Recovering, "SessionStateMachine: sequence gap -> Recovering");
    check(!machine.canSendApplicationTraffic(), "SessionStateMachine: Recovering blocks application traffic");
    check(machine.canSendSessionTraffic(), "SessionStateMachine: Recovering still allows session traffic");
}

void testOutboundSchedulerPriorityAndRateLimit() {
    auto now = TimePoint{};

    RatePolicyConfig rate_config{};
    rate_config.class_capacity[toIndex(RateClass::NewOrder)] = 1;
    rate_config.class_refill_per_second[toIndex(RateClass::NewOrder)] = 1;
    HierarchicalRatePolicy rate_policy(rate_config, now);
    BackpressurePolicy backpressure(SchedulerCapacity{});
    OutboundScheduler scheduler(OutboundScheduler::Config{}, rate_policy, backpressure);

    // Enqueue a NewOrder first, then a Cancel for a different order.
    check(scheduler.enqueue(makeNewOrder(1, Priority::NewOrder, now)) ==
              OutboundScheduler::EnqueueResult::Accepted,
          "OutboundScheduler: NewOrder is accepted");
    check(scheduler.enqueue(makeCancel(2, now)) == OutboundScheduler::EnqueueResult::Accepted,
          "OutboundScheduler: Cancel is accepted");

    std::vector<CommandKind> sent_order;
    scheduler.drain(now, [&sent_order](OrderCommand command) { sent_order.push_back(command.kind); });

    check(!sent_order.empty() && sent_order.front() == CommandKind::Cancel,
          "OutboundScheduler: Cancel (higher priority lane) is drained before NewOrder");

    // Second NewOrder should now be throttled: class bucket capacity was 1
    // and the first NewOrder already consumed it above.
    check(scheduler.enqueue(makeNewOrder(3, Priority::NewOrder, now)) ==
              OutboundScheduler::EnqueueResult::Accepted,
          "OutboundScheduler: second NewOrder is accepted into the queue");

    std::vector<CommandKind> second_drain;
    scheduler.drain(now, [&second_drain](OrderCommand command) { second_drain.push_back(command.kind); });
    check(second_drain.empty(),
          "OutboundScheduler: throttled NewOrder stays queued instead of being sent");
    check(scheduler.pending() == 1,
          "OutboundScheduler: throttled command remains pending, requeued at the front");
}

void testExchangeSessionVerticalSlice() {
    auto now = TimePoint{};
    FakeTransportWriter transport;
    MessageEncoder encoder;
    InMemoryJournal journal;

    ExchangeSession::Config config{};
    ExchangeSession session(config, transport, encoder, journal, now);

    // Application traffic must be rejected before the session is Active.
    check(session.sessionState() == SessionState::Disconnected,
          "ExchangeSession: starts Disconnected");

    check(session.submit(makeNewOrder(1, Priority::NewOrder, now)),
          "ExchangeSession: submit() accepts into bounded ingress");
    session.onTimer(now);
    check(transport.sent().empty(),
          "ExchangeSession: no message is sent while session is not Active");
}

} // namespace

int main() {
    testTokenBucket();
    testOrderStateStoreTransitions();
    testSequenceNumberManager();
    testSessionStateMachine();
    testOutboundSchedulerPriorityAndRateLimit();
    testExchangeSessionVerticalSlice();

    std::printf("\n%d passed, %d failed\n", g_pass, g_fail);
    return g_fail == 0 ? 0 : 1;
}
