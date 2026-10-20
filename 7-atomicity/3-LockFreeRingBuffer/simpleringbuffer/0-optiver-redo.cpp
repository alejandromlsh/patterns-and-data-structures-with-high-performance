#include <array>
#include <cassert>
#include <cstdint>
#include <exception>
#include <iostream>
#include <vector>

template <typename T>
class RingBuffer {
 public:
  RingBuffer(std::size_t capacity)
      : capacity_{capacity}, buffer_(capacity), mask_{capacity_ - 1} {
    if ((capacity_ & (capacity_ - 1)) != 0) {
      throw std::invalid_argument("capacity must be a power of 2");
    }
  }

  void push(T val) {
    if (size() == capacity_) {
      grow();
    }
    buffer_[head_++ & mask_] = val;
  }

  bool pop(T& out) {
    if (empty()) {
      return false;
    }
    out = buffer_[tail_++ & mask_];
    return true;
  }

  std::size_t size() { return head_ - tail_; }
  std::size_t capacity() { return capacity_; }
  bool empty() { return head_ == tail_; }
  bool full() { return (head_ - tail_) == capacity_; }

 private:
  std::size_t capacity_;
  std::vector<T> buffer_;
  std::size_t mask_;
  std::size_t head_{0};
  std::size_t tail_{0};

  void grow() {
    std::size_t old_capacity = capacity_;
    std::size_t old_mask = mask_;
    std::size_t old_size = size();
    
    std::size_t new_capacity = old_capacity * 2;
    std::vector<T> new_buffer(new_capacity);

    assert(old_capacity == old_size);

    for (std::size_t i = 0; i < old_size;++i) {
      new_buffer[i] = buffer_[(tail_ + i) & old_mask];
    }

    buffer_ = std::move(new_buffer);
    
    capacity_ = new_capacity;
    mask_ = capacity_ - 1;

    tail_ = 0;
    head_ = old_size;
  }
};

int main() {
  constexpr std::size_t buffer_capacity = 8;
  RingBuffer<int> ringbuffer(buffer_capacity);

  assert(ringbuffer.size() == 0);

  for (std::size_t i = 0; i < 10; ++i) {
    ringbuffer.push(i);
  }
  assert(ringbuffer.size() == 10);
  assert(ringbuffer.capacity() == 16);
  
  int i = 0;
  while (!ringbuffer.empty()) {

    int element = -1;
    ringbuffer.pop(element);
    assert(element == i++);
    std::cout << element << std::endl;
  }
  assert(ringbuffer.size() == 0);
  assert(ringbuffer.capacity() == 16);
}