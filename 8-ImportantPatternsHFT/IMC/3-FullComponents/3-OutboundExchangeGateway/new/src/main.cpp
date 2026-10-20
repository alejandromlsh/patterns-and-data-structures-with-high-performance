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

OrderCommand makeReplace(ClientOrderId id, PriceTicks new_price, TimePoint now) {
    OrderCommand command{};
    command.kind = CommandKind::Replace;
    command.priority = Priority::Replace;
    command.enqueue_time = now;
    command.request_id = id + 2000;
    command.payload = ReplaceRequest{id, /*exchange_order_id=*/0, new_price, /*new_quantity=*/100};
    return command;
}

// A rate policy with generous budgets, so tests isolate scheduling behaviour
// from throttling behaviour.
RatePolicyConfig permissiveRateConfig() {
    RatePolicyConfig config{};
    for (std::size_t i = 0; i < toIndex(RateClass::Count); ++i) {
        config.class_capacity[i] = 1000;
        config.class_refill_per_second[i] = 1000;
    }
    config.session_capacity = 1000;
    config.session_refill_per_second = 1000;
    return config;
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

// ---------------------------------------------------------------------------
// Coalescing: previously the index was never populated, so this whole feature
// could never trigger. These tests pin the behaviour down.
// ---------------------------------------------------------------------------
void testSchedulerCoalescing() {
    auto now = TimePoint{};
    auto rate_config = permissiveRateConfig();
    HierarchicalRatePolicy rate_policy(rate_config, now);
    BackpressurePolicy backpressure(SchedulerCapacity{});
    OutboundScheduler scheduler(OutboundScheduler::Config{}, rate_policy, backpressure);

    // Two Replaces for the same order while queued: only the newest survives.
    check(scheduler.enqueue(makeReplace(7, /*new_price=*/10'100, now)) ==
              OutboundScheduler::EnqueueResult::Accepted,
          "Coalescing: first Replace is Accepted");
    check(scheduler.enqueue(makeReplace(7, /*new_price=*/10'500, now)) ==
              OutboundScheduler::EnqueueResult::Coalesced,
          "Coalescing: second Replace for the same order returns Coalesced");
    check(scheduler.pending() == 1, "Coalescing: queue did not grow -- overwritten in place");

    std::vector<PriceTicks> prices;
    scheduler.drain(now, [&prices](OrderCommand command) {
        prices.push_back(std::get<ReplaceRequest>(command.payload).new_price);
    });
    check(prices.size() == 1 && prices.front() == 10'500,
          "Coalescing: only the NEWEST Replace price reaches the wire");
    check(scheduler.coalescingIndexSize() == 0,
          "Coalescing: index entry is erased once the command is sent");

    // After the send, the slot is free again: a new Replace must be Accepted,
    // not wrongly Coalesced onto a stale slot. This is the generation guard.
    check(scheduler.enqueue(makeReplace(7, /*new_price=*/10'900, now)) ==
              OutboundScheduler::EnqueueResult::Accepted,
          "Coalescing: generation guard prevents matching a stale popped slot");

    // A Cancel supersedes a still-queued Replace for the same order.
    check(scheduler.enqueue(makeCancel(7, now)) == OutboundScheduler::EnqueueResult::Accepted,
          "Coalescing: Cancel supersedes a pending Replace and is itself accepted");

    std::vector<CommandKind> kinds;
    scheduler.drain(now, [&kinds](OrderCommand command) { kinds.push_back(command.kind); });
    check(kinds.size() == 1 && kinds.front() == CommandKind::Cancel,
          "Coalescing: the superseded Replace is tombstoned, only the Cancel is sent");
    check(scheduler.pending() == 0, "Coalescing: tombstone is accounted for in pending()");
}

void testSchedulerLocalAnnihilationAndRules() {
    auto now = TimePoint{};
    auto rate_config = permissiveRateConfig();
    HierarchicalRatePolicy rate_policy(rate_config, now);
    BackpressurePolicy backpressure(SchedulerCapacity{});
    OutboundScheduler scheduler(OutboundScheduler::Config{}, rate_policy, backpressure);

    // Cancel of a NewOrder that never reached the wire: drop both locally.
    (void)scheduler.enqueue(makeNewOrder(11, Priority::NewOrder, now));
    check(scheduler.enqueue(makeCancel(11, now)) ==
              OutboundScheduler::EnqueueResult::ResolvedLocally,
          "Local resolution: Cancel of an unsent NewOrder resolves without the wire");

    std::size_t sent = scheduler.drain(now, [](OrderCommand) {});
    check(sent == 0, "Local resolution: neither the NewOrder nor the Cancel is transmitted");
    check(scheduler.pending() == 0, "Local resolution: no pending commands remain");

    // A Replace behind an unsent Cancel is refused: the order is being pulled.
    (void)scheduler.enqueue(makeNewOrder(12, Priority::NewOrder, now));
    (void)scheduler.drain(now, [](OrderCommand) {});          // get the NewOrder out
    (void)scheduler.enqueue(makeCancel(12, now));              // Cancel now queued
    check(scheduler.enqueue(makeReplace(12, 10'700, now)) ==
              OutboundScheduler::EnqueueResult::RejectedInvalidState,
          "Coalescing rules: Replace behind an unsent Cancel is refused");

    // cancelPendingFor tombstones without consuming rate budget.
    check(scheduler.cancelPendingFor(12) == 1,
          "cancelPendingFor: tombstones the matching pending command");
    check(scheduler.drain(now, [](OrderCommand) {}) == 0,
          "cancelPendingFor: tombstoned command is skipped, never sent");
    check(scheduler.pending() == 0, "cancelPendingFor: pending count returns to zero");
}

void testSchedulerCapacityConfig() {
    auto now = TimePoint{};
    auto rate_config = permissiveRateConfig();
    HierarchicalRatePolicy rate_policy(rate_config, now);
    BackpressurePolicy backpressure(SchedulerCapacity{});

    OutboundScheduler::Config config{};
    config.per_priority_capacity = 2; // runtime soft cap below compile-time storage
    OutboundScheduler scheduler(config, rate_policy, backpressure);

    (void)scheduler.enqueue(makeNewOrder(21, Priority::NewOrder, now));
    (void)scheduler.enqueue(makeNewOrder(22, Priority::NewOrder, now));
    check(scheduler.enqueue(makeNewOrder(23, Priority::NewOrder, now)) ==
              OutboundScheduler::EnqueueResult::RejectedQueueFull,
          "Config: per_priority_capacity is honoured as a runtime soft cap");
    check(scheduler.enqueue(makeCancel(24, now)) == OutboundScheduler::EnqueueResult::Accepted,
          "Config: the cap is per-lane, so the Cancel lane is unaffected");
}

// ---------------------------------------------------------------------------
// Terminal-state absorption: the fill-vs-cancel race and late duplicates.
// ---------------------------------------------------------------------------
void testOrderStateStoreRacesAndIndex() {
    OrderStateStore store;
    auto now = TimePoint{};

    const ClientOrderId id = 70;
    auto new_order = makeNewOrder(id, Priority::NewOrder, now);
    store.onAcceptedLocally(new_order);
    check(!store.hasReachedWire(id), "hasReachedWire: false after local acceptance only");
    store.onCommittedToWire(new_order, /*outbound_sequence=*/11);
    check(store.hasReachedWire(id), "hasReachedWire: true once a sequence was assigned");
    check(!store.forgetLocally(id), "forgetLocally: refuses an order that already reached the wire");

    store.onExchangeAck(id, /*exchange_order_id=*/9070, /*inbound_sequence=*/11);

    // Our cancel goes out, but the order fills before the exchange applies it.
    auto cancel = makeCancel(id, now);
    store.onCommittedToWire(cancel, /*outbound_sequence=*/12);
    store.onExecution(id, /*last_quantity=*/100, /*leaves_quantity=*/0, /*inbound_sequence=*/12);
    check(store.find(id)->status == ExchangeOrderStatus::Filled,
          "Race: full execution marks the order Filled");

    // The cancel confirmation now arrives, referring to a dead order.
    store.onCancelConfirmed(id, /*inbound_sequence=*/13);
    check(store.find(id)->status == ExchangeOrderStatus::Filled,
          "Race: a late cancel confirmation does NOT overwrite Filled with Cancelled");
    check(store.find(id)->cum_quantity == 100,
          "Race: the executed quantity survives the late cancel confirmation");

    // A duplicated execution report must not double-count.
    store.onExecution(id, /*last_quantity=*/100, /*leaves_quantity=*/0, /*inbound_sequence=*/14);
    check(store.find(id)->cum_quantity == 100,
          "Absorption: a duplicate execution report does not re-accumulate cum_quantity");
    check(store.anomalyCount() == 2,
          "Absorption: both refused mutations were counted as anomalies, not swallowed");

    // Secondary index: an unsolicited cancel identified only by exchange id.
    const ClientOrderId other = 71;
    auto other_new = makeNewOrder(other, Priority::NewOrder, now);
    store.onAcceptedLocally(other_new);
    store.onCommittedToWire(other_new, /*outbound_sequence=*/20);
    store.onExchangeAck(other, /*exchange_order_id=*/9071, /*inbound_sequence=*/20);
    check(store.resolveExchangeId(9071).value_or(0) == other,
          "Secondary index: exchange id resolves back to our client order id");
    check(store.onUnsolicitedCancel(/*exchange_order_id=*/9071, /*inbound_sequence=*/21),
          "Secondary index: an exchange-id-only cancel is routed and applied");
    check(store.find(other)->status == ExchangeOrderStatus::Cancelled,
          "Secondary index: the unsolicited cancel reached the right order");
    check(store.find(other)->leaves_quantity == 0,
          "Terminal hygiene: a cancelled order reports zero working quantity");
    check(!store.onUnsolicitedCancel(/*exchange_order_id=*/424242, /*inbound_sequence=*/22),
          "Secondary index: an unknown exchange id is reported, not silently dropped");
}

void testOrderStateStoreRejectSemantics() {
    OrderStateStore store;
    auto now = TimePoint{};

    const ClientOrderId id = 80;
    auto new_order = makeNewOrder(id, Priority::NewOrder, now);
    store.onAcceptedLocally(new_order);
    store.onCommittedToWire(new_order, /*outbound_sequence=*/31);
    store.onExchangeAck(id, /*exchange_order_id=*/9080, /*inbound_sequence=*/31);

    auto cancel = makeCancel(id, now);
    store.onCommittedToWire(cancel, /*outbound_sequence=*/32);
    check(store.find(id)->pending_action == PendingAction::Cancel,
          "Reject semantics: pending_action reflects the in-flight Cancel");

    // The exchange refuses the CANCEL. The order itself is still working.
    store.onExchangeReject(id, /*request_id=*/cancel.request_id, /*inbound_sequence=*/32);
    check(store.find(id)->status == ExchangeOrderStatus::Live,
          "Reject semantics: a rejected Cancel leaves the underlying order Live");
    check(store.find(id)->pending_action == PendingAction::None,
          "Reject semantics: the answered request clears pending_action");
    check(store.canSend(cancel), "Reject semantics: the cancel may be retried after the reject");

    // A reject of a pending New does terminate the order.
    const ClientOrderId fresh = 81;
    auto fresh_new = makeNewOrder(fresh, Priority::NewOrder, now);
    store.onAcceptedLocally(fresh_new);
    store.onCommittedToWire(fresh_new, /*outbound_sequence=*/33);
    store.onExchangeReject(fresh, /*request_id=*/fresh_new.request_id, /*inbound_sequence=*/33);
    check(store.find(fresh)->status == ExchangeOrderStatus::Rejected,
          "Reject semantics: a rejected NewOrder terminates the order");
    check(store.find(fresh)->leaves_quantity == 0,
          "Terminal hygiene: a rejected order reports zero working quantity");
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

    // Bring the session up and let the queued order out.
    session.onSessionEvent(SessionEvent::ConnectSucceeded, now);
    session.onSessionEvent(SessionEvent::LogonReceived, now);
    check(session.sessionState() == SessionState::Active, "ExchangeSession: reaches Active");

    session.onTimer(now);
    check(transport.sent().size() == 1,
          "ExchangeSession: the queued NewOrder is transmitted once Active");
    check(session.orders().hasReachedWire(1),
          "ExchangeSession: onCommittedToWire recorded the outbound sequence");

    // Inbound ack, then a partial fill, dispatched through onInbound.
    ExchangeSession::InboundEvent ack{};
    ack.kind = ExchangeSession::InboundEvent::Kind::Ack;
    ack.inbound_sequence = 1;
    ack.client_order_id = 1;
    ack.exchange_order_id = 5001;
    session.onInbound(ack, now);
    check(session.orders().find(1) != nullptr &&
              session.orders().find(1)->status == ExchangeOrderStatus::Live,
          "ExchangeSession: onInbound dispatches an Ack into OrderStateStore");

    ExchangeSession::InboundEvent fill{};
    fill.kind = ExchangeSession::InboundEvent::Kind::Execution;
    fill.inbound_sequence = 2;
    fill.client_order_id = 1;
    fill.last_quantity = 40;
    fill.leaves_quantity = 60;
    session.onInbound(fill, now);
    check(session.orders().find(1)->status == ExchangeOrderStatus::PartiallyFilled &&
              session.orders().find(1)->cum_quantity == 40,
          "ExchangeSession: onInbound dispatches an Execution and accumulates the fill");
}

// A Cancel arriving while the NewOrder is still queued must cost zero
// exchange messages, and must leave no orphaned record behind.
void testExchangeSessionLocalResolution() {
    auto now = TimePoint{};
    FakeTransportWriter transport;
    MessageEncoder encoder;
    InMemoryJournal journal;

    ExchangeSession::Config config{};
    config.rate_policy = permissiveRateConfig();
    ExchangeSession session(config, transport, encoder, journal, now);
    session.onSessionEvent(SessionEvent::ConnectSucceeded, now);
    session.onSessionEvent(SessionEvent::LogonReceived, now);

    // Both commands land in the ingress ring before any drain happens, so the
    // NewOrder is still queued in the scheduler when the Cancel is processed.
    check(session.submit(makeNewOrder(50, Priority::NewOrder, now)),
          "Local resolution: NewOrder accepted into ingress");
    check(session.submit(makeCancel(50, now)),
          "Local resolution: Cancel accepted into ingress");

    session.onTimer(now);
    check(transport.sent().empty(),
          "Local resolution: zero exchange messages sent for the annihilated pair");
    check(session.locallyResolved() == 1,
          "Local resolution: the session counted one locally resolved cancel");
    check(session.orders().find(50) == nullptr,
          "Local resolution: no orphaned order record is left behind");
    check(session.pendingOutbound() == 0,
          "Local resolution: nothing remains queued in the scheduler");
}

// A command rejected by the scheduler must not permanently burn its client
// order id in OrderStateStore.
void testExchangeSessionIngressRollback() {
    auto now = TimePoint{};
    FakeTransportWriter transport;
    MessageEncoder encoder;
    InMemoryJournal journal;

    ExchangeSession::Config config{};
    config.rate_policy = permissiveRateConfig();
    config.scheduler.per_priority_capacity = 1; // force the second order out
    ExchangeSession session(config, transport, encoder, journal, now);
    session.onSessionEvent(SessionEvent::ConnectSucceeded, now);
    session.onSessionEvent(SessionEvent::LogonReceived, now);

    check(session.submit(makeNewOrder(60, Priority::NewOrder, now)), "Rollback: first submit ok");
    check(session.submit(makeNewOrder(61, Priority::NewOrder, now)), "Rollback: second submit ok");
    session.onTimer(now);

    check(session.rejectedAtIngress() == 1,
          "Rollback: the over-capacity NewOrder was rejected at ingress");
    check(session.orders().find(61) == nullptr,
          "Rollback: the rejected order left no Pending record, so its id is reusable");
}

// The event loop must be able to learn when to wake up instead of spinning.
void testNextWakeup() {
    auto now = TimePoint{};
    FakeTransportWriter transport;
    MessageEncoder encoder;
    InMemoryJournal journal;

    ExchangeSession::Config config{};
    config.rate_policy.class_capacity[toIndex(RateClass::NewOrder)] = 1;
    config.rate_policy.class_refill_per_second[toIndex(RateClass::NewOrder)] = 1;
    ExchangeSession session(config, transport, encoder, journal, now);
    session.onSessionEvent(SessionEvent::ConnectSucceeded, now);
    session.onSessionEvent(SessionEvent::LogonReceived, now);

    check(!session.nextWakeup(now).has_value(),
          "nextWakeup: nullopt when nothing is queued");

    (void)session.submit(makeNewOrder(90, Priority::NewOrder, now));
    (void)session.submit(makeNewOrder(91, Priority::NewOrder, now));
    session.onTimer(now);

    check(session.pendingOutbound() == 1,
          "nextWakeup: the throttled second NewOrder stays queued");
    const auto wakeup = session.nextWakeup(now);
    check(wakeup.has_value() && *wakeup > now,
          "nextWakeup: reports a future time for the throttled command");
}

} // namespace

int main() {
    testTokenBucket();
    testOrderStateStoreTransitions();
    testSequenceNumberManager();
    testSessionStateMachine();
    testOutboundSchedulerPriorityAndRateLimit();
    testSchedulerCoalescing();
    testSchedulerLocalAnnihilationAndRules();
    testSchedulerCapacityConfig();
    testOrderStateStoreRacesAndIndex();
    testOrderStateStoreRejectSemantics();
    testExchangeSessionVerticalSlice();
    testExchangeSessionLocalResolution();
    testExchangeSessionIngressRollback();
    testNextWakeup();

    std::printf("\n%d passed, %d failed\n", g_pass, g_fail);
    return g_fail == 0 ? 0 : 1;
}
