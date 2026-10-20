#include <cstdint>
#include <type_traits>
#include <array>
#include <vector>
#include <optional>

#include <iostream>


enum class Side : uint8_t  {
  Buy,
  Sell
};


// Order
struct Order {
  std::uint64_t id;
  Side side;
  std::uint32_t price;
  std::uint32_t quantity;
};

/// aux ring buffer

template<typename T, std::size_t Capacity>
    requires (((Capacity - 1) & Capacity) == 0)
class RingBuffer {

  bool empty() {return head_ == tail_;}
  bool full() {return (head_ - tail_) == Capacity;}


  bool push(const T& value) {
    if ((head_ - tail_) == Capacity) return false;

    buffer_[head_ & mask_] = value;
    ++head_;
    return true;
  }

  void pop() {
    if (head_ == tail_) return;
    ++tail_;
  }

  // oldest element is at tail
  T& front() {
    return buffer_[tail_ & mask_];
  }

private:
  std::array<T,Capacity> buffer_{};
  std::size_t tail_{0};
  std::size_t head_{0};

  std::size_t mask_ = (Capacity - 1);
};

/// BEtter called A price level. Here are all orders ordered by time of arrival for one price level.
template<std::size_t MaxOrdersPerLevel>
struct PriceLevel {
  RingBuffer<Order,MaxOrdersPerLevel> order_queue;

  bool has_orders() const noexcept {return !order_queue.empty();}

  void add_order(const Order & order) noexcept {
    order_queue.push(order);
  }

  Order& front() noexcept {
    return order_queue.front();
  }

  void pop() noexcept {
    order_queue.pop();
  }
};

template<std::size_t MaxOrdersPerLevel>
class OrderBook {
public:
  OrderBook(std::int32_t min_price, std::int32_t max_price) :
    min_price_{min_price},
    max_price_{max_price},
    bid_levels_(static_cast<std::size_t>(max_price - min_price + 1)),
    ask_levels_(static_cast<std::size_t>(max_price - min_price + 1)) {

    }

  void add_order(const Order& incoming) {
    if (incoming.side == Side::Buy) {
      match_buy(incoming);
    } else  {
      match_sell(incoming);
    }
  }

  std::optional<std::int32_t> best_bid() const noexcept {
    for (std::int32_t p = max_price_;p >= min_price_;--p) {
      const auto idx = price_index(p);
      if (bid_levels_[idx].has_orders()) {
        return p;
      }
    }
    return std::nullopt;
  }

  std::optional<std::int32_t> best_ask() const noexcept {
    for (std::int32_t p = min_price_; p <= max_price_;++p) {
      const auto idx = price_index(p);
      if (ask_levels_[idx].has_orders()) {
        return p;
      }
    }
    return std::nullopt;
  }
private:
  std::int32_t min_price_;
  std::int32_t max_price_;

  std::vector<PriceLevel<MaxOrdersPerLevel>> bid_levels_;
  std::vector<PriceLevel<MaxOrdersPerLevel>> ask_levels_;

  // min price is set to 0 index
  std::size_t price_index(std::int32_t price) const noexcept {
    return static_cast<std::size_t>(price - min_price_);
  }

  void match_buy(Order incoming) {
    // match against ask. Lowest price the seller will accept/
    // lowest ask upwards
    for (std::int32_t p = min_price_;p <= incoming.price && incoming.quantity > 0;++p) {
      auto idx = price_index(p);
      auto & level = ask_levels_[idx]; // coges el FIFO
      while(level.has_orders() && incoming.quantity > 0) {
        Order& resting =  level.front();
        const std::int32_t trade_qty = std::min(incoming.quantity,resting.quantity);

        incoming.quantity -= trade_qty;
        resting.quantity -= trade_qty;

        if (resting.quantity == 0) {
          level.pop();
        }
      }
    }
     // Any remaining quantity becomes a resting bid at incoming.price.z
     // idx aqui esta fuera del loop. NEcesitamos simplemente calcular donde insertar esto
     if (incoming.quantity > 0) {
      auto idx = price_index(incoming.price);
      bid_levels_[idx].add_order(incoming);
     }
  }

  void match_sell(Order incoming) {
    // match against bid
    for (std::int32_t p = max_price_; p >= incoming.price && incoming.quantity > 0;--p) {
      auto idx = price_index(p);
      auto &level = bid_levels_[idx];

      while (level.has_orders() && incoming.quantity > 0) {
        Order& resting = level.front();
        const std::int32_t trade_qty = std::min(incoming.quantity,resting.quantity);

        incoming.quantity -= trade_qty;
        resting.quantity -= trade_qty;

        if (resting.quantity == 0) {
          level.pop();
        }
      }
    }
    // Remaining quantities will become resting
    if (incoming.quantity > 0) {
      auto idx = price_index(incoming.price);
      ask_levels_[idx].add_order(incoming);
    }
  }
};













int main() {
    // Price range [100, 120] (e.g. 1.00 to 1.20).
    constexpr std::int32_t min_price = 100;
    constexpr std::int32_t max_price = 120;

    // Each price level can hold up to 32 resting orders.
    OrderBook<32> book(min_price, max_price);

    // Simple test: insert ~100 orders.
    std::uint64_t next_id = 1;

    // Seed some resting bids and asks.
    for (int i = 0; i < 50; ++i) {
        Order bid{
            next_id++,
            Side::Buy,
            static_cast<std::int32_t>(100 + (i % 5)), // 100-104
            10
        };
        book.add_order(bid);
    }

    for (int i = 0; i < 50; ++i) {
        Order ask{
            next_id++,
            Side::Sell,
            static_cast<std::int32_t>(105 + (i % 5)), // 105-109
            10
        };
        book.add_order(ask);
    }

    // Now send some aggressive orders that should cross the spread.
    for (int i = 0; i < 10; ++i) {
        Order aggressive_buy{
            next_id++,
            Side::Buy,
            110,   // higher than many asks
            25
        };
        book.add_order(aggressive_buy);
    }

    for (int i = 0; i < 10; ++i) {
        Order aggressive_sell{
            next_id++,
            Side::Sell,
            100,   // lower than many bids
            25
        };
        book.add_order(aggressive_sell);
    }

    auto bb = book.best_bid();
    auto ba = book.best_ask();

    std::cout << "Final best bid: ";
    if (bb) std::cout << *bb << "\n";
    else    std::cout << "None\n";

    std::cout << "Final best ask: ";
    if (ba) std::cout << *ba << "\n";
    else    std::cout << "None\n";

    return 0;
}