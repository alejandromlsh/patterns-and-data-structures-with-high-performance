// =============================================================================
// mdfeed/book/node_pool.hpp
//
// PURPOSE
//   Fixed-capacity object pool with an index-based free list. It is what lets the
//   L3 book hold hundreds of thousands of resting orders without calling the
//   allocator on the hot path.
//
// RESPONSIBILITY BOUNDARY
//   Allocation and recycling of slots. It does not know what a slot means, does
//   not link nodes together (the book's intrusive lists do that) and enforces no
//   book invariants.
//
// OWNERSHIP
//   Owns the storage for all nodes. Hands out `NodeIndex` handles, never pointers.
//   Indices are deliberately preferred over pointers because they are 4 bytes
//   instead of 8, they stay valid if the storage is ever relocated, they make the
//   whole structure trivially serialisable/shareable, and they turn "use after
//   free" into a detectable bad index rather than a wild write.
//
// CONCURRENCY MODEL
//   Single-threaded, owned by the book that owns it. A lock-free pool is possible
//   but pointless here: only the feed thread mutates the book.
//
// HOT-PATH STATUS
//   Hot. allocate/deallocate are a handful of instructions with no branching
//   beyond the exhaustion check.
//
// ALLOCATION BEHAVIOUR
//   Exactly one heap allocation, in the constructor. Never again. This is the
//   central property: `new`/`delete` per order would put an unbounded, jittery
//   cost (potentially a page fault or an arena lock) directly into the packet
//   handling path.
//
// KEY INVARIANTS
//   * Every index handed out by allocate() is < capacity.
//   * An index is either in the free list or in use, never both, never neither.
//   * deallocate() of an out-of-range index is ignored rather than corrupting the
//     pool. Double-free is not detected by design (a validity bitmap would cost
//     memory and time); the invariant checker in book_invariants.hpp catches the
//     structural consequences instead.
//   * Exhaustion is reported (allocate returns false), never papered over by
//     growing. Growing under load is how a "low-latency" system acquires a
//     multi-millisecond outlier at the worst possible moment.
//
// DESIGN ALTERNATIVES
//   * std::deque / std::list nodes with the default allocator: simplest, and what
//     an interview reference implementation may legitimately start with. Cost is
//     one allocation per order plus terrible locality.
//   * A slab of raw storage with manual placement-new: avoids default-constructing
//     every slot up front, which matters when T is expensive. Order nodes are
//     trivial, so a plain vector<T> is both simpler and equally fast.
//   * Free list threaded through the node itself (union of `next` and payload):
//     saves the separate free-index vector. Kept separate here because it keeps
//     the node type honest and the code readable; the memory difference is 4 bytes
//     per slot.
//   * Per-instrument pools versus one shared pool: sharing improves utilisation,
//     isolating improves failure containment and NUMA locality. This design uses
//     one pool per book, i.e. per instrument, so a single runaway instrument
//     cannot starve the others.
// =============================================================================
#pragma once

#include <cstddef>
#include <vector>

#include "mdfeed/core/types.hpp"

namespace mdfeed::book {

template <typename T>
class NodePool {
public:
    explicit NodePool(std::size_t capacity) : nodes_(capacity) {
        free_list_.reserve(capacity);
        // Push in reverse so that the first allocations hand out ascending
        // indices: purely a locality/debuggability nicety.
        for (std::size_t i = capacity; i > 0; --i) {
            free_list_.push_back(static_cast<NodeIndex>(i - 1));
        }
    }

    [[nodiscard]] bool allocate(NodeIndex& out) noexcept {
        if (free_list_.empty()) {
            return false;
        }
        const NodeIndex idx = free_list_.back();
        free_list_.pop_back();
        nodes_[idx] = T{};  // reset to a known state; T is trivial so this is a store
        out = idx;
        if (++in_use_ > high_water_) {
            high_water_ = in_use_;
        }
        return true;
    }

    void deallocate(NodeIndex idx) noexcept {
        if (idx >= nodes_.size()) {
            return;
        }
        free_list_.push_back(idx);
        if (in_use_ > 0) {
            --in_use_;
        }
    }

    [[nodiscard]] T& operator[](NodeIndex idx) noexcept { return nodes_[idx]; }
    [[nodiscard]] const T& operator[](NodeIndex idx) const noexcept { return nodes_[idx]; }

    [[nodiscard]] bool valid(NodeIndex idx) const noexcept { return idx < nodes_.size(); }
    [[nodiscard]] std::size_t capacity() const noexcept { return nodes_.size(); }
    [[nodiscard]] std::size_t in_use() const noexcept { return in_use_; }
    [[nodiscard]] std::size_t available() const noexcept { return free_list_.size(); }
    // Peak occupancy: the number to look at when sizing the pool for production.
    [[nodiscard]] std::size_t high_water() const noexcept { return high_water_; }

private:
    std::vector<T> nodes_;
    std::vector<NodeIndex> free_list_;
    std::size_t in_use_{0};
    std::size_t high_water_{0};
};

}  // namespace mdfeed::book
