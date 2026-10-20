// =============================================================================
// STEP 5 — RACES, TERMINAL-STATE PROTECTION, AND THE SECONDARY INDEX
//          (this is the version in the project)
// =============================================================================
//
// Everything from step 4 is unchanged. Each handler there was individually
// correct. This step fixes what happens when they arrive in an ORDER YOU DID
// NOT EXPECT -- which, on a real exchange connection, they eventually will.
//
// THE CENTRAL RACE: A FILL CROSSING YOUR CANCEL
//   Timeline, and note that nothing here is anyone's bug -- it is just the
//   speed of light:
//
//     t0  you send Cancel for order X, which is live for 1000
//     t1  the exchange, before it processes your cancel, matches X in full
//     t2  the exchange emits an execution report: filled 1000, leaves 0
//     t3  the exchange processes your cancel, finds nothing to cancel...
//     t4  ...and emits either a cancel-reject OR (on some venues) a cancel
//         acknowledgement referring to an order that is already gone
//
//   You receive the fill at t2 and the cancel response at t4. Your handlers
//   run in that order. In step 4, onCancelConfirmed() unconditionally wrote
//   status = Cancelled. So the sequence would be:
//       fill arrives   -> status = Filled       (TRUE: you traded 1000)
//       cancel arrives -> status = Cancelled    (FALSE: you own 1000 shares)
//
//   You have just erased a real, executed trade from your local view and
//   replaced it with "cancelled". Downstream, a strategy reading this store
//   believes it has no position when it has 1000 shares. This is the single
//   worst failure mode this component has, and the fix is three lines.
//
// THE FIX: TERMINAL STATES ARE ABSORBING
//   Once a status is terminal (Filled/Cancelled/Rejected/Expired), no later
//   message may move it to a DIFFERENT terminal state or back to a live one.
//   The general rule, stated the way you would say it in an interview:
//   "terminal states are absorbing -- state transitions are monotonic toward
//   terminality, and a late message can never resurrect or reclassify an
//   order that has already finished."
//
//   Note this is strictly stronger than special-casing the fill/cancel pair.
//   isTerminal() already exists (step 2); the fix is to consult it at the top
//   of every mutating inbound handler rather than inventing one bespoke
//   `if (status == Filled) return;` per handler. Fewer branches, and it
//   automatically covers combinations you didn't enumerate -- e.g. a late
//   duplicate fill arriving after a cancel, or an Expired arriving after a
//   Filled.
//
//   ONE DELIBERATE EXCEPTION, and it matters: a fill that arrives for an
//   order we already consider terminal is refused as a STATE change but is
//   still surfaced as an anomaly, not swallowed silently. "I refuse to
//   corrupt my state" and "I noticed something impossible happened" are
//   different responsibilities, and quietly dropping the second is how you
//   end up with an unexplained position break and no log to explain it.
//
// THE SECOND ADDITION: by_exchange_id_, A SECONDARY INDEX
//   Some inbound messages identify an order ONLY by the exchange's own id --
//   unsolicited cancels (the exchange pulled your order at end of session or
//   on a risk trip), mass-cancel confirmations, or reports arriving after a
//   reconnect where your original request correlation is gone. Your primary
//   map is keyed by OUR ClientOrderId, so those messages are unroutable
//   without a second map: ExchangeOrderId -> ClientOrderId.
//
//   Why a second map rather than re-keying the primary one on ExchangeOrderId:
//   the ExchangeOrderId does not exist until the exchange acknowledges. You
//   need to record and reason about an order strictly before that moment
//   (that is the whole point of step 3's local-accept edge), so the primary
//   key must be ours. The secondary index is populated lazily, exactly at
//   ack time, which is the first moment the exchange id is known.
//
//   The cost is the usual one for any denormalization: two structures that
//   can disagree. Keep the writes in one place (only onExchangeAck inserts)
//   so there is a single line to audit.
//
// WHAT YOU ARE LEARNING IN THIS STEP
//   1. That asynchronous duplex protocols produce message orderings you did
//      not design for, and that "correct handler, wrong order" is a real
//      class of bug distinct from a wrong handler.
//   2. The absorbing-terminal-state rule, and why applying it uniformly via
//      isTerminal() beats per-handler special cases.
//   3. That refusing a state change and reporting an anomaly are separate
//      duties, and you owe both.
//   4. Why the primary key must be yours and the exchange-id index must be
//      secondary and lazily populated.
//
// AFTER THIS STEP you have the component as it exists in the project's
// include/order_state_store.hpp: two orthogonal enums, the full OrderRecord,
// canSend() as the legality gate, the local-accept / wire-commit split,
// sequence tracking on both directions, all four inbound handlers, terminal
// absorption, and the dual index.
//
// COMPILE & RUN:
//   g++ -std=c++20 -Wall -Wextra -o step5 OrderStateStore5.cpp && ./step5
// =============================================================================

