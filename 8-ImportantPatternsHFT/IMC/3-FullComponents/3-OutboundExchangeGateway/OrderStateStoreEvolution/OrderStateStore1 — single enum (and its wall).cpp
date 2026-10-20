// =============================================================================
// STEP 1 — THE NAIVE VERSION, AND THE WALL IT HITS
// =============================================================================
//
// WHAT IS OrderStateStore, AND WHY DOES IT EXIST AT ALL?
//
//   Your gateway sends orders to an exchange. The exchange sends messages
//   back (acknowledgements, rejections, fills, cancel confirmations). Those
//   two streams are ASYNCHRONOUS: you send a Cancel, and for some number of
//   microseconds you simply do not know whether the exchange got it, acted
//   on it, or is about to tell you the order already filled instead.
//
//   OrderStateStore is the gateway's LOCAL BELIEF about every order it sent
//   through THIS session. "Belief", not "truth" — the exchange holds the
//   truth; you hold a best-effort replica updated by inbound messages.
//
//   THE ONE QUESTION IT EXISTS TO ANSWER:
//       "Is it legal for me to send this command right now?"
//
//   That question sounds trivial. It is not. Consider:
//     - Cancelling an order you never sent -> the exchange rejects you, and
//       enough protocol violations get your session disconnected.
//     - Cancelling an order that already filled -> wasted rate budget, and
//       potentially a confusing reject you have to handle.
//     - Sending a SECOND cancel while the first is still in flight -> you
//       may get one confirmation and one reject, and now your local state
//       machine has to decide which one to believe.
//     - Replacing an order whose cancel is already in flight -> you are
//       racing yourself; the outcome depends on exchange-side ordering.
//
//   Each of those is a real production incident waiting to happen, and every
//   one of them is prevented by ONE well-designed local lookup before the
//   command is allowed to leave. That lookup is canSend().
//
//   WHAT IT IS NOT (say this out loud in an interview — it shows you know
//   where the component's boundaries are):
//     - NOT a firm-wide OMS. It knows only this session's orders.
//     - NOT the source of truth for PnL/accounting. Fills here are for
//       LOCAL DECISION-MAKING (may I still cancel?), not for booking.
//     - NOT a risk system. It says "this is protocol-legal", never
//       "this is a good idea".
//
// WHAT THIS STEP BUILDS
//   The simplest thing that could possibly work: a hash map from
//   ClientOrderId to a single status enum, plus a canSend() that checks it.
//   That's genuinely useful already — it catches "cancel an unknown order"
//   and "cancel a filled order".
//
// WHY A HASH MAP KEYED BY ClientOrderId (not a vector, not the exchange's id)
//   - ClientOrderId is OUR id. We know it the instant we create the order,
//     BEFORE the exchange has ever heard of it. The ExchangeOrderId does not
//     exist until the exchange acknowledges. So the primary key has to be
//     ours, or we couldn't record an order until after its first round trip.
//   - Lookups are by id and effectively random (any order can be cancelled
//     at any time), so we need O(1) keyed access, not iteration.
//   - In production you would replace std::unordered_map with an
//     open-addressing map over a pre-sized arena (no per-node allocation, far
//     better cache locality). That is a known, nameable optimization — but
//     get the STATE MACHINE right first, because a fast wrong answer is
//     still wrong.
//
// >>> THE WALL THIS STEP HITS (this is the whole point of step 1) <<<
//   A single status enum cannot express "the exchange says this order is
//   Live, AND I have a Cancel in flight that it hasn't answered yet."
//   Those are two INDEPENDENT facts. If you try to encode both in one enum
//   you must invent a value for every combination:
//       Live, Live_CancelInFlight, Live_ReplaceInFlight,
//       PartiallyFilled, PartiallyFilled_CancelInFlight,
//       PartiallyFilled_ReplaceInFlight, Pending_CancelInFlight, ...
//   That is a combinatorial explosion: (number of exchange states) x
//   (number of in-flight actions). Every new state or new action multiplies
//   the enum, and every transition function grows a new special case. Step 2
//   fixes this properly. Run this file's main() to watch the failure happen.
//
// WHAT YOU ARE LEARNING IN THIS STEP
//   1. Why the component exists and what single question it answers.
//   2. Why the primary key must be OUR id, not the exchange's.
//   3. That a single flat status enum is the obvious design and it is WRONG,
//      and specifically why — so that step 2's two-enum split feels
//      inevitable rather than arbitrary.
//
// COMPILE & RUN:
//   g++ -std=c++20 -Wall -Wextra -o step1 OrderStateStore1.cpp && ./step1
// =============================================================================

