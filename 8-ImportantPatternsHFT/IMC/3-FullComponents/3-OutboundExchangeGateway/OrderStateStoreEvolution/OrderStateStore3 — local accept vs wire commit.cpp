// =============================================================================
// STEP 3 — TWO DISTINCT LIFECYCLE EDGES: "ACCEPTED LOCALLY" vs "ON THE WIRE"
// =============================================================================
//
// Everything from step 2 is unchanged. What's new is a distinction that looks
// like pedantry and is actually the difference between a gateway you can
// reason about after a crash and one you cannot.
//
// THE PROBLEM STEP 2 QUIETLY HAS
//   Step 2 had ONE creation call, onNewOrderAccepted(), and one
//   onActionSent(). But between "we decided to send this" and "this actually
//   left the machine" there is a real, observable gap. In the full gateway a
//   command is: accepted -> queued in the scheduler -> possibly throttled
//   for a while -> possibly coalesced away -> assigned an outbound sequence
//   number -> encoded -> written to the socket. That is potentially
//   milliseconds, and the command might never be sent at all.
//
//   So "what do I believe about this order?" has two different honest
//   answers in that window, and they need different handling:
//     (a) accepted locally: the order EXISTS in our book (so a second
//         NewOrder with the same id must be refused, and a Cancel for it
//         must be accepted), but the exchange has never heard of it.
//     (b) committed to the wire: it now has an outbound sequence number, it
//         is irrevocable from our side, and the exchange WILL respond.
//
//   Why the distinction is load-bearing, in one concrete sentence you can
//   say in an interview: if the order is only in state (a), a cancel of it
//   can be handled ENTIRELY LOCALLY — you drop the queued NewOrder and never
//   send anything to the exchange, saving a full round trip and two
//   rate-limited messages. If it is in state (b), you MUST send the cancel,
//   because the exchange may already be working the order. The line between
//   "can resolve locally" and "must go to the exchange" is exactly this edge.
//
// WHAT onCommittedToWire() RECORDS AND WHY
//   1. last_outbound_sequence — the sequence number the message went out
//      with. This is the join key between your order state and your outbound
//      journal/log. When something goes wrong and you must reconcile after a
//      reconnect, "which sequence numbers did I actually transmit for this
//      order" is the question you will need answered, and it is unanswerable
//      after the fact if you never stored it.
//   2. pending_action, set FROM THE COMMAND KIND — not from a caller-passed
//      argument as in step 2. Deriving it from the command removes a whole
//      class of caller bug (passing PendingAction::Cancel while sending a
//      Replace).
//
//   IMPORTANT ORDERING POINT that the outbound scheduler work already
//   established: the sequence number is allocated at COMMIT time, not at
//   enqueue time, precisely because a throttled or coalesced-away command
//   must not burn a sequence number. This component is the consumer of that
//   decision: it only learns a sequence number at the commit edge, which is
//   the only moment one exists.
//
// WHAT version_ IS FOR
//   A monotonically increasing counter bumped on EVERY mutation. Three uses:
//     - Debugging/audit: "this record has been mutated 7 times" plus a log of
//       each bump gives you a replayable history of how you reached a state.
//     - Detecting lost updates: if two code paths both hold a pointer and one
//       mutates, the other can notice the version moved.
//     - Cheap staleness check for anything caching a snapshot of the record.
//   It is NOT a lock and NOT a concurrency primitive here — this whole
//   component is single-threaded by design (owned exclusively by the session
//   thread), which is why none of these fields are atomic. Say that out loud
//   if asked about thread safety: the answer is "it is not thread-safe, on
//   purpose, because exactly one thread owns it."
//
// WHAT YOU ARE LEARNING IN THIS STEP
//   1. That "sent" is not one event but two, and why the gap between them is
//      where a whole optimization (local cancel resolution) lives.
//   2. Why the outbound sequence number belongs in the order record, and what
//      question it makes answerable later.
//   3. Deriving state from the command instead of trusting a caller argument.
//   4. Why this component is deliberately single-threaded and non-atomic.
//
// COMPILE & RUN:
//   g++ -std=c++20 -Wall -Wextra -o step3 OrderStateStore3.cpp && ./step3
// =============================================================================

#include <cstdint>
#include <iostream>
#include <string>
#include <unordered_map>

using ClientOrderId   = std::uint64_t;
using ExchangeOrderId = std::uint64_t;
using InstrumentId    = std::uint32_t;
using PriceTicks      = std::int64_t;
using Quantity        = std::uint64_t;
using RequestId       = std::uint64_t;

enum class Side : std::uint8_t { Buy, Sell };
enum class CommandKind : std::uint8_t { NewOrder, Cancel, Replace, Heartbeat };

enum class ExchangeOrderStatus : std::uint8_t {
  Unknown, Pending, Live, PartiallyFilled, Filled, Cancelled, Rejected, Expired
};

[[nodiscard]] constexpr bool isTerminal(ExchangeOrderStatus status) noexcept {
  return status == ExchangeOrderStatus::Filled ||
         status == ExchangeOrderStatus::Cancelled ||
         status == ExchangeOrderStatus::Rejected ||
         status == ExchangeOrderStatus::Expired;
}

