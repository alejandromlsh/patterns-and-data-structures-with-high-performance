#include <cstdint>
#include <cstdio>
#include <map>
#include <string>
#include <vector>

using Price = std::int64_t;
using Quantity = std::uint64_t;
using OrderId = std::uint64_t;
using ClientId = std::uint32_t;
using Timestamp = std::int64_t;

constexpr OrderId kInvalidOrderId = 0;
constexpr ClientId kInvalidClientId = 0;

enum class Side : std::uint8_t { Buy = 0, Sell = 1 };

[[nodiscard]] constexpr Side opposite(Side s) noexcept {
  return s == Side::Buy ? Side::Sell : Side::Buy;
}

[[nodiscard]] constexpr bool crosses(Side aggressor_side, Price aggressor_limit,
                                     Price resting_price) noexcept {
  return aggressor_side == Side::Buy ? (aggressor_limit >= resting_price)
                                     : (aggressor_limit <= resting_price);
}

// Better for a buyer means HIGHER. And for a seller it means LOWER
[[nodiscard]] constexpr bool better_price(Side s, Price a, Price b) noexcept {
  return s == Side::Buy ? (a > b) : (a < b);
}

enum class Status : std::uint8_t {
  Ok = 0,
  ZeroQuantity,
  DuplicateOrderId,
  UnknownOrderId,
  NotOrderOwner,
  BookFull,
  PriceOutOfBand
};

[[nodiscard]] constexpr bool ok(Status s) noexcept { return s == Status::Ok; }



