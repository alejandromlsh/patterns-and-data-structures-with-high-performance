// =============================================================================
// mdfeed/src/book/book_invariants.cpp — see header for the contract.
//
// IMPLEMENTATION NOTE
//   The walk is written against the raw structures (levels -> FIFO lists -> nodes)
//   and only *then* compared with the order index and the pool counters. The
//   linked-list traversal is bounded by order_count + 1 so that a cycle produces a
//   BrokenLinkedList report instead of hanging the checker.
// =============================================================================
#include "mdfeed/book/book_invariants.hpp"

namespace mdfeed::book {
namespace {

template <typename LevelMap>
void walk_side(const OrderBook& book, const LevelMap& levels, Side side, InvariantReport& report,
               Quantity& side_total) noexcept {
    const NodePool<OrderNode>& pool = book.pool();
    const OrderBook::OrderIndex& index = book.orders();

    for (const auto& [price, level] : levels) {
        ++report.levels_walked;
        if (level.order_count == 0) {
            report.violations |= to_mask(InvariantFlag::EmptyLevelPresent);
        }

        Quantity summed = 0;
        std::uint32_t walked = 0;
        NodeIndex idx = level.head;
        NodeIndex previous = kNullNode;
        const std::uint32_t bound = level.order_count + 1;

        while (idx != kNullNode && walked <= bound) {
            if (!pool.valid(idx)) {
                report.violations |= to_mask(InvariantFlag::BrokenLinkedList);
                break;
            }
            const OrderNode& node = pool[idx];

            if (node.prev != previous) {
                report.violations |= to_mask(InvariantFlag::BrokenLinkedList);
            }
            if (node.price != price) {
                report.violations |= to_mask(InvariantFlag::OrderPriceMismatch);
            }
            if (node.side != side) {
                report.violations |= to_mask(InvariantFlag::OrderSideMismatch);
            }
            if (node.quantity == 0) {
                report.violations |= to_mask(InvariantFlag::ZeroQuantityOrder);
            }

            const auto it = index.find(node.id);
            if (it == index.end()) {
                report.violations |= to_mask(InvariantFlag::OrderNotInIndex);
            } else if (it->second != idx) {
                report.violations |= to_mask(InvariantFlag::OrderIndexMismatch);
            }

            summed += node.quantity;
            ++walked;
            ++report.orders_walked;
            previous = idx;
            idx = node.next;
        }

        if (idx != kNullNode) {
            // Ran past the declared length: cycle or wrong order_count.
            report.violations |= to_mask(InvariantFlag::BrokenLinkedList);
        }
        if (level.tail != previous) {
            report.violations |= to_mask(InvariantFlag::BrokenLinkedList);
        }
        if (walked != level.order_count) {
            report.violations |= to_mask(InvariantFlag::LevelCountMismatch);
        }
        if (summed != level.total_quantity) {
            report.violations |= to_mask(InvariantFlag::LevelQuantityMismatch);
        }
        side_total += summed;
    }
}

}  // namespace

InvariantReport check_invariants(const OrderBook& book) noexcept {
    InvariantReport report{};

    walk_side(book, book.bids(), Side::Buy, report, report.total_bid_quantity);
    walk_side(book, book.asks(), Side::Sell, report, report.total_ask_quantity);

    if (report.orders_walked != book.orders().size()) {
        report.violations |= to_mask(InvariantFlag::OrderIndexSizeMismatch);
    }
    if (book.pool().in_use() != book.orders().size()) {
        // Catches leaked pool slots: a removal path that forgot to deallocate.
        report.violations |= to_mask(InvariantFlag::PoolAccountingMismatch);
    }

    Price bid = 0;
    Quantity bid_qty = 0;
    Price ask = 0;
    Quantity ask_qty = 0;
    if (book.best_bid(bid, bid_qty) && book.best_ask(ask, ask_qty) && bid >= ask) {
        report.violations |= to_mask(InvariantFlag::CrossedBook);
    }

    return report;
}

}  // namespace mdfeed::book
