#include <algorithm>
#include <cstdint>
#include <deque>
#include <map>
#include <unordered_map>
#include <vector>

// [00 - 20 min] Baseline: std::map + std::deque + std::unordered_map
//       │
//       ▼
// [20 - 40 min] Hot-Path Fixes: NodePool + Intrusive Doubly-Linked List + Flat
// Index
//       │
//       ▼
// [40 - 60 min] Core Architecture: Flat Price Ladder + Two-Level Bitmaps + Zero
// Virtual Calls

using Price = std::int64_t;  // some derivatives can become negative and the
                             // arithmetic is safer
using Quantity = std::uint64_t;
using OrderId = std::uint64_t;   // number of orders is gargantuan
using ClientId = std::uint32_t;  // number of clients is much smaller

enum class Side : std::uint8_t { Buy, Sell };

enum class Status : std::uint8_t {
  Ok,
  InvalidQuantity,
  DuplicatedOrderId,
  UnknownOderID,
  NotOwner
};

[[nodiscard]] constexpr Side opposite(Side s) noexcept {
  return s == Side::Buy ? Side::Sell : Side::Buy;
}
// Si es buy el incoming debe ser superior
[[nodiscard]] constexpr bool crosses(Side side, Price incoming,
                                     Price resting) noexcept {
  return side == Side::Buy ? incoming >= resting : incoming <= resting;
}

// Represents an irreversible match between two participants.
// Passed to EventSink::on_trade
struct Trade {
  OrderId aggressor_id;
  OrderId resting_id;
  Price price;
  Quantity quantity;
};

// Decouples order matching engine from the market data publishing, and outbound
class IEventSink {
 public:
  virtual ~IEventSink() = 0;
  virtual void on_trade(const Trade& trade) = 0;
  virtual void on_reject(OrderId id, Status reason) = 0;
  virtual void on_cancel(OrderId id) = 0;
};

// descending order taking into consideration padding rules
// A passive limit order sitting on the book, providing liquidity and waiting
// for someone to match against it .
// The live state of an unfilled or partially filled order waiting on the book .
struct RestingOrder {
  OrderId order_id;
  Price Price;
  Quantity remaining;
  ClientId client_id;
  Side side;
};

// class PriceLevel {
//  public:
//   PriceLevel() = default;
//   ~PriceLevel() = default;

//   bool empty() const noexcept { return orders_.empty(); }
//   Quantity total_quantity() const noexcept { return total_quantity_; }

//   // Appends an incoming passive order to the back
//   void add(const RestingOrder& order) {
//     orders_.push_back(order);
//     total_quantity_ += order.remaining;
//   }
//   RestingOrder& front() noexcept { return orders_.front(); }
//   // Takes the oldest resting order from orders.front.  fill it with wanted
//   // if its reach 0 delete, and return how much of wanted was filled
//   Quantity fill_front(Quantity wanted) {
//     RestingOrder& resting = orders_.front();
//     const Quantity filled = std::min(wanted,resting.remaining);

//     resting.remaining -= filled;
//     total_quantity_ -= filled;

//     if (resting.remaining == 0) {
//       orders_.pop_front();
//     }
//     return filled;
//   }

//   // Handles cancellations. Scans the deque, removes the matching order,
//   // subtracts its unexecuted remaining
//   bool erase(OrderId id) {
//     for(auto it = orders_.begin();it != orders_.end();++it) {
//       if (it->order_id) {
//         total_quantity_ -= it->remaining;
//         orders_.erase(it);
//         return true;
//       }
//     }
//     return false;
//   }

//  private:
//   std::deque<RestingOrder> orders_;
//   Quantity total_quantity_ =
//       0;  // Market Depth / L2 Liquidity: The total volume available across
//       all
//           // market participants waiting to trade at that exact price level
// };

// Represent a deal done. Irreversible
struct Trade {
  OrderId aggressor_id;
  OrderId resting_id;
  Price price;
  Quantity quanity;
};

struct RestingOrder {
  OrderId order_id;
  Price price;
  Quantity quantity;
  ClientId client_id;
  Side side; // necessary??
};

// decouples the matching engine from the publishing or the outbound mechanisnm
class IEventSink {
  virtual ~IEventSink() = 0;
  virtual void on_trade(const Trade& trade) = 0;
  virtual void on_rejection(OrderId order_id,Status reason) = 0;
  virtual void on_cancel(OrderId order_id) = 0;
};

class PriceLevel {
public:



private:
  std::deque<
};






template<typename Compare>
class HalfBook {

};