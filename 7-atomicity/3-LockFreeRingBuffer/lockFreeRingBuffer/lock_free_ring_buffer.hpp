#pragma once
#include <array>
#include <atomic>
#include <cstdint>
/*
  Single Producer Single Consumer
*/

template<typename T,std::size_t CAPACITY>
    requires (((CAPACITY & (CAPACITY - 1)) == 0) &&
              (CAPACITY > 1)) &&
              std::is_nothrow_move_constructible_v<T> &&
              std::is_nothrow_move_assignable_v<T> &&
              std::is_nothrow_constructible_v<T>
class RingBuffer {
public:
  RingBuffer() = default;


  template<typename ...Args>
  bool emplace(Args&& ...args) noexcept {
    std::size_t head = head_.load(std::memory_order_relaxed);

    if ((head - cached_tail_) == CAPACITY) {
      cached_tail_ = tail_.load(std::memory_order_acquire);
      if ((head_ - cached_tail_) == CAPACITY) {
        return false; // buffer is full
      }
    }
    // now construct
    T * const storage = reinterpret_cast<T*>(buffer_.data());
    std::construct_at(&storage[head & mask_],std::forward<Args>(args)...);
    head_.store(head + 1,std::memory_order_release);
    return true;
  }

  bool try_push(T&& value) noexcept {
    return emplace(std::move(value));
  }

  bool try_push(const T& value) noexcept {
    return emplace(value);
  }

  bool push(T&& value) noexcept {
    return emplace(std::move(value));
  }

  bool push(const T& value) noexcept {
    return emplace(value);
  }


  bool pop(T & out) noexcept {
    std::size_t tail = tail_.load(std::memory_order_relaxed);
    if ((cached_head_ - tail) == 0) {
      cached_head_ = head_.load(std::memory_order_acquire);
      if ((cached_head_ - tail) == 0) {
        return false;  //empty buffer
      }
    }
    T * const storage = reinterpret_cast<T*>(buffer_.data());
    out = std::move(storage[tail & mask_]);
    std::destroy_at(&storage[tail & mask_]);
    tail_.store(tail + 1, std::memory_order_release);
    return true;
  }

  static constexpr std::size_t capacity() noexcept {return CAPACITY;}

  std::size_t size() const noexcept {
    std::size_t h = head_.load(std::memory_order_acquire);
    std::size_t t = tail_.load(std::memory_order_acquire);

    return (h - t) ;
  }

  bool empty() const noexcept {return (head_.load(std::memory_order_acquire) - tail_.load(std::memory_order_acquire)) == 0;}


private:

  static constexpr std::size_t mask_ = CAPACITY - 1;

  alignas(64) std::atomic<std::size_t> head_;
  std::size_t cached_tail_;


  alignas(64) std::atomic<std::size_t> tail_;
  std::size_t cached_head_;


  alignas(64) alignas(T) std::array<std::byte,CAPACITY * sizeof(T)> buffer_;
};