// =============================================================================
// STEP 2 — TWO ORTHOGONAL ENUMS, AND A REAL OrderRecord
// =============================================================================
//
// THE FIX FOR STEP 1's WALL
//   Step 1 failed because it tried to encode two independent facts in one
//   variable. The fix is to stop doing that. There are genuinely TWO
//   dimensions of state, and they vary independently:
//
//     ExchangeOrderStatus  = "what does the EXCHANGE currently say about
//                             this order?"  (Pending/Live/PartiallyFilled/
//                             Filled/Cancelled/Rejected/Expired/Unknown)
//
//     PendingAction        = "what have I asked the exchange to do that it
//                             has not yet answered?"  (None/New/Replace/Cancel)
//
//   These are orthogonal. Every one of the (status x action) combinations
//   step 1 would have needed a bespoke enum value for is now just a pair of
//   two independent values, representable for free with no new code:
//     (Live, Cancel)            = live order, cancel in flight
//     (PartiallyFilled, Replace) = partly filled, replace in flight
//     (Pending, New)             = created locally, ack not yet received
//   Adding a sixth exchange status or a fourth pending action costs ONE new
//   enumerator, not N new enumerators. This is the single most important
//   design decision in the whole component, and it is worth stating in an
//   interview in exactly these terms: "these are two orthogonal dimensions,
//   so they get two enums; combining them would be a combinatorial
//   explosion."
//
//   ORTHOGONALITY IS ALSO A CORRECTNESS PROPERTY, NOT JUST TIDINESS.
//   Because the two fields are independent, an inbound message that only
//   knows about one dimension can update only that dimension and leave the
//   other alone. A fill message knows about quantities and exchange status;
//   it has no opinion about whether your cancel is still in flight, and with
//   two fields it physically cannot clobber that fact. With one combined
//   enum, every handler would have to know and preserve the other dimension
//   by hand — and one forgotten case is a silently corrupted state machine.
//
// WHY 'Unknown' EXISTS AS A STATUS
//   Not decoration. After a disconnect and reconnect, you may hold a record
//   for an order whose current exchange-side state you genuinely do not know
//   yet (your view is stale, and recovery hasn't reconciled it). 'Unknown' is
//   the honest representation of that, and it is deliberately NOT terminal:
//   you must not assume an unknown order is dead, because it might be
//   sitting live in the book with your name on it.
//
// WHY A STRUCT (OrderRecord) INSTEAD OF JUST THE TWO ENUMS
//   To answer "may I send this?" you sometimes need more than status. To
//   handle a fill you need quantities. The three quantity fields are the
//   ones people get wrong, so be precise:
//     original_quantity : what we asked for. Never changes (except on a
//                          successful Replace that changes size).
//     cum_quantity      : how much has executed so far, accumulated.
//     leaves_quantity   : how much is still working at the exchange.
//   The invariant is  cum_quantity + leaves_quantity == original_quantity
//   for a live order. Keeping BOTH cum and leaves is redundant by one field
//   on purpose: FIX-style execution reports carry both, so storing both lets
//   you CROSS-CHECK the exchange against your own arithmetic and detect a
//   dropped or duplicated fill instead of silently diverging.
//
// WHAT canSend() CAN NOW DO THAT IT COULD NOT BEFORE
//   The duplicate-cancel bug from step 1 becomes a two-line check:
//   refuse a Cancel if pending_action is already Cancel. Run main() to see
//   the same scenario from step 1 Part B now correctly refused.
//
// WHAT YOU ARE LEARNING IN THIS STEP
//   1. How to recognize when one variable is being asked to hold two
//      independent facts, and how to split it.
//   2. Why orthogonal fields are self-protecting against handler bugs.
//   3. The exact meaning of the three quantity fields and their invariant,
//      and why storing a redundant one is a deliberate safety choice.
//   4. Why 'Unknown' must not be treated as terminal.
//
// COMPILE & RUN:
//   g++ -std=c++20 -Wall -Wextra -o step2 OrderStateStore2.cpp && ./step2
// =============================================================================

#include <cstdint>
#include <iostream>
#include <string>
#include <unordered_map>

using ClientOrderId = std::uint64_t;
using ExchangeOrderId = std::uint64_t;
using InstrumentId = std::uint32_t;
using PriceTicks = std::int64_t;  // integer price in ticks, never double
using Quantity = std::uint64_t;

enum class Side : std::uint8_t { Buy, Sell };
enum class CommandKind : std::uint8_t { NewOrder, Cancel, Replace, Heartbeat };

