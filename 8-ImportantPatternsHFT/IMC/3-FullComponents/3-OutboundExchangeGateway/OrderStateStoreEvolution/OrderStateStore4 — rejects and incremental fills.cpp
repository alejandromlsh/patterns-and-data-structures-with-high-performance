// =============================================================================
// STEP 4 — THE INBOUND PATH: ACKS, REJECTS, AND PARTIAL FILLS
// =============================================================================
//
// Everything from step 3 is unchanged. Until now the store has been mostly
// driven by OUR decisions. This step makes it react correctly to what the
// EXCHANGE says, which is where the genuinely subtle logic lives.
//
// SUBTLETY 1 — A REJECT DOES NOT ALWAYS KILL THE ORDER
//   This is the single most commonly-got-wrong transition in the component,
//   and it follows directly from step 2's two-dimension split.
//
//   "Reject" is not a statement about the ORDER. It is a statement about the
//   REQUEST that was in flight. So what a reject means depends entirely on
//   which request it is rejecting -- i.e. on pending_action:
//
//     pending_action == New      -> the order never came into existence.
//                                   status becomes Rejected. TERMINAL.
//     pending_action == Cancel   -> your CANCEL was refused. The underlying
//                                   order is STILL LIVE and still working.
//                                   status must NOT change. You are still on
//                                   the hook for that position.
//     pending_action == Replace  -> your amendment was refused. The order is
//                                   still live AT ITS ORIGINAL TERMS.
//                                   status must NOT change.
//
//   In all three cases pending_action returns to None (the request has been
//   answered). But only in the first does status change. Getting this wrong
//   in the "reject means dead" direction is dangerous: you would believe you
//   are flat when you are actually holding a live order in the book. That is
//   a real-money bug, and it is exactly why the code below branches on
//   pending_action instead of just writing status = Rejected.
//
//   Common exchange reasons for rejecting a cancel, so the case feels real:
//   the order already fully filled microseconds earlier; the order was
//   already cancelled; you sent an unknown/stale exchange order id.
//
// SUBTLETY 2 — FILLS ARE INCREMENTAL AND MUST BE ACCUMULATED, NOT OVERWRITTEN
//   An execution report says "this much just traded" (last_quantity) and
//   "this much is still working" (leaves_quantity). It does NOT hand you a
//   clean new total to assign. So:
//       cum_quantity += last_quantity;   // accumulate
//       leaves_quantity = leaves_quantity_from_message;  // authoritative
//   Assigning cum_quantity = last_quantity instead of += is a classic bug
//   that silently under-reports position on any order that fills in more
//   than one piece.
//
//   Derive the status from leaves, not from a flag in the message:
//       leaves == 0  -> Filled (nothing left working: terminal)
//       leaves  > 0  -> PartiallyFilled (still working)
//
// SUBTLETY 3 — CROSS-CHECK THE EXCHANGE'S ARITHMETIC AGAINST YOUR OWN
//   Step 2 noted that storing both cum_quantity and leaves_quantity is
//   redundant by one field on purpose. Here is the payoff: after applying a
//   fill, cum + leaves should equal original. If it doesn't, something is
//   wrong -- a dropped execution report, a duplicated one, or a message
//   applied to the wrong order. Detecting that immediately, at the point of
//   application, is enormously cheaper than discovering a position break
//   hours later during reconciliation. The check below reports the anomaly
//   rather than silently trusting either side.
//
// SUBTLETY 4 — TRACK THE INBOUND SEQUENCE TOO
//   last_inbound_sequence records which inbound message most recently
//   mutated this record. Combined with last_outbound_sequence from step 3,
//   each order record now carries both ends of its correlation: which
//   sequence numbers we sent for it, and which inbound sequence last changed
//   it. After a disconnect this is what lets you say "my view of this order
//   is current as of inbound sequence N" and reconcile from there.
//
// WHAT YOU ARE LEARNING IN THIS STEP
//   1. That a reject applies to the REQUEST, not the order -- and that
//      pending_action is what tells you which, making step 2's split pay off.
//   2. Why a reject on a cancel leaving status untouched is a safety
//      property, not an omission.
//   3. Correct incremental fill accounting, and why += vs = matters.
//   4. Using a deliberately redundant field to validate your counterparty.
//
// STILL MISSING (motivates step 5): the handlers below are each individually
// correct, but nothing stops a LATE message from moving an order BACKWARDS
// out of a terminal state. That is the race step 5 fixes.
//
// COMPILE & RUN:
//   g++ -std=c++20 -Wall -Wextra -o step4 OrderStateStore4.cpp && ./step4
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

  RequestId     last_request_id{0};
  std::uint64_t last_outbound_sequence{0};
  std::uint64_t last_inbound_sequence{0};  // NEW IN STEP 4
  std::uint32_t version{0};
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
    by_client_id_.emplace(record.client_order_id, record);
  }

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

  [[nodiscard]] bool hasReachedWire(ClientOrderId id) const noexcept {
    const auto* record = find(id);
    return record && record->last_outbound_sequence != 0;
  }

  void onExchangeAck(ClientOrderId id, ExchangeOrderId exchange_id,
                      std::uint64_t inbound_sequence) {
    auto* record = find(id);
    if (!record) return;
    record->exchange_order_id     = exchange_id;
    record->status                = ExchangeOrderStatus::Live;
    record->pending_action        = PendingAction::None;
    record->last_inbound_sequence = inbound_sequence;
    ++record->version;
  }

  // ---- NEW IN STEP 4: the reject that branches on pending_action ----------
  void onExchangeReject(ClientOrderId id, std::uint64_t inbound_sequence) {
    auto* record = find(id);
    if (!record) return;

    // A reject answers the REQUEST that was in flight, not the order.
    if (record->pending_action == PendingAction::New) {
      // The order never came into existence.
      record->status = ExchangeOrderStatus::Rejected;
      record->leaves_quantity = 0;
    }
    // else: our Cancel or Replace was refused. The underlying order is STILL
    // LIVE at its existing terms -- deliberately do NOT touch status here.

    record->pending_action        = PendingAction::None;  // request answered either way
    record->last_inbound_sequence = inbound_sequence;
    ++record->version;
  }

  // ---- NEW IN STEP 4: incremental fill accounting -------------------------
  void onExecution(ClientOrderId id, Quantity last_quantity, Quantity leaves_quantity,
                    std::uint64_t inbound_sequence) {
    auto* record = find(id);
    if (!record) return;

    record->cum_quantity += last_quantity;        // ACCUMULATE, never assign
    record->leaves_quantity = leaves_quantity;    // exchange is authoritative here

    record->status = (leaves_quantity == 0) ? ExchangeOrderStatus::Filled
                                             : ExchangeOrderStatus::PartiallyFilled;
    record->last_inbound_sequence = inbound_sequence;
    ++record->version;

    // Cross-check: the deliberately redundant field earns its keep.
    if (record->cum_quantity + record->leaves_quantity != record->original_quantity) {
      std::cout << "      [ANOMALY] cum(" << record->cum_quantity << ") + leaves("
                 << record->leaves_quantity << ") != original("
                 << record->original_quantity << ")"
                    " -- dropped or duplicated execution report?\n";
    }
  }

  void onCancelConfirmed(ClientOrderId id, std::uint64_t inbound_sequence) {
    auto* record = find(id);
    if (!record) return;
    record->status                = ExchangeOrderStatus::Cancelled;
    record->pending_action        = PendingAction::None;
    record->leaves_quantity       = 0;
    record->last_inbound_sequence = inbound_sequence;
    ++record->version;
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
           " cum=" + std::to_string(r->cum_quantity) +
           " leaves=" + std::to_string(r->leaves_quantity) +
           "/" + std::to_string(r->original_quantity) +
           " in_seq=" + std::to_string(r->last_inbound_sequence);
  }

 private:
  std::unordered_map<ClientOrderId, OrderRecord> by_client_id_;
};

