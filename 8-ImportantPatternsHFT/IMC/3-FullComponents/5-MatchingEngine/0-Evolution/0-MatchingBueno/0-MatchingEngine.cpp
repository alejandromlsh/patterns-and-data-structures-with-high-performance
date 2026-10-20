#include <algorithm>
#include <cstdint>
#include <map>
#include <deque>
#include <unordered_map>
#include <vector>

/*
  - Mejoras: elimitar el std::queue para los PRice Level, eliminar
*/

using Price    = std::int64_t;
using Quantity = std::uint64_t;
using OrderId  = std::uint64_t;
using ClientId = std::uint32_t;

enum class Side   : std::uint8_t { Buy, Sell };
enum class Status : std::uint8_t { Ok, InvalidQuantity, DuplicateOrderId, UnknownOrderId, NotOwner };

[[nodiscard]] constexpr Side opposite(Side s) noexcept {
    return s == Side::Buy ? Side::Sell : Side::Buy;
}

[[nodiscard]] constexpr bool crosses(Side side, Price incoming, Price resting) noexcept {
    return side == Side::Buy ? incoming >= resting : incoming <= resting;
}

struct Trade {
    OrderId aggressor_id;
    OrderId resting_id;
    Price price;
    Quantity quantity;
};

struct EventSink {
    virtual ~EventSink() = default;
    virtual void on_trade(const Trade& trade) = 0;
    virtual void on_reject(OrderId id, Status reason) = 0;
    virtual void on_cancel(OrderId id) = 0;
};

struct RestingOrder {
    OrderId id;
    ClientId client;
    Price price;
    Side side;
    Quantity remaining;
};

class PriceLevel {
public:
    [[nodiscard]] bool empty() const noexcept { return orders_.empty(); }
    [[nodiscard]] Quantity total_quantity() const noexcept { return total_quantity_; }

    void add(const RestingOrder& order) {
        orders_.push_back(order);
        total_quantity_ += order.remaining;
    }

    [[nodiscard]] RestingOrder& front() noexcept { return orders_.front(); }

    Quantity fill_front(Quantity wanted) {
        RestingOrder& resting = orders_.front();
        const Quantity filled = std::min(wanted, resting.remaining);
        resting.remaining -= filled;
        total_quantity_ -= filled;
        if (resting.remaining == 0) {
            orders_.pop_front();
        }
        return filled;
    }

    bool erase(OrderId id) {
        for (auto it = orders_.begin(); it != orders_.end(); ++it) {
            if (it->id == id) {
                total_quantity_ -= it->remaining;
                orders_.erase(it);
                return true;
            }
        }
        return false;
    }

private:
    std::deque<RestingOrder> orders_;
    Quantity total_quantity_ = 0;
};

template <typename Compare>
class HalfBook {
public:
    [[nodiscard]] bool empty() const noexcept { return levels_.empty(); }

    [[nodiscard]] bool best_price(Price& out) const noexcept {
        if (levels_.empty()) return false;
        out = levels_.begin()->first;
        return true;
    }

    void add(Price price, const RestingOrder& order) {
        levels_[price].add(order);
    }

    struct FillResult {
        OrderId resting_id;
        ClientId resting_client;
        Price price;
        Quantity filled;
        bool resting_completed;
    };

    FillResult fill_best(Quantity wanted) {
        auto it = levels_.begin();
        Price level_price = it->first;
        PriceLevel& level = it->second;

        RestingOrder& resting = level.front();
        OrderId r_id = resting.id;
        ClientId r_client = resting.client;

        Quantity filled = level.fill_front(wanted);
        bool completed = (level.empty() || level.front().id != r_id);

        if (level.empty()) {
            levels_.erase(it);
        }
        return {r_id, r_client, level_price, filled, completed};
    }

    void erase(Price price, OrderId id) {
        auto it = levels_.find(price);
        if (it != levels_.end()) {
            it->second.erase(id);
            if (it->second.empty()) {
                levels_.erase(it);
            }
        }
    }

private:
    std::map<Price, PriceLevel, Compare> levels_;
};

class MatchingEngine {
public:
    explicit MatchingEngine(EventSink& sink) : sink_(sink) {}

