#pragma once
// ---------------------------------------------------------------------------
// ring_buffer.hpp
//
// Three deliberately different container shapes, used for three different
// ownership situations. Do not use std::queue or std::priority_queue on the
// hot path: std::queue is node-based (allocates per element, poor locality)
// and neither is thread-safe.
//
//   SpscBoundedRing<T,N> -- one producer thread, one consumer thread.
//       Use for: socket-reader-thread -> session-thread inbound events.
//
//   MpscBoundedRing<T,N> -- many producer threads, ONE consumer thread.
//       Use for: strategy/OMS/risk threads -> session-thread command ingress.
//       Implementation: Vyukov's bounded MPMC ring, restricted to a single
//       consumer here (still correct, just not exercising the MPMC side).
//
//   FixedFifo<T,N>       -- single-threaded, fixed-capacity FIFO with
//       push_front support (used to "un-pop" a command that lost a race
//       against a rate limit). This is what the OutboundScheduler stores
//       its per-priority queues in. It never allocates after construction.
// ---------------------------------------------------------------------------
#include <array>
#include <atomic>
#include <cstddef>
#include <optional>
#include <type_traits>

namespace gw {

template <typename T, std::size_t Capacity>
class SpscBoundedRing {
    static_assert(Capacity >= 2 && (Capacity & (Capacity - 1)) == 0,
                  "Capacity must be a power of two >= 2");

public:
    [[nodiscard]] bool try_push(T value) {
        const auto head = head_.load(std::memory_order_relaxed);
        const auto next = (head + 1) & mask_;
        if (next == tail_.load(std::memory_order_acquire)) {
            return false; // full
        }
        buffer_[head] = std::move(value);
        head_.store(next, std::memory_order_release);
        return true;
    }

    [[nodiscard]] std::optional<T> try_pop() {
        const auto tail = tail_.load(std::memory_order_relaxed);
        if (tail == head_.load(std::memory_order_acquire)) {
            return std::nullopt; // empty
        }
        T value = std::move(buffer_[tail]);
        tail_.store((tail + 1) & mask_, std::memory_order_release);
        return value;
    }

    [[nodiscard]] static constexpr std::size_t capacity() noexcept { return Capacity; }

private:
    static constexpr std::size_t mask_ = Capacity - 1;
    std::array<T, Capacity> buffer_{};
    alignas(64) std::atomic<std::size_t> head_{0};
    alignas(64) std::atomic<std::size_t> tail_{0};
};

template <typename T, std::size_t Capacity>
class MpscBoundedRing {
    static_assert(Capacity >= 2 && (Capacity & (Capacity - 1)) == 0,
                  "Capacity must be a power of two >= 2");

    struct Cell {
        std::atomic<std::size_t> sequence{0};
        T data{};
    };

public:
    MpscBoundedRing() {
        for (std::size_t i = 0; i < Capacity; ++i) {
            buffer_[i].sequence.store(i, std::memory_order_relaxed);
        }
    }

    // Safe to call concurrently from many threads.
    [[nodiscard]] bool try_push(T value) {
        std::size_t pos = enqueue_pos_.load(std::memory_order_relaxed);
        Cell* cell = nullptr;
        for (;;) {
            cell = &buffer_[pos & mask_];
            const std::size_t seq = cell->sequence.load(std::memory_order_acquire);
            const auto diff = static_cast<std::intptr_t>(seq) - static_cast<std::intptr_t>(pos);
            if (diff == 0) {
                if (enqueue_pos_.compare_exchange_weak(pos, pos + 1, std::memory_order_relaxed)) {
                    break;
                }
            } else if (diff < 0) {
                return false; // full: consumer has not caught up
            } else {
                pos = enqueue_pos_.load(std::memory_order_relaxed);
            }
        }
        cell->data = std::move(value);
        cell->sequence.store(pos + 1, std::memory_order_release);
        return true;
    }