#include <cstdint>
#include <iostream>
#include <optional>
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
  std::uint64_t last_inbound_sequence{0};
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
  // ---- the legality gate (unchanged since step 4) -------------------------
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
        return true;  // session traffic: SessionStateMachine's business
    }
  }

  // ---- outbound lifecycle edges (unchanged since step 3) -----------------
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

  // ---- inbound handlers, now with terminal absorption --------------------
  void onExchangeAck(ClientOrderId id, ExchangeOrderId exchange_id,
                      std::uint64_t inbound_sequence) {
    auto* record = find(id);
    if (!record) return;
    if (isTerminal(record->status)) {              // NEW IN STEP 5
      reportAnomaly("ack for an already-terminal order", id, record->status);
      return;
    }
    record->exchange_order_id     = exchange_id;
    record->status                = ExchangeOrderStatus::Live;
    record->pending_action        = PendingAction::None;
    record->last_inbound_sequence = inbound_sequence;
    ++record->version;

    // NEW IN STEP 5: populate the secondary index. This is the FIRST moment
    // the exchange id exists, and this is the ONLY place that writes it.
    by_exchange_id_[exchange_id] = id;
  }

  void onExchangeReject(ClientOrderId id, std::uint64_t inbound_sequence) {
    auto* record = find(id);
    if (!record) return;
    if (isTerminal(record->status)) {              // NEW IN STEP 5
      reportAnomaly("reject for an already-terminal order", id, record->status);
      return;
    }
    // A reject answers the in-flight REQUEST, not the order (see step 4).
    if (record->pending_action == PendingAction::New) {
      record->status = ExchangeOrderStatus::Rejected;
      record->leaves_quantity = 0;
    }
    record->pending_action        = PendingAction::None;
    record->last_inbound_sequence = inbound_sequence;
    ++record->version;
  }

  void onExecution(ClientOrderId id, Quantity last_quantity, Quantity leaves_quantity,
                    std::uint64_t inbound_sequence) {
    auto* record = find(id);
    if (!record) return;

    // NEW IN STEP 5. Refuse the mutation, but DO surface it: a fill for an
    // order we think is finished is genuinely impossible and must be seen.
    if (isTerminal(record->status)) {
      reportAnomaly("execution for an already-terminal order", id, record->status);
      return;
    }

    record->cum_quantity   += last_quantity;
    record->leaves_quantity = leaves_quantity;
    record->status = (leaves_quantity == 0) ? ExchangeOrderStatus::Filled
                                             : ExchangeOrderStatus::PartiallyFilled;
    record->last_inbound_sequence = inbound_sequence;
    ++record->version;

    if (record->cum_quantity + record->leaves_quantity != record->original_quantity) {
      std::cout << "      [ANOMALY] order " << id << ": cum(" << record->cum_quantity
                 << ") + leaves(" << record->leaves_quantity << ") != original("
                 << record->original_quantity << ")\n";
    }
  }

  void onCancelConfirmed(ClientOrderId id, std::uint64_t inbound_sequence) {
    auto* record = find(id);
    if (!record) return;

    // >>> THE FIX FOR THE CENTRAL RACE <<<
    // A cancel confirmation arriving after the order already filled must not
    // overwrite Filled with Cancelled. Using isTerminal() rather than a
    // bespoke `== Filled` check also covers late duplicate cancels, and a
    // cancel landing after an Expired or Rejected.
    if (isTerminal(record->status)) {
      reportAnomaly("cancel confirm for an already-terminal order", id, record->status);
      return;
    }

    record->status                = ExchangeOrderStatus::Cancelled;
    record->pending_action        = PendingAction::None;
    record->leaves_quantity       = 0;
    record->last_inbound_sequence = inbound_sequence;
    ++record->version;
  }

  // NEW IN STEP 5: an unsolicited message that knows only the exchange's id.
  // Routed through the secondary index back to our own record.
  void onUnsolicitedCancel(ExchangeOrderId exchange_id, std::uint64_t inbound_sequence) {
    auto mapped = resolveExchangeId(exchange_id);
    if (!mapped) {
      std::cout << "      [ANOMALY] unsolicited cancel for unknown exchange id "
                 << exchange_id << "\n";
      return;
    }
    onCancelConfirmed(*mapped, inbound_sequence);
  }

  [[nodiscard]] std::optional<ClientOrderId> resolveExchangeId(ExchangeOrderId exchange_id) const {
    auto it = by_exchange_id_.find(exchange_id);
    return it == by_exchange_id_.end() ? std::nullopt
                                        : std::optional<ClientOrderId>(it->second);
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
           " v=" + std::to_string(r->version);
  }

  [[nodiscard]] std::size_t anomalyCount() const noexcept { return anomaly_count_; }

 private:
  void reportAnomaly(const char* what, ClientOrderId id, ExchangeOrderStatus status) {
    ++anomaly_count_;
    std::cout << "      [ANOMALY] " << what << ": order " << id
               << " is " << toString(status) << " -- mutation refused, event logged\n";
  }

  std::unordered_map<ClientOrderId, OrderRecord> by_client_id_;      // primary: OUR id
  std::unordered_map<ExchangeOrderId, ClientOrderId> by_exchange_id_;  // secondary, lazy
  std::size_t anomaly_count_{0};
};