// small helper so main() reads cleanly
static OrderCommand makeNew(ClientOrderId id, Quantity qty, RequestId rid) {
  return OrderCommand{CommandKind::NewOrder, id, rid,
                       {id, /*instrument=*/100, Side::Buy, /*price=*/10500, qty}};
}

// =============================================================================
// main() — three scenarios, each isolating one of the subtleties above.
// =============================================================================
int main() {
  OrderStateStore store;

  // ---- A: reject on a pending NEW -> the order is dead --------------------
  std::cout << "=== A: reject of a pending NEW terminates the order ===\n";
  auto new30 = makeNew(30, 500, 9201);
  store.onAcceptedLocally(new30);
  store.onCommittedToWire(new30, 5001);
  std::cout << "  sent:            " << store.describe(30) << "\n";
  store.onExchangeReject(30, /*inbound_sequence=*/8001);
  std::cout << "  after reject:    " << store.describe(30) << "\n";
  std::cout << "    -> status=Rejected, terminal. Correct: it never existed.\n";

  // ---- B: reject on a pending CANCEL -> the ORDER SURVIVES ----------------
  std::cout << "\n=== B: reject of a pending CANCEL leaves the order LIVE ===\n";
  auto new40 = makeNew(40, 1000, 9301);
  store.onAcceptedLocally(new40);
  store.onCommittedToWire(new40, 5010);
  store.onExchangeAck(40, /*exchange_id=*/777400, 8010);
  std::cout << "  live order:      " << store.describe(40) << "\n";

  OrderCommand cancel40{CommandKind::Cancel, 40, 9302, {}};
  store.onCommittedToWire(cancel40, 5011);
  std::cout << "  cancel in flight:" << store.describe(40) << "\n";

  store.onExchangeReject(40, /*inbound_sequence=*/8011);
  std::cout << "  cancel REJECTED: " << store.describe(40) << "\n";
  std::cout << "    -> status is STILL Live. We remain on the hook for 1000 shares.\n";
  std::cout << "    -> pending_action cleared to None, so a retry is now permitted:\n";
  std::cout << "       canSend(Cancel 40) = " << (store.canSend(cancel40) ? "true" : "false") << "\n";
  std::cout << "    -> Had we naively written status=Rejected, we would now believe\n";
  std::cout << "       we were flat while holding a live order. Real-money bug.\n";

  // ---- C: multi-piece fill -> accumulation, not assignment ---------------
  std::cout << "\n=== C: an order filling in three pieces ===\n";
  auto new50 = makeNew(50, 1000, 9401);
  store.onAcceptedLocally(new50);
  store.onCommittedToWire(new50, 5020);
  store.onExchangeAck(50, /*exchange_id=*/777500, 8020);
  std::cout << "  live order:      " << store.describe(50) << "\n";

  store.onExecution(50, /*last=*/300, /*leaves=*/700, 8021);
  std::cout << "  fill 300:        " << store.describe(50) << "\n";
  store.onExecution(50, /*last=*/500, /*leaves=*/200, 8022);
  std::cout << "  fill 500:        " << store.describe(50) << "\n";
  std::cout << "    -> cum is 800, NOT 500. This is the += that people write as =.\n";
  std::cout << "  canSend(Cancel 50) with 200 still working = ";
  OrderCommand cancel50{CommandKind::Cancel, 50, 9402, {}};
  std::cout << (store.canSend(cancel50) ? "true (correct)" : "false") << "\n";

  store.onExecution(50, /*last=*/200, /*leaves=*/0, 8023);
  std::cout << "  fill 200:        " << store.describe(50) << "\n";
  std::cout << "    -> leaves hit 0, so status derived as Filled. Terminal.\n";
  std::cout << "  canSend(Cancel 50) now = " << (store.canSend(cancel50) ? "true (BAD)" : "false (terminal)") << "\n";

  // ---- D: the cross-check firing on a bad message -----------------------
  std::cout << "\n=== D: the redundant-field cross-check catching a bad report ===\n";
  auto new60 = makeNew(60, 1000, 9501);
  store.onAcceptedLocally(new60);
  store.onCommittedToWire(new60, 5030);
  store.onExchangeAck(60, 777600, 8030);
  std::cout << "  applying an INCONSISTENT report (last=400, leaves=400 on a 1000 order):\n";
  store.onExecution(60, /*last=*/400, /*leaves=*/400, 8031);
  std::cout << "  result:          " << store.describe(60) << "\n";
  std::cout << "    -> 400 + 400 != 1000, flagged immediately instead of\n"
             << "       silently diverging until end-of-day reconciliation.\n";

  std::cout << "\nstep4 OK\n";
  return 0;
}