#include <cstdint>
#include <iostream>
#include <string>
#include <unordered_map>

// ---- vocabulary -------------------------------------------------------------
// Integer ids everywhere. Never floating point for anything that is a key or
// touches the wire: doubles break exact equality and hashing.
using ClientOrderId = std::uint64_t;  // assigned by US, unique per session/day
using ExchangeOrderId = std::uint64_t;  // assigned by the EXCHANGE on ack

enum class CommandKind : std::uint8_t { NewOrder, Cancel, Replace };

// The naive single-enum design. Read the "wall" note above before trusting it.
enum class OrderStatus : std::uint8_t {
  Pending,    // we created it locally; exchange hasn't confirmed
  Live,       // exchange confirmed it is resting/working
  Filled,     // fully executed
  Cancelled,  // cancel confirmed
  Rejected    // exchange refused it
};

[[nodiscard]] constexpr bool isTerminal(OrderStatus status) noexcept {
  // A terminal state is one the order can never leave. This predicate is the
  // single most reused piece of logic in the whole component: almost every
  // legality question reduces to "is this order still alive?"
  return status == OrderStatus::Filled || status == OrderStatus::Cancelled ||
         status == OrderStatus::Rejected;
}

[[nodiscard]] const char* toString(OrderStatus status) noexcept {
  switch (status) {
    case OrderStatus::Pending:
      return "Pending";
    case OrderStatus::Live:
      return "Live";
    case OrderStatus::Filled:
      return "Filled";
    case OrderStatus::Cancelled:
      return "Cancelled";
    case OrderStatus::Rejected:
      return "Rejected";
  }
  return "?";
}

// A command is just "what do I want to do, to which order".
struct OrderCommand {
  CommandKind kind{CommandKind::NewOrder};
  ClientOrderId client_order_id{0};
};

// ---- the store
// ---------------------------------------------------------------
class OrderStateStore {
 public:
  // THE central method. Everything else in this component exists to keep the
  // data that makes this answer correct.
  [[nodiscard]] bool canSend(const OrderCommand& command) const {
    switch (command.kind) {
      case CommandKind::NewOrder:
        // A NewOrder is legal only if we have never used this id. Reusing a
        // ClientOrderId within a session is a protocol violation on most
        // exchanges, and locally it would silently overwrite our own record.
        return orders_.find(command.client_order_id) == orders_.end();

      case CommandKind::Cancel:
      case CommandKind::Replace: {
        auto it = orders_.find(command.client_order_id);
        if (it == orders_.end()) return false;     // unknown order
        if (isTerminal(it->second)) return false;  // already dead
        return true;
      }
    }
    return false;
  }

  void onNewOrderAccepted(ClientOrderId id) {
    orders_[id] = OrderStatus::Pending;
  }
  void onExchangeAck(ClientOrderId id) { setIfPresent(id, OrderStatus::Live); }
  void onFilled(ClientOrderId id) { setIfPresent(id, OrderStatus::Filled); }
  void onCancelConfirmed(ClientOrderId id) {
    setIfPresent(id, OrderStatus::Cancelled);
  }
  void onRejected(ClientOrderId id) { setIfPresent(id, OrderStatus::Rejected); }

