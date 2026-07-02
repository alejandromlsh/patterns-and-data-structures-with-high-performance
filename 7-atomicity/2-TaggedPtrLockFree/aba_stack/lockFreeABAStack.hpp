#pragma once

#include <atomic>
#include <cstdint>




template<typename PtrT,std::size_t TAG_BITS = 4>
class TaggedPtr64 {
  static_assert(std::is_pointer_v<PtrT>);
  static_assert(sizeof(void*) == 8);
public:
  using tag_type = std::uint8_t; // we will only use 4 bits out of 8
  using raw_type = std::uint64_t;
  using pointer_type = PtrT;
private:
  static constexpr raw_type TAG_MASK = (raw_type{1} << TAG_BITS) - 1;
  static constexpr raw_type PTR_MASK = ~TAG_MASK;
public:
  static raw_type pack(pointer_type p, tag_type t) noexcept {
    auto bits = reinterpret_cast<raw_type>(p); // last bits are zeroes due to the alignment
    return bits | (static_cast<raw_type>(t) & TAG_MASK);
  }
  static pointer_type unpack_ptr(raw_type r) noexcept {
    return reinterpret_cast<pointer_type>(r & PTR_MASK);
  }
  static tag_type unpack_tag(raw_type t) noexcept {
    return static_cast<tag_type>(t & TAG_MASK);
  }
};


template<typename T>
class LockFreeStack {
  static constexpr std::size_t NODE_ALIGN = 16;
  static constexpr std::size_t TAG_BITS = 4;
  //// Linked List
  struct alignas(NODE_ALIGN) Node {
    T value_;
    Node * next_;

    template<typename ...Args>
    explicit Node(Args&& ... args) : value_{std::forward<Args>(args)...},next_{nullptr} {}

    void * operator new(std::size_t size) {
      return ::operator new(size,std::align_val_t{NODE_ALIGN});
    }
    void operator delete( void * p, std::size_t) {
      ::operator delete(p,std::align_val_t{NODE_ALIGN});
    }
  };

  using tagged = TaggedPtr64<Node*,TAG_BITS>;
  using raw_type = typename tagged::raw_type;
  using tag_type = typename tagged::tag_type;
  using pointer_type = typename tagged::pointer_type;

  //// atomic head_
  std::atomic<raw_type> head_{0};
  std::atomic<Node *> retire_head_{nullptr};

  void retire(Node * n) {
    Node * old_ret_head = retire_head_.load(std::memory_order_relaxed);
    for (;;) {
      n->next_ = old_ret_head;
      if (retire_head_.compare_exchange_weak(old_ret_head,
                                              n,
                                              std::memory_order_release,
                                              std::memory_order_relaxed)) {
        return;
      }
    }
  }

public:
  LockFreeStack() = default;
  LockFreeStack(const LockFreeStack& other) = delete;
  LockFreeStack& operator=(const LockFreeStack& other) = delete;
  LockFreeStack(LockFreeStack&& other) = delete;
  LockFreeStack& operator=(LockFreeStack&& other) = delete;

  // Push
  template<typename ...Args>
  void push(Args&& ...args) {
    Node * new_node = new Node{std::forward<Args>(args)...};
    
    raw_type old_head_raw = head_.load(std::memory_order_relaxed); // here you only need atomicity, you jsut need the address of head_

    for (;;) {
      Node * old_head_ptr = tagged::unpack_ptr(old_head_raw);

      new_node->next_ = old_head_ptr;

      raw_type new_node_raw = tagged::pack(new_node,tagged::unpack_tag(old_head_raw) + 1);

      if (head_.compare_exchange_weak(old_head_raw,
                                      new_node_raw,
                                      std::memory_order_release,
                                      std::memory_order_relaxed)) {
        return;
      }
      // cas failed. set old head to the current head and try again
    }
    return;
  }

  /// Pop(T&out)
  bool pop(T & out) {
    raw_type old_head_raw = head_.load(std::memory_order_acquire); // here you need acquire, because you need the content of head

    for (;;) {
      Node * old_head_ptr  = tagged::unpack_ptr(old_head_raw);

      if (!old_head_ptr) {
        return false;
      }

      Node * next_head_ptr = old_head_ptr->next_;

      raw_type next_head_raw = tagged::pack(next_head_ptr,tagged::unpack_tag(old_head_raw) + 1);

      if (head_.compare_exchange_weak(old_head_raw,
                                      next_head_raw,
                                      std::memory_order_acquire,
                                      std::memory_order_acquire)) {
        out = std::move(old_head_ptr->value_);
        retire(old_head_ptr); // totally unsafe
        return true;
      }
    }
  }

};