enum class PendingAction : std::uint8_t { None, New, Replace, Cancel };

[[nodiscard]] const char* toString(ExchangeOrderStatus s) noexcept {
  switch (s) {
    case ExchangeOrderStatus::Unknown:         return "Unknown";
    case ExchangeOrderStatus::Pending:         return "Pending";
    case ExchangeOrderStatus::Live:            return "Live";
    case ExchangeOrderStatus::PartiallyFilled: return "PartiallyFilled";
    case ExchangeOrderStatus::Filled:          return "Filled";
    case ExchangeOrderStatus::Cancelled:       return "Cancelled";
    case ExchangeOrderStatus::Rejected:        return "Rejected";
    case ExchangeOrderStatus::Expired:         return "Expired";
  }
  return "?";
}

[[nodiscard]] const char* toString(PendingAction a) noexcept {
  switch (a) {
    case PendingAction::None:    return "None";
    case PendingAction::New:     return "New";
    case PendingAction::Replace: return "Replace";
    case PendingAction::Cancel:  return "Cancel";
  }
  return "?";
}

struct OrderRecord {
  ClientOrderId   client_order_id{0};
  ExchangeOrderId exchange_order_id{0};
  InstrumentId    instrument_id{0};
  Side            side{Side::Buy};
  PriceTicks      price{0};

  Quantity original_quantity{0};
  Quantity leaves_quantity{0};
  Quantity cum_quantity{0};

  ExchangeOrderStatus status{ExchangeOrderStatus::Pending};
  PendingAction       pending_action{PendingAction::New};

  // ---- NEW IN STEP 3 ----
  RequestId     last_request_id{0};         // correlates request with response
  std::uint64_t last_outbound_sequence{0};  // 0 == never actually transmitted
  std::uint32_t version{0};                 // bumped on every mutation
};

struct NewOrderRequest {
  ClientOrderId client_order_id{0};
  InstrumentId  instrument_id{0};
  Side          side{Side::Buy};
  PriceTicks    price{0};
  Quantity      quantity{0};
};

struct OrderCommand {
  CommandKind     kind{CommandKind::NewOrder};
  ClientOrderId   client_order_id{0};
  RequestId       request_id{0};
  NewOrderRequest new_order{};
};

class OrderStateStore {
 public:
  [[nodiscard]] bool canSend(const OrderCommand& command) const {
    switch (command.kind) {
      case CommandKind::NewOrder:
        return by_client_id_.find(command.client_order_id) == by_client_id_.end();
      case CommandKind::Cancel:
      case CommandKind::Replace: {
        const auto* record = find(command.client_order_id);
        if (!record) return false;
        if (isTerminal(record->status)) return false;
        if (command.kind == CommandKind::Cancel &&
            record->pending_action == PendingAction::Cancel) {
          return false;
        }
        return true;
      }
      default:
        return true;
    }
  }

  // EDGE 1: accepted into our book, nothing on the wire yet.
  void onAcceptedLocally(const OrderCommand& command) {
    if (command.kind != CommandKind::NewOrder) return;
    const auto& request = command.new_order;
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
    // last_outbound_sequence stays 0: it has NOT been transmitted.
    by_client_id_.emplace(record.client_order_id, record);
  }

  // EDGE 2: handed to the transport and assigned an outbound sequence number.
  // NEW IN STEP 3. pending_action is DERIVED from the command kind rather
  // than passed in, so a caller cannot desynchronize them.
  void onCommittedToWire(const OrderCommand& command, std::uint64_t outbound_sequence) {
    auto* record = find(command.client_order_id);
    if (!record) return;
    record->last_outbound_sequence = outbound_sequence;
    record->pending_action = command.kind == CommandKind::Cancel  ? PendingAction::Cancel
                             : command.kind == CommandKind::Replace ? PendingAction::Replace
                                                                     : PendingAction::New;
    record->last_request_id = command.request_id;
    ++record->version;
  }

  // NEW IN STEP 3: the question the two-edge split makes answerable.
  // If this is false, a cancel for the order can be resolved locally by
  // simply dropping the queued NewOrder -- no exchange round trip needed.
  [[nodiscard]] bool hasReachedWire(ClientOrderId id) const noexcept {
    const auto* record = find(id);
    return record && record->last_outbound_sequence != 0;
  }

  void onExchangeAck(ClientOrderId id, ExchangeOrderId exchange_id) {
    auto* record = find(id);
    if (!record) return;
    record->exchange_order_id = exchange_id;
    record->status            = ExchangeOrderStatus::Live;
    record->pending_action    = PendingAction::None;
    ++record->version;
  }

  void onCancelConfirmed(ClientOrderId id) {
    auto* record = find(id);
    if (!record) return;
    record->status          = ExchangeOrderStatus::Cancelled;
    record->pending_action  = PendingAction::None;
    record->leaves_quantity = 0;
    ++record->version;
  }