  [[nodiscard]] std::string describe(ClientOrderId id) const {
    auto it = orders_.find(id);
    return it == orders_.end() ? "unknown" : toString(it->second);
  }

 private:
  void setIfPresent(ClientOrderId id, OrderStatus status) {
    auto it = orders_.find(id);
    if (it != orders_.end()) it->second = status;
  }

  std::unordered_map<ClientOrderId, OrderStatus> orders_;
};

// =============================================================================
// main() — first shows the store working (it really does catch the easy bugs),
// then walks straight into the wall that motivates step 2.
// =============================================================================
int main() {
  OrderStateStore store;

  std::cout << "=== PART A: the naive store already catches real bugs ===\n";

  OrderCommand cancel_unknown{CommandKind::Cancel, 999};
  std::cout << "  cancel an order we never sent      -> canSend="
            << (store.canSend(cancel_unknown) ? "true  (BAD)"
                                              : "false (correctly refused)")
            << "\n";

  OrderCommand new1{CommandKind::NewOrder, 1};
  std::cout << "  send NewOrder(1)                   -> canSend="
            << (store.canSend(new1) ? "true (ok)" : "false") << "\n";
  store.onNewOrderAccepted(1);
  store.onExchangeAck(1);
  std::cout << "  order 1 is now " << store.describe(1) << "\n";

  OrderCommand new1_again{CommandKind::NewOrder, 1};
  std::cout << "  reuse ClientOrderId 1 for a NEW order -> canSend="
            << (store.canSend(new1_again) ? "true  (BAD)"
                                          : "false (correctly refused)")
            << "\n";

  OrderCommand cancel1{CommandKind::Cancel, 1};
  std::cout << "  cancel the live order 1             -> canSend="
            << (store.canSend(cancel1) ? "true (ok)" : "false") << "\n";

  store.onFilled(1);
  std::cout << "  ...order 1 fills, now " << store.describe(1) << "\n";
  std::cout << "  cancel the FILLED order 1           -> canSend="
            << (store.canSend(cancel1) ? "true  (BAD)"
                                       : "false (correctly refused)")
            << "\n";

  std::cout << "\n=== PART B: the wall — one enum cannot track an in-flight "
               "action ===\n";

  OrderCommand new2{CommandKind::NewOrder, 2};
  (void)store.canSend(new2);
  store.onNewOrderAccepted(2);
  store.onExchangeAck(2);
  std::cout << "  order 2 is " << store.describe(2) << "\n";

  OrderCommand cancel2{CommandKind::Cancel, 2};
  std::cout << "  first  cancel of order 2 -> canSend="
            << (store.canSend(cancel2) ? "true (ok, we send it)" : "false")
            << "\n";

  // We have now SENT a cancel. The exchange has not answered yet. Nothing in
  // our single-enum model changed, because "Live" is still the exchange's
  // last known status -- and there is nowhere to record "cancel in flight".
  std::cout << "  ...cancel is on the wire, exchange has NOT replied yet\n";
  std::cout << "  order 2 is still recorded as " << store.describe(2)
            << " -- we have NO WAY to know a cancel is outstanding\n";

  std::cout << "  second cancel of order 2 -> canSend="
            << (store.canSend(cancel2) ? "true  <-- THE BUG" : "false") << "\n";
  std::cout
      << "\n  We just sent a duplicate cancel. Consequences: wasted rate\n"
      << "  budget, an avoidable reject to handle, and two replies for one\n"
      << "  intent. To fix it with ONE enum we would need to invent\n"
      << "  Live_CancelInFlight, PartiallyFilled_CancelInFlight,\n"
      << "  Live_ReplaceInFlight, ... i.e. one value per (status x action)\n"
      << "  pair. That is the combinatorial explosion step 2 avoids.\n";

  std::cout << "\nstep1 OK\n";
  return 0;
}
