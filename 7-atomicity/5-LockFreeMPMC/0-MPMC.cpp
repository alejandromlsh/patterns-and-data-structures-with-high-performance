#pragma once

#include <array>
#include <atomic>
#include <concepts>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <new>
#include <optional>
#include <type_traits>
#include <utility>

template <typename T, std::size_t Capacity>
    requires (Capacity >= 2 && (Capacity & (Capacity - 1)) == 0)
class MpscRingBuffer {
private:
    static constexpr std::size_t mask_ = Capacity - 1;

    struct alignas(64) Cell {
        std::atomic<std::size_t> sequence;
        alignas(T) std::byte storage[sizeof(T)];

        T* ptr() noexcept {
            return std::launder(reinterpret_cast<T*>(storage));
        }
    };

public:
    MpscRingBuffer() noexcept {
        for (std::size_t i = 0; i < Capacity; ++i) {
            buffer_[i].sequence.store(i, std::memory_order_relaxed);
        }
    }

    MpscRingBuffer(const MpscRingBuffer&) = delete;
    MpscRingBuffer& operator=(const MpscRingBuffer&) = delete;

    ~MpscRingBuffer() {
        // Destruction requires producers and consumer to be stopped.
        const std::size_t begin = dequeue_pos_;
        const std::size_t end = enqueue_pos_.load(std::memory_order_relaxed);

        for (std::size_t pos = begin; pos != end; ++pos) {
            Cell& cell = buffer_[pos & mask_];
            if (cell.sequence.load(std::memory_order_relaxed) == pos + 1) {
                std::destroy_at(cell.ptr());
            }
        }
    }

    template <typename... Args>
        requires std::constructible_from<T, Args...>
    [[nodiscard]] bool emplace(Args&&... args)
        noexcept(std::is_nothrow_constructible_v<T, Args...>) {
        std::size_t pos = enqueue_pos_.load(std::memory_order_relaxed);

        for (;;) {
            Cell& cell = buffer_[pos & mask_];
            const std::size_t seq =
                cell.sequence.load(std::memory_order_acquire);

            const auto diff =
                static_cast<std::intptr_t>(seq) -
                static_cast<std::intptr_t>(pos);

            if (diff == 0) {
                if (enqueue_pos_.compare_exchange_weak(
                        pos, pos + 1,
                        std::memory_order_relaxed,
                        std::memory_order_relaxed)) {
                    std::construct_at(
                        cell.ptr(), std::forward<Args>(args)...);

                    // Payload construction happens-before a consumer that
                    // observes this cell as ready.
                    cell.sequence.store(pos + 1,
                                        std::memory_order_release);
                    return true;
                }

                // On CAS failure, `pos` was updated with the observed value.
                continue;
            }

            if (diff < 0) {
                return false; // This producer view identifies a full queue.
            }

            // Another producer has progressed; re-read the global ticket.
            pos = enqueue_pos_.load(std::memory_order_relaxed);
        }
    }

    [[nodiscard]] bool push(const T& value)
        noexcept(std::is_nothrow_copy_constructible_v<T>) {
        return emplace(value);
    }

    [[nodiscard]] bool push(T&& value)
        noexcept(std::is_nothrow_move_constructible_v<T>) {
        return emplace(std::move(value));
    }

    [[nodiscard]] std::optional<T> try_pop()
        noexcept(std::is_nothrow_move_constructible_v<T>) {
        Cell& cell = buffer_[dequeue_pos_ & mask_];

        const std::size_t seq =
            cell.sequence.load(std::memory_order_acquire);

        const auto diff =
            static_cast<std::intptr_t>(seq) -
            static_cast<std::intptr_t>(dequeue_pos_ + 1);

        if (diff != 0) {
            return std::nullopt;
        }

        T value = std::move(*cell.ptr());
        std::destroy_at(cell.ptr());

        // Return this cell to the next producer generation.
        cell.sequence.store(dequeue_pos_ + Capacity,
                            std::memory_order_release);

        ++dequeue_pos_;
        return value;
    }

    [[nodiscard]] static constexpr std::size_t capacity() noexcept {
        return Capacity;
    }

private:
    std::array<Cell, Capacity> buffer_;
    alignas(64) std::atomic<std::size_t> enqueue_pos_{0};

    // Only touched by the sole consumer.
    alignas(64) std::size_t dequeue_pos_{0};
};