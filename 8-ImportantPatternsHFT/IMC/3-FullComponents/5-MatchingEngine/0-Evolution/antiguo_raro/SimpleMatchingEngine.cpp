#include <algorithm>
#include <cstdint>
#include <map>
#include <vector>
#include <functional>

using Price = std::int64_t;
using Quantity = std::uint64_t;
using OrderId = std::uint64_t;
using ClientId = std::uint32_t;

enum class Side : std::uint8_t {
    Buy,
    Sell
};

enum class Status : std::uint8_t {
    Ok,
    InvalidQuantity,
    DuplicateOrderId,
    UnknownOrderId,
    NotOwner
};

[[nodiscard]] constexpr Side opposite(Side side) noexcept {
    return side == Side::Buy ? Side::Sell : Side::Buy;
}

[[nodiscard]] constexpr bool crosses(Side incoming_side,
                                     Price incoming_limit,
                                     Price resting_price) noexcept {
    return incoming_side == Side::Buy
        ? incoming_limit >= resting_price
        : incoming_limit <= resting_price;
}

struct NewOrder {
    OrderId id;
    ClientId client;
    Side side;
    Price price;
    Quantity quantity;
};

struct RestingOrder {
    OrderId id;
    ClientId client;
    Quantity remaining;
};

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

struct RecordingSink final : EventSink {
    void on_trade(const Trade& trade) override {
        trades.push_back(trade);
    }

    void on_reject(OrderId id, Status reason) override {
        rejects.push_back({id, reason});
    }

    void on_cancel(OrderId id) override {
        cancels.push_back(id);
    }

    struct Reject {
        OrderId id;
        Status reason;
    };

    std::vector<Trade> trades;
    std::vector<Reject> rejects;
    std::vector<OrderId> cancels;
};

class PriceLevel {
public:
    [[nodiscard]] bool empty() const noexcept {
        return orders_.empty();
    }

    [[nodiscard]] Quantity total_quantity() const noexcept {
        return total_quantity_;
    }

    void add(const RestingOrder& order) {
        orders_.push_back(order);
        total_quantity_ += order.remaining;
    }

    [[nodiscard]] const RestingOrder* front() const noexcept {
        return orders_.empty() ? nullptr : &orders_.front();
    }

    Quantity fill_front(Quantity wanted) {
        RestingOrder& resting = orders_.front();

        const Quantity filled = std::min(wanted, resting.remaining);

        resting.remaining -= filled;
        total_quantity_ -= filled;

        if (resting.remaining == 0) {
            orders_.erase(orders_.begin());
        }

        return filled;
    }

    [[nodiscard]] std::size_t find(OrderId id) const noexcept {
        for (std::size_t i = 0; i < orders_.size(); ++i) {
            if (orders_[i].id == id) {
                return i;
            }
        }

        return kNotFound;
    }

    [[nodiscard]] const RestingOrder* at(std::size_t index) const noexcept {
        return index < orders_.size() ? &orders_[index] : nullptr;
    }

    Quantity erase(std::size_t index) {
        const Quantity remaining = orders_[index].remaining;

        total_quantity_ -= remaining;
        orders_.erase(orders_.begin() + static_cast<std::ptrdiff_t>(index));

        return remaining;
    }

    static constexpr std::size_t kNotFound =
        static_cast<std::size_t>(-1);

private:
    std::vector<RestingOrder> orders_;
    Quantity total_quantity_ = 0;
};

class BookSide {
public:
    using BidLevels = std::map<Price, PriceLevel, std::greater<Price>>;
    using AskLevels = std::map<Price, PriceLevel, std::less<Price>>;

    explicit BookSide(Side side)
        : side_(side) {}

    [[nodiscard]] bool empty() const noexcept {
        return side_ == Side::Buy ? bids_.empty() : asks_.empty();
    }

    [[nodiscard]] bool best_price(Price& result) const noexcept {
        if (empty()) {
            return false;
        }

        result = side_ == Side::Buy
            ? bids_.begin()->first
            : asks_.begin()->first;

        return true;
    }