    Status on_new_order(OrderId id, ClientId client, Side side, Price price, Quantity qty) {
        if (qty == 0) {
            sink_.on_reject(id, Status::InvalidQuantity);
            return Status::InvalidQuantity;
        }
        if (order_index_.find(id) != order_index_.end()) {
            sink_.on_reject(id, Status::DuplicateOrderId);
            return Status::DuplicateOrderId;
        }

        Quantity remaining = qty;

        if (side == Side::Buy) {
            remaining = match_against(asks_, id, side, price, remaining);
            if (remaining > 0) {
                bids_.add(price, {id, client, price, side, remaining});
                order_index_[id] = {client, price, side};
            }
        } else {
            remaining = match_against(bids_, id, side, price, remaining);
            if (remaining > 0) {
                asks_.add(price, {id, client, price, side, remaining});
                order_index_[id] = {client, price, side};
            }
        }
        return Status::Ok;
    }

    Status on_cancel(OrderId id, ClientId client) {
        auto it = order_index_.find(id);
        if (it == order_index_.end()) {
            sink_.on_reject(id, Status::UnknownOrderId);
            return Status::UnknownOrderId;
        }

        const OrderMeta& meta = it->second;
        if (meta.client != client) {
            sink_.on_reject(id, Status::NotOwner);
            return Status::NotOwner;
        }

        if (meta.side == Side::Buy) {
            bids_.erase(meta.price, id);
        } else {
            asks_.erase(meta.price, id);
        }

        order_index_.erase(it);
        sink_.on_cancel(id);
        return Status::Ok;
    }

private:
    struct OrderMeta {
        ClientId client;
        Price price;
        Side side;
    };

    template <typename OppositeBook>
    Quantity match_against(OppositeBook& opp_book, OrderId aggressor_id, Side side, Price price, Quantity remaining) {
        Price best_opp_price = 0;
        while (remaining > 0 && opp_book.best_price(best_opp_price) && crosses(side, price, best_opp_price)) {
            auto fill = opp_book.fill_best(remaining);
            remaining -= fill.filled;

            if (fill.resting_completed) {
                order_index_.erase(fill.resting_id);
            }

            sink_.on_trade({
                .aggressor_id = aggressor_id,
                .resting_id = fill.resting_id,
                .price = fill.price,
                .quantity = fill.filled
            });
        }
        return remaining;
    }

    HalfBook<std::greater<Price>> bids_;
    HalfBook<std::less<Price>>    asks_;
    std::unordered_map<OrderId, OrderMeta> order_index_;
    EventSink& sink_;
};

#include <iostream>
#include <cassert>

struct PrintSink final : EventSink {
    void on_trade(const Trade& t) override {
        std::cout << "[TRADE] Aggressor " << t.aggressor_id 
                  << " matched Resting " << t.resting_id 
                  << " | Price: " << t.price 
                  << " | Qty: " << t.quantity << "\n";
        trade_count++;
    }

    void on_reject(OrderId id, Status reason) override {
        std::cout << "[REJECT] Order " << id << " rejected (code " 
                  << static_cast<int>(reason) << ")\n";
        reject_count++;
    }

    void on_cancel(OrderId id) override {
        std::cout << "[CANCEL] Order " << id << " successfully cancelled\n";
        cancel_count++;
    }

    int trade_count = 0;
    int reject_count = 0;
    int cancel_count = 0;
};

int main() {
    PrintSink sink;
    MatchingEngine engine(sink);

    // 1. Insert resting sell orders (Asks)
    assert(engine.on_new_order(1, 10, Side::Sell, 101, 100) == Status::Ok);
    assert(engine.on_new_order(2, 20, Side::Sell, 101, 50)  == Status::Ok);
    assert(engine.on_new_order(3, 30, Side::Sell, 102, 200) == Status::Ok);

    // 2. Reject duplicate OrderId
    assert(engine.on_new_order(1, 10, Side::Sell, 105, 50) == Status::DuplicateOrderId);

    // 3. Reject cancellation from unauthorized client (NotOwner)
    assert(engine.on_cancel(2, 99) == Status::NotOwner);

    // 4. Successful cancellation
    assert(engine.on_cancel(2, 20) == Status::Ok);

    // 5. Aggressive buy sweeping across price levels
    // Book has: Order 1 (100 @ 101) and Order 3 (200 @ 102)
    // Buy 150 @ 102 fills 100 @ 101, then 50 @ 102 (Order 3 leaves 150)
    assert(engine.on_new_order(4, 40, Side::Buy, 102, 150) == Status::Ok);

    // 6. Passive buy resting on the Bid side
    assert(engine.on_new_order(5, 50, Side::Buy, 99, 80) == Status::Ok);

    assert(sink.trade_count == 2);
    assert(sink.reject_count == 2);
    assert(sink.cancel_count == 1);

    std::cout << "All matching engine invariants and flows verified successfully.\n";
    return 0;
}