    // Single-consumer only: never call this from more than one thread.
    [[nodiscard]] std::optional<T> try_pop() {
        Cell& cell = buffer_[dequeue_pos_ & mask_];
        const std::size_t seq = cell.sequence.load(std::memory_order_acquire);
        const auto diff = static_cast<std::intptr_t>(seq) -
                           static_cast<std::intptr_t>(dequeue_pos_ + 1);
        if (diff != 0) {
            return std::nullopt; // empty
        }
        T value = std::move(cell.data);
        cell.sequence.store(dequeue_pos_ + mask_ + 1, std::memory_order_release);
        ++dequeue_pos_;
        return value;
    }

    [[nodiscard]] static constexpr std::size_t capacity() noexcept { return Capacity; }

private:
    static constexpr std::size_t mask_ = Capacity - 1;
    std::array<Cell, Capacity> buffer_{};
    alignas(64) std::atomic<std::size_t> enqueue_pos_{0};
    alignas(64) std::size_t dequeue_pos_{0};
};

template <typename T, std::size_t Capacity>
class FixedFifo {
public:
    static_assert(Capacity > 0, "Capacity must be positive");

    [[nodiscard]] bool push_back(T value) {
        if (full()) return false;
        buffer_[index(head_ + count_)] = std::move(value);
        ++count_;
        return true;
    }

    // Re-insert at the front (used when a popped item must be retried later
    // without losing its place ahead of items behind it).
    [[nodiscard]] bool push_front(T value) {
        if (full()) return false;
        head_ = index(head_ + Capacity - 1);
        buffer_[head_] = std::move(value);
        ++count_;
        return true;
    }

    [[nodiscard]] std::optional<T> pop_front() {
        if (empty()) return std::nullopt;
        T value = std::move(buffer_[head_]);
        head_ = index(head_ + 1);
        --count_;
        return value;
    }

    // Peek without removing -- used by the scheduler to inspect the head
    // command of a priority lane (e.g. to compute retryAfter) without
    // committing to send it.
    [[nodiscard]] T* front() noexcept { return empty() ? nullptr : &buffer_[head_]; }
    [[nodiscard]] const T* front() const noexcept { return empty() ? nullptr : &buffer_[head_]; }

    // ---- Mid-queue access, required by coalescing --------------------------
    // Coalescing must overwrite an element that is NOT at the front, without
    // shifting anything (shifting would be O(n) and would invalidate every
    // recorded slot). So the scheduler records the *physical* buffer slot of
    // an element at push time and reaches back into it later.
    //
    // A physical slot stays valid for the lifetime of that element: push_back
    // and push_front only move head_/count_, they never relocate existing
    // elements. The slot becomes meaningless once the element is popped, and
    // may then be reused by a later push -- which is exactly why the caller
    // must pair the slot with a generation counter and re-verify identity
    // before trusting it. This class deliberately does not track liveness of
    // a slot; that is the caller's invariant to hold.
    [[nodiscard]] T* at_slot(std::size_t slot) noexcept {
        return slot < Capacity ? &buffer_[slot] : nullptr;
    }
    [[nodiscard]] const T* at_slot(std::size_t slot) const noexcept {
        return slot < Capacity ? &buffer_[slot] : nullptr;
    }

    // Physical slot of the most recently push_back'ed element. Only valid
    // immediately after a successful push_back.
    [[nodiscard]] std::size_t back_slot() const noexcept { return index(head_ + count_ - 1); }

    // Visits every live element in FIFO order, allowing mutation. Used to
    // tombstone all pending commands for one order without popping them.
    template <typename Fn>
    void for_each_mutable(Fn&& fn) {
        for (std::size_t i = 0; i < count_; ++i) {
            fn(buffer_[index(head_ + i)]);
        }
    }

    [[nodiscard]] bool empty() const noexcept { return count_ == 0; }
    [[nodiscard]] bool full() const noexcept { return count_ == Capacity; }
    [[nodiscard]] std::size_t size() const noexcept { return count_; }
    [[nodiscard]] static constexpr std::size_t capacity() noexcept { return Capacity; }

private:
    [[nodiscard]] static constexpr std::size_t index(std::size_t i) noexcept { return i % Capacity; }

    std::array<T, Capacity> buffer_{};
    std::size_t head_{0};
    std::size_t count_{0};
};

} // namespace gw