// ---- DIMENSION 1: what the exchange says --------------------------------
enum class ExchangeOrderStatus : std::uint8_t {
  Unknown,  // not yet acknowledged, or state lost (pre-recovery)
  Pending,  // locally created, not yet confirmed live by exchange
  Live,     // exchange confirmed resting/working
  PartiallyFilled,
  Filled,
  Cancelled,
  Rejected,
  Expired
};

[[nodiscard]] constexpr bool isTerminal(ExchangeOrderStatus status) noexcept {
  // NOTE: Unknown and Pending are deliberately NOT terminal. An order we
  // have lost track of may still be live at the exchange.
  return status == ExchangeOrderStatus::Filled ||
         status == ExchangeOrderStatus::Cancelled ||
         status == ExchangeOrderStatus::Rejected ||
         status == ExchangeOrderStatus::Expired;
}

// ---- DIMENSION 2: what we have asked for and not yet heard back ---------
enum class PendingAction : std::uint8_t {
  None,     // no outstanding request in flight for this order
  New,      // NewOrder sent, awaiting ack/reject
  Replace,  // Replace sent, awaiting confirm/reject
  Cancel    // Cancel sent, awaiting confirm/reject
};

[[nodiscard]] const char* toString(ExchangeOrderStatus s) noexcept {
  switch (s) {
    case ExchangeOrderStatus::Unknown:
      return "Unknown";
    case ExchangeOrderStatus::Pending:
      return "Pending";
    case ExchangeOrderStatus::Live:
      return "Live";
    case ExchangeOrderStatus::PartiallyFilled:
      return "PartiallyFilled";
    case ExchangeOrderStatus::Filled:
      return "Filled";
    case ExchangeOrderStatus::Cancelled:
      return "Cancelled";
    case ExchangeOrderStatus::Rejected:
      return "Rejected";
    case ExchangeOrderStatus::Expired:
      return "Expired";
  }
  return "?";
}

[[nodiscard]] const char* toString(PendingAction a) noexcept {
  switch (a) {
    case PendingAction::None:
      return "None";
    case PendingAction::New:
      return "New";
    case PendingAction::Replace:
      return "Replace";
    case PendingAction::Cancel:
      return "Cancel";
  }
  return "?";
}

// ---- the record ----------------------------------------------------------
struct OrderRecord {
  ClientOrderId client_order_id{0};
  ExchangeOrderId exchange_order_id{0};  // 0 until the exchange acks
  InstrumentId instrument_id{0};
  Side side{Side::Buy};
  PriceTicks price{0};

  Quantity original_quantity{0};  // what we asked for
  Quantity leaves_quantity{0};    // still working at the exchange
  Quantity cum_quantity{0};       // executed so far
  // Invariant while live:  cum_quantity + leaves_quantity == original_quantity

  // The two orthogonal dimensions.
  ExchangeOrderStatus status{ExchangeOrderStatus::Pending};
  PendingAction pending_action{PendingAction::New};
};

struct NewOrderRequest {
  ClientOrderId client_order_id{0};
  InstrumentId instrument_id{0};
  Side side{Side::Buy};
  PriceTicks price{0};
  Quantity quantity{0};
};

struct OrderCommand {
  CommandKind kind{CommandKind::NewOrder};
  ClientOrderId client_order_id{0};
  NewOrderRequest new_order{};  // only meaningful when kind == NewOrder
};

// ---- the store ----------------------------------------------------------
class OrderStateStore {
 public:
  [[nodiscard]] bool canSend(const OrderCommand& command) const {
    switch (command.kind) {
      case CommandKind::NewOrder:
        return by_client_id_.find(command.client_order_id) ==
               by_client_id_.end();

      case CommandKind::Cancel:
      case CommandKind::Replace: {
        const auto* record = find(command.client_order_id);
        if (!record) return false;                     // unknown order
        if (isTerminal(record->status)) return false;  // already dead

        // NEW IN STEP 2 — the fix for step 1's bug. Only possible because
        // pending_action is a separate field from status.
        if (command.kind == CommandKind::Cancel &&
            record->pending_action == PendingAction::Cancel) {
          return false;  // already cancelling: do not duplicate
        }
        return true;
      }

      default:
        // Session traffic (heartbeats/logon) is governed by the session
        // state machine, not by per-order state. Not our business.
        return true;
    }
  }