    void rest(Price price, const RestingOrder& order) {
        if (side_ == Side::Buy) {
            bids_[price].add(order);
        } else {
            asks_[price].add(order);
        }
    }

    struct Fill {
        OrderId resting_id = 0;
        ClientId resting_client = 0;
        Price price = 0;
        Quantity quantity = 0;
    };

    [[nodiscard]] Fill fill_best(Quantity wanted) {
        if (side_ == Side::Buy) {
            return fill_best_from(bids_, wanted);
        }

        return fill_best_from(asks_, wanted);
    }

    struct FoundOrder {
        bool found = false;
        ClientId client = 0;
    };

    [[nodiscard]] FoundOrder find(OrderId id) const {
        return side_ == Side::Buy
            ? find_in(bids_, id)
            : find_in(asks_, id);
    }

    [[nodiscard]] bool erase(OrderId id) {
        if (side_ == Side::Buy) {
            return erase_from(bids_, id);
        }

        return erase_from(asks_, id);
    }

private:
    template <typename Levels>
    static Fill fill_best_from(Levels& levels, Quantity wanted) {
        auto level_it = levels.begin();
        PriceLevel& level = level_it->second;

        const RestingOrder* resting = level.front();

        Fill result;
        result.resting_id = resting->id;
        result.resting_client = resting->client;
        result.price = level_it->first;
        result.quantity = level.fill_front(wanted);

        if (level.empty()) {
            levels.erase(level_it);
        }

        return result;
    }

    template <typename Levels>
    static FoundOrder find_in(const Levels& levels, OrderId id) {
        for (const auto& [price, level] : levels) {
            (void)price;

            const std::size_t slot = level.find(id);
            if (slot != PriceLevel::kNotFound) {
                return {true, level.at(slot)->client};
            }
        }

        return {};
    }

    template <typename Levels>
    static bool erase_from(Levels& levels, OrderId id) {
        for (auto it = levels.begin(); it != levels.end(); ++it) {
            PriceLevel& level = it->second;

            const std::size_t slot = level.find(id);
            if (slot == PriceLevel::kNotFound) {
                continue;
            }

            level.erase(slot);

            if (level.empty()) {
                levels.erase(it);
            }

            return true;
        }

        return false;
    }

    Side side_;
    BidLevels bids_;
    AskLevels asks_;
};

class MatchingEngine {
public:
    explicit MatchingEngine(EventSink& sink)
        : bids_(Side::Buy),
          asks_(Side::Sell),
          sink_(sink) {}

    [[nodiscard]] Status on_new_order(const NewOrder& order) {
        if (order.quantity == 0) {
            sink_.on_reject(order.id, Status::InvalidQuantity);
            return Status::InvalidQuantity;
        }

        if (find(order.id).found) {
            sink_.on_reject(order.id, Status::DuplicateOrderId);
            return Status::DuplicateOrderId;
        }

        Quantity remaining = order.quantity;
        BookSide& opposite_book = side_mut(opposite(order.side));

        Price best_opposite_price = 0;

        while (remaining > 0 &&
               opposite_book.best_price(best_opposite_price) &&
               crosses(order.side, order.price, best_opposite_price)) {
            const BookSide::Fill fill = opposite_book.fill_best(remaining);

            remaining -= fill.quantity;

            sink_.on_trade({
                .aggressor_id = order.id,
                .resting_id = fill.resting_id,
                .price = fill.price,
                .quantity = fill.quantity
            });
        }

        if (remaining > 0) {
            side_mut(order.side).rest(
                order.price,
                RestingOrder{
                    .id = order.id,
                    .client = order.client,
                    .remaining = remaining
                }
            );
        }

        return Status::Ok;
    }

