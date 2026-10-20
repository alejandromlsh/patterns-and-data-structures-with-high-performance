#include <vector>
#include <array>
#include <cstdint>
#include <optional>
#include <algorithm>
#include <iostream>

enum class Side : std::uint8_t {
    Buy,
    Sell
};

struct Order {
    std::uint64_t id;
    Side          side;
    std::int32_t  price;    // integer ticks (e.g. cents)
    std::int32_t  quantity;
};

// Fixed-capacity ring buffer for FIFO at a price level.
template <typename T, std::size_t Capacity>
class RingBuffer {
public:
    bool empty() const noexcept { return size_ == 0; }
    bool full()  const noexcept { return size_ == Capacity; }
    std::size_t size() const noexcept { return size_; }

    bool push(const T& value) noexcept {
        if (full()) return false;
        buffer_[tail_] = value;
        tail_ = (tail_ + 1) % Capacity;
        ++size_;
        return true;
    }

    std::optional<T> front() const noexcept {
        if (empty()) return std::nullopt;
        return buffer_[head_];
    }

    void pop() noexcept {
        if (empty()) return;
        head_ = (head_ + 1) % Capacity;
        --size_;
    }

    T& front_ref() noexcept {
        return buffer_[head_];
    }

private:
    std::array<T, Capacity> buffer_{};
    std::size_t head_{0};
    std::size_t tail_{0};
    std::size_t size_{0};
};

template <std::size_t MaxOrdersPerLevel>
struct PriceLevel {
    RingBuffer<Order, MaxOrdersPerLevel> queue;

    bool has_orders() const noexcept {
        return !queue.empty();
    }

    Order& front() noexcept {
        return queue.front_ref();
    }

    void pop_front() noexcept {
        queue.pop();
    }

    bool add_order(const Order& order) noexcept {
        return queue.push(order);
    }
};

template <std::size_t MaxOrdersPerLevel>
class OrderBook {
public:
    OrderBook(std::int32_t min_price,
              std::int32_t max_price)
        : min_price_(min_price),
          max_price_(max_price),
          bid_levels_(static_cast<std::size_t>(max_price - min_price + 1)),
          ask_levels_(static_cast<std::size_t>(max_price - min_price + 1))
    {}

    void add_order(const Order& incoming) {
        if (incoming.side == Side::Buy) {
            match_buy(incoming);
        } else {
            match_sell(incoming);
        }
    }

    std::optional<std::int32_t> best_bid() const noexcept {
        for (std::int32_t p = max_price_; p >= min_price_; --p) {
            const auto idx = price_index(p);
            if (bid_levels_[idx].has_orders()) {
                return p;
            }
        }
        return std::nullopt;
    }

    std::optional<std::int32_t> best_ask() const noexcept {
        for (std::int32_t p = min_price_; p <= max_price_; ++p) {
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

    std::size_t price_index(std::int32_t price) const noexcept {
        return static_cast<std::size_t>(price - min_price_);
    }

    void match_buy(Order incoming) {
        // Match against existing asks (lowest ask upwards).
        for (std::int32_t p = min_price_; p <= incoming.price && incoming.quantity > 0; ++p) {
            auto idx = price_index(p);
            auto& level = ask_levels_[idx];
            while (level.has_orders() && incoming.quantity > 0) {
                Order& resting = level.front();
                const std::int32_t trade_qty =
                    std::min(incoming.quantity, resting.quantity);

                // For demo purposes, print the trade.
                std::cout << "TRADE: buy "
                          << trade_qty << " @ " << p
                          << " (incoming id " << incoming.id
                          << ", resting id " << resting.id << ")\n";

                incoming.quantity -= trade_qty;
                resting.quantity  -= trade_qty;

                if (resting.quantity == 0) {
                    level.pop_front();
                }
            }
        }

        // Remaining quantity becomes a resting bid.
        if (incoming.quantity > 0) {
            auto idx = price_index(incoming.price);
            bid_levels_[idx].add_order(incoming);
        }
    }

    void match_sell(Order incoming) {
        // Match against existing bids (highest bid downwards).
        for (std::int32_t p = max_price_; p >= incoming.price && incoming.quantity > 0; --p) {
            auto idx = price_index(p);
            auto& level = bid_levels_[idx];
            while (level.has_orders() && incoming.quantity > 0) {
                Order& resting = level.front();
                const std::int32_t trade_qty =
                    std::min(incoming.quantity, resting.quantity);

                std::cout << "TRADE: sell "
                          << trade_qty << " @ " << p
                          << " (incoming id " << incoming.id
                          << ", resting id " << resting.id << ")\n";

                incoming.quantity -= trade_qty;
                resting.quantity  -= trade_qty;

                if (resting.quantity == 0) {
                    level.pop_front();
                }
            }
        }

        // Remaining quantity becomes a resting ask.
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