  // Drops an order that never reached the wire. Legal ONLY when
  // hasReachedWire() is false -- asserted here so the rule is executable,
  // not just documented.
  [[nodiscard]] bool resolveLocallyAndForget(ClientOrderId id) {
    if (hasReachedWire(id)) return false;  // must go to the exchange instead
    return by_client_id_.erase(id) > 0;
  }

  [[nodiscard]] const OrderRecord* find(ClientOrderId id) const noexcept {
    auto it = by_client_id_.find(id);
    return it == by_client_id_.end() ? nullptr : &it->second;
  }
  [[nodiscard]] OrderRecord* find(ClientOrderId id) noexcept {
    auto it = by_client_id_.find(id);
    return it == by_client_id_.end() ? nullptr : &it->second;
  }

  [[nodiscard]] std::string describe(ClientOrderId id) const {
    const auto* r = find(id);
    if (!r) return "unknown order (no record)";
    return std::string("status=") + toString(r->status) +
           " pending=" + toString(r->pending_action) +
           " out_seq=" + std::to_string(r->last_outbound_sequence) +
           " version=" + std::to_string(r->version);
  }

 private:
  std::unordered_map<ClientOrderId, OrderRecord> by_client_id_;
};

// =============================================================================
// main() — two orders taken down two different paths, to make the value of the
// two-edge split concrete:
//   Order 10: accepted locally, then cancelled BEFORE it ever reached the wire
//             -> resolved entirely locally, zero exchange messages spent.
//   Order 20: accepted locally, committed to the wire, then cancelled
//             -> the cancel MUST be transmitted.
// =============================================================================
int main() {
  OrderStateStore store;

  std::cout << "=== ORDER 10: cancelled before it ever left the machine ===\n";
  OrderCommand new10{CommandKind::NewOrder, 10, /*request_id=*/9001,
                      {10, /*instrument=*/100, Side::Buy, /*price=*/10500, /*qty=*/500}};
  std::cout << "  canSend(NewOrder 10)  = " << (store.canSend(new10) ? "true" : "false") << "\n";
  store.onAcceptedLocally(new10);
  std::cout << "  after local accept:   " << store.describe(10) << "\n";
  std::cout << "  hasReachedWire(10)    = " << (store.hasReachedWire(10) ? "true" : "false")
             << "   <-- out_seq is still 0\n";
  std::cout << "  ...it is sitting in the scheduler, throttled, when a cancel arrives\n";

  OrderCommand cancel10{CommandKind::Cancel, 10, 9002, {}};
  std::cout << "  canSend(Cancel 10)    = " << (store.canSend(cancel10) ? "true" : "false") << "\n";
  bool resolved = store.resolveLocallyAndForget(10);
  std::cout << "  resolveLocallyAndForget(10) = " << (resolved ? "true" : "false")
             << "  -> ZERO exchange messages sent for either the new or the cancel\n";
  std::cout << "  record now: " << store.describe(10) << "\n";

  std::cout << "\n=== ORDER 20: already on the wire when the cancel arrives ===\n";
  OrderCommand new20{CommandKind::NewOrder, 20, 9101,
                      {20, /*instrument=*/100, Side::Sell, /*price=*/10600, /*qty=*/800}};
  store.onAcceptedLocally(new20);
  std::cout << "  after local accept:   " << store.describe(20) << "\n";

  store.onCommittedToWire(new20, /*outbound_sequence=*/4471);
  std::cout << "  after wire commit:    " << store.describe(20) << "\n";
  std::cout << "  hasReachedWire(20)    = " << (store.hasReachedWire(20) ? "true" : "false")
             << "   <-- out_seq 4471 is our join key into the outbound journal\n";

  bool resolved20 = store.resolveLocallyAndForget(20);
  std::cout << "  resolveLocallyAndForget(20) = " << (resolved20 ? "true (BAD)" : "false (correctly refused)")
             << "  -> the cancel MUST be transmitted\n";

  store.onExchangeAck(20, /*exchange_id=*/777123);
  std::cout << "  after exchange ack:   " << store.describe(20) << "\n";

  OrderCommand cancel20{CommandKind::Cancel, 20, 9102, {}};
  std::cout << "  canSend(Cancel 20)    = " << (store.canSend(cancel20) ? "true" : "false") << "\n";
  store.onCommittedToWire(cancel20, /*outbound_sequence=*/4488);
  std::cout << "  cancel on the wire:   " << store.describe(20) << "\n";
  std::cout << "    -> pending_action was DERIVED from CommandKind::Cancel, not passed in\n";
  std::cout << "  canSend(Cancel 20) #2 = "
             << (store.canSend(cancel20) ? "true (BAD)" : "false (already cancelling)") << "\n";

  store.onCancelConfirmed(20);
  std::cout << "  after confirm:        " << store.describe(20) << "\n";
  std::cout << "    -> version reached 4: every mutation bumped it, giving a\n"
             << "       replayable count of how many times this record changed.\n";

  std::cout << "\nstep3 OK\n";
  return 0;
}
