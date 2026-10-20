#include <algorithm>
#include <cstdint>
#include <map>
#include <vector>

using Price = std::int64_t;
using Quantity = std::uint64_t;
using OrderId = std::uint64_t;
using ClientId = std::uint32_t;

enum class Side : std::uint8_t { Buy, Sell };

enum class Status : std::uint8_t {
  Ok,
  InvalidQuanity,
  DuplicateOrderId,
  UnkownOrderId,
  NotOwner
};

[[nodiscard]] constexpr Side opposite(Side side) noexcept {
  return side == Side::Buy ? Side::Sell : Side::Buy;
}

[[nodiscard]] constexpr bool crosses(Side incoming_side, Price incoming_limit,
                                     Price resting_price) noexcept {
  return incoming_side == Side::Buy ? incoming_limit >= resting_price
                                    : incoming_limit <= resting_price;
}

struct NewOrder {
  OrderId order_id;
  ClientId client_id;
  Side side;
  Price price;
  Quantity quantity;
};

struct RestingOrder {
  OrderId order_id;
  ClientId client_id;
  Quantity remaining;
};

struct Trade {
  OrderId aggressor_id;
  OrderId resting_id;
  Price price;
  Quantity quantity;
};

struct IEventSink {
  virtual ~EventSink() = default;
  virtual void on_trade(const Trade& trade) = 0;
  virtual void on_reject(OrderId id, Status reason) = 0;
  virtual void on_cancel(OrderId id) = 0;
};



