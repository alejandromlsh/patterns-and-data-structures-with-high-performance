// =============================================================================
// mdfeed/src/book/order_book.cpp
//
// PURPOSE
//   Implementation of the L3 book. See include/mdfeed/book/order_book.hpp for the
//   full contract, invariants and alternatives.
//
// IMPLEMENTATION NOTES
//   * Every mutator validates completely before touching any state, so a rejected
//     event cannot leave the book half-modified (invariant I8). That ordering is
//     the difference between "a duplicate event is harmless" and "a duplicate event
//     quietly inflates a price level".
//   * The two side maps are handled by a small template helper rather than by
//     duplicated code; the maps differ only in their comparator.
// =============================================================================
#include "mdfeed/book/order_book.hpp"

#include <algorithm>

namespace mdfeed::book {
namespace {

// Finds (or creates) the level for `price` on the given map. Returns a reference;
// the caller must not hold it across another mutation of the same map.
template <typename LevelMap>
PriceLevel& level_for_insert(LevelMap& levels, Price price) {
    return levels[price];  // default-constructs an empty level on first touch
}

}  // namespace

OrderBook::OrderBook(InstrumentId instrument, std::size_t order_capacity)
    : instrument_(instrument), pool_(order_capacity) {
    // Reserve so that the index does not rehash mid-session. Rehashing is not a
    // correctness problem (we store indices, not pointers) but it is a latency
    // spike, and spikes are the thing this whole design is trying to avoid.
    orders_.reserve(order_capacity * 2);
}

void OrderBook::append_to_level(PriceLevel& level, NodeIndex idx) noexcept {
    OrderNode& node = pool_[idx];
    node.prev = level.tail;
    node.next = kNullNode;
    if (level.tail != kNullNode) {
        pool_[level.tail].next = idx;
    } else {
        level.head = idx;
    }
    level.tail = idx;
    level.total_quantity += node.quantity;
    ++level.order_count;
}

bool OrderBook::unlink_from_level(const OrderNode& node, NodeIndex idx,
                                  bool& level_removed) noexcept {
    level_removed = false;

    auto unlink = [&](PriceLevel& level) noexcept {
        if (node.prev != kNullNode) {
            pool_[node.prev].next = node.next;
        } else {
            level.head = node.next;
        }
        if (node.next != kNullNode) {
            pool_[node.next].prev = node.prev;
        } else {
            level.tail = node.prev;
        }
        level.total_quantity -= node.quantity;
        --level.order_count;
    };

    if (node.side == Side::Buy) {
        const auto it = bids_.find(node.price);
        if (it == bids_.end()) {
            return false;  // invariant I2 violated; caller reports LevelNotFound
        }
        unlink(it->second);
        if (it->second.order_count == 0) {
            bids_.erase(it);  // invariant I4: empty levels never linger
            level_removed = true;
        }
    } else {
        const auto it = asks_.find(node.price);
        if (it == asks_.end()) {
            return false;
        }
        unlink(it->second);
        if (it->second.order_count == 0) {
            asks_.erase(it);
            level_removed = true;
        }
    }
    (void)idx;
    return true;
}

Status OrderBook::add_order(OrderId id, Side side, Price price, Quantity quantity,
                            MutationResult& out) noexcept {
    // ---- validate first, mutate second ------------------------------------
    if (id == kInvalidOrderId) {
        return Status::UnknownOrderId;
    }
    if (quantity == 0) {
        // A zero-quantity add is not a book event. Accepting it would create a
        // level member that violates invariant I6.
        return Status::ZeroQuantity;
    }
    if (price == kInvalidPrice) {
        return Status::InvalidPrice;
    }
    if (orders_.find(id) != orders_.end()) {
        // Duplicate add: either a duplicated packet that slipped past sequence
        // checking, or a genuine venue/parser disagreement. Reject and leave the
        // book untouched — this is the test that proves a duplicate cannot inflate
        // a price level.
        return Status::DuplicateOrderId;
    }

    NodeIndex idx = kNullNode;
    if (!pool_.allocate(idx)) {
        // Bounded failure by design: report exhaustion, do not grow. The pipeline
        // treats this as a stale-book condition.
        return Status::PoolExhausted;
    }

    OrderNode& node = pool_[idx];
    node.id = id;
    node.price = price;
    node.quantity = quantity;
    node.side = side;
    node.next = kNullNode;
    node.prev = kNullNode;

    if (side == Side::Buy) {
        append_to_level(level_for_insert(bids_, price), idx);
    } else {
        append_to_level(level_for_insert(asks_, price), idx);
    }
    orders_.emplace(id, idx);

    out.side = side;
    out.price = price;
    out.event_quantity = quantity;
    out.remaining_quantity = quantity;
    out.order_removed = false;
    out.level_removed = false;
    return Status::Ok;
}

Status OrderBook::execute_order(OrderId id, Quantity executed, MutationResult& out) noexcept {
    if (executed == 0) {
        return Status::ZeroQuantity;
    }
    const auto it = orders_.find(id);
    if (it == orders_.end()) {
        // Unknown order on an execution is a strong signal that local state is
        // wrong (missed add, or applied a duplicate delete). The pipeline escalates.
        return Status::UnknownOrderId;
    }
    const NodeIndex idx = it->second;
    OrderNode& node = pool_[idx];
    if (executed > node.quantity) {
        return Status::QuantityUnderflow;
    }

    out.side = node.side;
    out.price = node.price;
    out.event_quantity = executed;

    if (executed == node.quantity) {
        // Full execution: the order leaves the book.
        const OrderNode snapshot = node;  // copy: node is invalidated by unlink logic
        bool level_removed = false;
        if (!unlink_from_level(snapshot, idx, level_removed)) {
            return Status::LevelNotFound;
        }
        orders_.erase(it);
        pool_.deallocate(idx);
        out.remaining_quantity = 0;
        out.order_removed = true;
        out.level_removed = level_removed;
        return Status::Ok;
    }

    // Partial execution: reduce the order and the level aggregate in lockstep.
    // Doing one without the other is the classic way to break invariant I3.
    node.quantity -= executed;
    if (node.side == Side::Buy) {
        bids_[node.price].total_quantity -= executed;
    } else {
        asks_[node.price].total_quantity -= executed;
    }
    out.remaining_quantity = node.quantity;
    out.order_removed = false;
    out.level_removed = false;
    return Status::Ok;
}

Status OrderBook::cancel_order(OrderId id, Quantity cancelled, MutationResult& out) noexcept {
    if (cancelled == 0) {
        return Status::ZeroQuantity;
    }
    const auto it = orders_.find(id);
    if (it == orders_.end()) {
        return Status::UnknownOrderId;
    }
    const NodeIndex idx = it->second;
    OrderNode& node = pool_[idx];
    if (cancelled > node.quantity) {
        return Status::QuantityUnderflow;
    }

    out.side = node.side;
    out.price = node.price;
    out.event_quantity = cancelled;

    if (cancelled == node.quantity) {
        const OrderNode snapshot = node;
        bool level_removed = false;
        if (!unlink_from_level(snapshot, idx, level_removed)) {
            return Status::LevelNotFound;
        }
        orders_.erase(it);
        pool_.deallocate(idx);
        out.remaining_quantity = 0;
        out.order_removed = true;
        out.level_removed = level_removed;
        return Status::Ok;
    }

    node.quantity -= cancelled;
    if (node.side == Side::Buy) {
        bids_[node.price].total_quantity -= cancelled;
    } else {
        asks_[node.price].total_quantity -= cancelled;
    }
    out.remaining_quantity = node.quantity;
    out.order_removed = false;
    out.level_removed = false;
    return Status::Ok;
}

Status OrderBook::delete_order(OrderId id, MutationResult& out) noexcept {
    const auto it = orders_.find(id);
    if (it == orders_.end()) {
        return Status::UnknownOrderId;
    }
    const NodeIndex idx = it->second;
    const OrderNode snapshot = pool_[idx];

    bool level_removed = false;
    if (!unlink_from_level(snapshot, idx, level_removed)) {
        return Status::LevelNotFound;
    }
    orders_.erase(it);
    pool_.deallocate(idx);

    out.side = snapshot.side;
    out.price = snapshot.price;
    out.event_quantity = snapshot.quantity;
    out.remaining_quantity = 0;
    out.order_removed = true;
    out.level_removed = level_removed;
    return Status::Ok;
}

Status OrderBook::replace_order(OrderId old_id, OrderId new_id, Price new_price,
                                Quantity new_quantity, MutationResult& out) noexcept {
    if (new_quantity == 0) {
        return Status::ZeroQuantity;
    }
    if (new_price == kInvalidPrice) {
        return Status::InvalidPrice;
    }
    const auto old_it = orders_.find(old_id);
    if (old_it == orders_.end()) {
        return Status::UnknownOrderId;
    }
    // Validate the new ID before removing anything (invariant I8).
    if (new_id != old_id && orders_.find(new_id) != orders_.end()) {
        return Status::DuplicateOrderId;
    }

    const NodeIndex old_idx = old_it->second;
    const OrderNode old_node = pool_[old_idx];

    bool level_removed = false;
    if (!unlink_from_level(old_node, old_idx, level_removed)) {
        return Status::LevelNotFound;
    }
    orders_.erase(old_it);
    // Reuse the same pool slot: no free/allocate round trip, and it keeps pool
    // occupancy stable across a replace-heavy session.
    OrderNode& node = pool_[old_idx];
    node.id = new_id;
    node.price = new_price;
    node.quantity = new_quantity;
    node.side = old_node.side;  // replace never changes side
    node.next = kNullNode;
    node.prev = kNullNode;

    if (node.side == Side::Buy) {
        append_to_level(level_for_insert(bids_, new_price), old_idx);
    } else {
        append_to_level(level_for_insert(asks_, new_price), old_idx);
    }
    orders_.emplace(new_id, old_idx);

    out.side = node.side;
    out.price = new_price;
    out.event_quantity = new_quantity;
    out.remaining_quantity = new_quantity;
    out.order_removed = false;
    out.level_removed = level_removed;
    return Status::Ok;
}

void OrderBook::clear() noexcept {
    for (const auto& [id, idx] : orders_) {
        (void)id;
        pool_.deallocate(idx);
    }
    orders_.clear();
    bids_.clear();
    asks_.clear();
}

bool OrderBook::best_bid(Price& price, Quantity& quantity) const noexcept {
    if (bids_.empty()) {
        return false;
    }
    const auto& [p, level] = *bids_.begin();  // greater<> comparator: highest bid
    price = p;
    quantity = level.total_quantity;
    return true;
}

bool OrderBook::best_ask(Price& price, Quantity& quantity) const noexcept {
    if (asks_.empty()) {
        return false;
    }
    const auto& [p, level] = *asks_.begin();  // less<> comparator: lowest ask
    price = p;
    quantity = level.total_quantity;
    return true;
}

void OrderBook::top_of_book(publish::TopOfBook& out) const noexcept {
    out.instrument = instrument_;
    out.has_bid = false;
    out.has_ask = false;
    out.bid_price = 0;
    out.bid_quantity = 0;
    out.bid_orders = 0;
    out.ask_price = 0;
    out.ask_quantity = 0;
    out.ask_orders = 0;

    if (!bids_.empty()) {
        const auto& [p, level] = *bids_.begin();
        out.has_bid = true;
        out.bid_price = p;
        out.bid_quantity = level.total_quantity;
        out.bid_orders = level.order_count;
    }
    if (!asks_.empty()) {
        const auto& [p, level] = *asks_.begin();
        out.has_ask = true;
        out.ask_price = p;
        out.ask_quantity = level.total_quantity;
        out.ask_orders = level.order_count;
    }
}

void OrderBook::depth(std::size_t levels, publish::DepthSnapshot& out) const noexcept {
    const std::size_t want = std::min(levels, publish::kMaxDepthLevels);
    out.instrument = instrument_;
    out.bid_count = 0;
    out.ask_count = 0;
    out.bids = {};
    out.asks = {};

    std::size_t i = 0;
    for (const auto& [price, level] : bids_) {
        if (i >= want) {
            break;
        }
        out.bids[i] = publish::DepthLevel{price, level.total_quantity, level.order_count};
        ++i;
    }
    out.bid_count = static_cast<std::uint8_t>(i);

    i = 0;
    for (const auto& [price, level] : asks_) {
        if (i >= want) {
            break;
        }
        out.asks[i] = publish::DepthLevel{price, level.total_quantity, level.order_count};
        ++i;
    }
    out.ask_count = static_cast<std::uint8_t>(i);
}

Quantity OrderBook::order_quantity(OrderId id) const noexcept {
    const auto it = orders_.find(id);
    return it == orders_.end() ? 0 : pool_[it->second].quantity;
}

bool OrderBook::has_order(OrderId id) const noexcept {
    return orders_.find(id) != orders_.end();
}

}  // namespace mdfeed::book