static OrderCommand makeNew(ClientOrderId id, Quantity qty, RequestId rid) {
  return OrderCommand{CommandKind::NewOrder, id, rid,
                       {id, /*instrument=*/100, Side::Buy, /*price=*/10500, qty}};
}

// =============================================================================
// main() — runs the exact race that would corrupt step 4's store, then the
// secondary-index path.
// =============================================================================
int main() {
  OrderStateStore store;

  // ---- A: THE RACE. Fill lands, then the cancel response lands. ----------
  std::cout << "=== A: a fill crossing our cancel (the race step 4 got wrong) ===\n";
  auto new70 = makeNew(70, 1000, 9601);
  store.onAcceptedLocally(new70);
  store.onCommittedToWire(new70, 6001);
  store.onExchangeAck(70, /*exchange_id=*/777700, 8501);
  std::cout << "  live:                " << store.describe(70) << "\n";

  OrderCommand cancel70{CommandKind::Cancel, 70, 9602, {}};
  std::cout << "  canSend(Cancel 70)   = " << (store.canSend(cancel70) ? "true" : "false") << "\n";
  store.onCommittedToWire(cancel70, 6002);
  std::cout << "  cancel in flight:    " << store.describe(70) << "\n";

  std::cout << "  ...but the exchange already matched it in full:\n";
  store.onExecution(70, /*last=*/1000, /*leaves=*/0, 8502);
  std::cout << "  after the fill:      " << store.describe(70) << "\n";

  std::cout << "  ...NOW the cancel response arrives, referring to a dead order:\n";
  store.onCancelConfirmed(70, 8503);
  std::cout << "  after cancel confirm:" << store.describe(70) << "\n";
  std::cout << "    -> STILL Filled, cum still 1000. In step 4 this line would have\n"
             << "       said Cancelled with cum=1000 -- i.e. a real 1000-share trade\n"
             << "       reported as a cancellation.\n";

  // ---- B: a late duplicate fill, covered for free by the same rule -------
  std::cout << "\n=== B: a late duplicate execution report, same rule, no new code ===\n";
  store.onExecution(70, /*last=*/1000, /*leaves=*/0, 8504);
  std::cout << "  after duplicate fill:" << store.describe(70) << "\n";
  std::cout << "    -> cum was NOT doubled to 2000. isTerminal() covered a case we\n"
             << "       never wrote a special branch for.\n";

  // ---- C: the secondary index routing an unsolicited message -------------
  std::cout << "\n=== C: an unsolicited cancel that knows only the EXCHANGE's id ===\n";
  auto new80 = makeNew(80, 400, 9701);
  store.onAcceptedLocally(new80);
  store.onCommittedToWire(new80, 6010);
  store.onExchangeAck(80, /*exchange_id=*/777800, 8510);
  std::cout << "  live:                " << store.describe(80) << "\n";
  std::cout << "  resolveExchangeId(777800) -> client_order_id "
             << *store.resolveExchangeId(777800) << "\n";

  std::cout << "  exchange pulls it at session end, citing only id 777800:\n";
  store.onUnsolicitedCancel(/*exchange_id=*/777800, 8511);
  std::cout << "  after unsolicited:   " << store.describe(80) << "\n";
  std::cout << "    -> routed via the secondary index. Without it this message\n"
             << "       would be unattributable and silently dropped.\n";

  std::cout << "  an unsolicited cancel for an id we never acked:\n";
  store.onUnsolicitedCancel(/*exchange_id=*/999999, 8512);

  std::cout << "\n  total anomalies detected and logged: " << store.anomalyCount() << "\n";
  std::cout << "\nstep5 OK -- this matches include/order_state_store.hpp in the project\n";
  return 0;
}