  void onNewOrderAccepted(const NewOrderRequest& request) {
    OrderRecord record{};
    record.client_order_id = request.client_order_id;
    record.instrument_id = request.instrument_id;
    record.side = request.side;
    record.price = request.price;
    record.original_quantity = request.quantity;
    record.leaves_quantity = request.quantity;  // nothing filled yet
    record.cum_quantity = 0;
    record.status = ExchangeOrderStatus::Pending;
    record.pending_action = PendingAction::New;
    by_client_id_.emplace(record.client_order_id, record);
  }

  // Records that we put a Cancel/Replace on the wire. This is the call that
  // step 1 physically could not express.
  void onActionSent(ClientOrderId id, PendingAction action) {
    if (auto* record = find(id)) record->pending_action = action;
  }

  void onExchangeAck(ClientOrderId id, ExchangeOrderId exchange_id) {
    auto* record = find(id);
    if (!record) return;
    record->exchange_order_id = exchange_id;
    record->status = ExchangeOrderStatus::Live;
    record->pending_action = PendingAction::None;  // the New was answered
  }

  void onCancelConfirmed(ClientOrderId id) {
    auto* record = find(id);
    if (!record) return;
    record->status = ExchangeOrderStatus::Cancelled;
    record->pending_action = PendingAction::None;
    record->leaves_quantity = 0;  // nothing is working any more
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
    const auto* record = find(id);
    if (!record) return "unknown order";
    return std::string("status=") + toString(record->status) +
           " pending_action=" + toString(record->pending_action) +
           " cum=" + std::to_string(record->cum_quantity) +
           " leaves=" + std::to_string(record->leaves_quantity);
  }

 private:
  std::unordered_map<ClientOrderId, OrderRecord> by_client_id_;
};

// =============================================================================
// main() — replays step 1 Part B's duplicate-cancel scenario. This time the
// second cancel is correctly refused, because "Live" and "cancel in flight"
// are now two separate facts that can both be true at once.
// =============================================================================
int main() {
  OrderStateStore store;

  NewOrderRequest request{/*id=*/2, /*instrument=*/100, Side::Buy,
                          /*price=*/10500, /*qty=*/1000};
  OrderCommand new2{CommandKind::NewOrder, 2, request};

  std::cout << "=== the two orthogonal dimensions in action ===\n";
  std::cout << "  canSend(NewOrder 2)     = "
            << (store.canSend(new2) ? "true" : "false") << "\n";
  store.onNewOrderAccepted(request);
  std::cout << "  after local accept:  " << store.describe(2) << "\n";
  std::cout
      << "    -> note BOTH dimensions are meaningful: the exchange has said\n"
      << "       nothing (Pending) and we are waiting on a New (New).\n";

  store.onExchangeAck(2, /*exchange_id=*/555001);
  std::cout << "  after exchange ack:  " << store.describe(2) << "\n";
  std::cout
      << "    -> status advanced to Live, pending_action cleared to None,\n"
      << "       INDEPENDENTLY of each other.\n";

  OrderCommand cancel2{CommandKind::Cancel, 2, {}};
  std::cout << "\n  canSend(Cancel 2) #1    = "
            << (store.canSend(cancel2) ? "true (send it)" : "false") << "\n";
  store.onActionSent(2, PendingAction::Cancel);
  std::cout << "  cancel now on the wire: " << store.describe(2) << "\n";
  std::cout
      << "    -> THIS is the state step 1 could not represent: the exchange\n"
      << "       still says Live, and we have a Cancel outstanding.\n";

  std::cout << "\n  canSend(Cancel 2) #2    = "
            << (store.canSend(cancel2)
                    ? "true  <-- would be the step-1 bug"
                    : "false (correctly refused: already cancelling)")
            << "\n";

  // A Replace is still permitted here by this simple policy; step 3 and 4
  // will show why you may want to tighten that, and what the exchange does
  // when you race yourself.
  OrderCommand replace2{CommandKind::Replace, 2, {}};
  std::cout << "  canSend(Replace 2)      = "
            << (store.canSend(replace2) ? "true" : "false")
            << "  (permitted by this policy -- revisited in later steps)\n";

  store.onCancelConfirmed(2);
  std::cout << "\n  after cancel confirmed: " << store.describe(2) << "\n";
  std::cout << "  canSend(Cancel 2) again = "
            << (store.canSend(cancel2) ? "true (BAD)" : "false (terminal)")
            << "\n";

  std::cout << "\nstep2 OK\n";
  return 0;
}