    [[nodiscard]] Status on_cancel(OrderId id, ClientId client) {
        for (Side book_side : {Side::Buy, Side::Sell}) {
            const BookSide::FoundOrder order = side(book_side).find(id);

            if (!order.found) {
                continue;
            }

            if (order.client != client) {
                sink_.on_reject(id, Status::NotOwner);
                return Status::NotOwner;
            }

            side_mut(book_side).erase(id);
            sink_.on_cancel(id);

            return Status::Ok;
        }

        sink_.on_reject(id, Status::UnknownOrderId);
        return Status::UnknownOrderId;
    }

private:
    [[nodiscard]] BookSide& side_mut(Side side) noexcept {
        return side == Side::Buy ? bids_ : asks_;
    }

    [[nodiscard]] const BookSide& side(Side side) const noexcept {
        return side == Side::Buy ? bids_ : asks_;
    }

    [[nodiscard]] BookSide::FoundOrder find(OrderId id) const {
        const BookSide::FoundOrder in_bids = bids_.find(id);

        if (in_bids.found) {
            return in_bids;
        }

        return asks_.find(id);
    }

    BookSide bids_;
    BookSide asks_;
    EventSink& sink_;
};

#include <cassert>
#include <iostream>

int main() {
    RecordingSink sink;
    MatchingEngine engine(sink);

    // Rest two sells at 100, then one sell at 101.
    assert(engine.on_new_order({
        .id = 1,
        .client = 10,
        .side = Side::Sell,
        .price = 100,
        .quantity = 10
    }) == Status::Ok);

    assert(engine.on_new_order({
        .id = 2,
        .client = 20,
        .side = Side::Sell,
        .price = 100,
        .quantity = 7
    }) == Status::Ok);

    assert(engine.on_new_order({
        .id = 3,
        .client = 30,
        .side = Side::Sell,
        .price = 101,
        .quantity = 5
    }) == Status::Ok);

    // Buy 20 at 101:
    // - fills order 1: 10 @ 100
    // - fills order 2:  7 @ 100
    // - fills order 3:  3 @ 101
    // Order 3 should have 2 remaining.
    assert(engine.on_new_order({
        .id = 4,
        .client = 40,
        .side = Side::Buy,
        .price = 101,
        .quantity = 20
    }) == Status::Ok);

    assert(sink.trades.size() == 3);

    assert(sink.trades[0].aggressor_id == 4);
    assert(sink.trades[0].resting_id == 1);
    assert(sink.trades[0].price == 100);
    assert(sink.trades[0].quantity == 10);

    assert(sink.trades[1].aggressor_id == 4);
    assert(sink.trades[1].resting_id == 2);
    assert(sink.trades[1].price == 100);
    assert(sink.trades[1].quantity == 7);

    assert(sink.trades[2].aggressor_id == 4);
    assert(sink.trades[2].resting_id == 3);
    assert(sink.trades[2].price == 101);
    assert(sink.trades[2].quantity == 3);

    // Order 3 is still live with 2 quantity, so a different client cannot cancel it.
    assert(engine.on_cancel(3, 999) == Status::NotOwner);

    assert(sink.rejects.size() == 1);
    assert(sink.rejects[0].id == 3);
    assert(sink.rejects[0].reason == Status::NotOwner);

    // Its owner can cancel the remaining quantity.
    assert(engine.on_cancel(3, 30) == Status::Ok);

    assert(sink.cancels.size() == 1);
    assert(sink.cancels[0] == 3);

    // It is now gone.
    assert(engine.on_cancel(3, 30) == Status::UnknownOrderId);

    // Rest a buy with ID 5.
    assert(engine.on_new_order({
        .id = 5,
        .client = 50,
        .side = Side::Buy,
        .price = 99,
        .quantity = 1
    }) == Status::Ok);

    // Same live ID must be rejected.
    assert(engine.on_new_order({
        .id = 5,
        .client = 60,
        .side = Side::Sell,
        .price = 99,
        .quantity = 1
    }) == Status::DuplicateOrderId);

    // Quantity zero must be rejected.
    assert(engine.on_new_order({
        .id = 6,
        .client = 60,
        .side = Side::Buy,
        .price = 99,
        .quantity = 0
    }) == Status::InvalidQuantity);

    std::cout << "All matching-engine tests passed.\n";
}