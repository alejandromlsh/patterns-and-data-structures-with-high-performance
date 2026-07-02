#pragma once
#include <array>
#include <atomic>
#include <type_traits>
#include <optional>
/*
  Single Producer Single Consumer
*/

template<typename T, std::size_t N>
    requires (N > 1) &&
              ((N & (N - 1)) == 0) && // N must be a power of 2
              std::is_nothrow_move_constructible_v<T> &&
              std::is_nothrow_move_assignable_v<T>
class RingBuffer {
public:
  RingBuffer() noexcept = default;
  ~RingBuffer() noexcept {
    std::size_t t = tail_.load(std::memory_order_relaxed);
    std::size_t h = head_.load(std::memory_order_relaxed);
    while (t != h) {
        std::destroy_at(reinterpret_cast<T*>(&buffer_[(t & mask_) * sizeof(T)]));
        t++;
    }
  }

  // Delete move and copy
  RingBuffer(const RingBuffer& other) = delete;
  RingBuffer& operator=(const RingBuffer& other) = delete;
  RingBuffer(RingBuffer&& other) = delete;
  RingBuffer& operator=(RingBuffer&& other) = delete;

  template<typename ...Args>
  bool emplace(Args&& ... args) noexcept {
    //// HEAD MONOTONICALLY INCREASED. WE DONT DO THE head+ 1 & mask in the array, just in the access in the buffer.
    std::size_t head = head_.load(std::memory_order_relaxed);
    // std::size_t next_head = (head + 1) & mask_;
    if ((head - cached_tail_) == N) {
      cached_tail_ = tail_.load(std::memory_order_acquire);
      if ((head - cached_tail_) == N) {
        return false;
      }
    } 
    std::construct_at(reinterpret_cast<T*>(&buffer_[(head & mask_) * sizeof(T)]), std::forward<Args>(args)...);
    head_.store(head + 1,std::memory_order_release);
    return true;
  }

  ////
  bool push(const T& item) noexcept {
    return emplace(item);
  }
  bool push(T&& item) noexcept {
    return emplace(std::move(item));
  }

  // we could also return by optional if we do not acre about speed and b care more about legibility
  bool pop(T& out) noexcept {
  // std::optional<T> pop() noexcept {
    std::size_t tail = tail_.load(std::memory_order_relaxed);
    if (tail == cached_head_) {
      cached_head_ = head_.load(std::memory_order_acquire);
      if (tail == cached_head_) {
        return false; // empty ring
        // return std::nullopt;
      }
    }
    T * slot = reinterpret_cast<T*>(&buffer_[(tail & mask_) * sizeof(T)]);
    out = std::move(*slot);
    std::destroy_at(slot);

    tail_.store(tail + 1,std::memory_order_release);
    return true;
  }

  static constexpr std::size_t capacity() noexcept { return N; }

  bool empty() const noexcept { return head_.load(std::memory_order_acquire) == tail_.load(std::memory_order_acquire); }

  std::size_t size() const noexcept {
    std::size_t h = head_.load(std::memory_order_acquire);
    std::size_t t = tail_.load(std::memory_order_acquire); 
    return h - t;
  }

private:
  static constexpr std::size_t mask_ = N - 1; ///00001111

  alignas(64) std::atomic<std::size_t> head_{0};
  std::size_t cached_tail_{0};

  alignas(64) std::atomic<std::size_t> tail_{0};
  std::size_t cached_head_{0};

  // alignas(64) std::array<T,N> buffer_;
  alignas(64) alignas(T) std::byte buffer_[N * sizeof(T)];

};
