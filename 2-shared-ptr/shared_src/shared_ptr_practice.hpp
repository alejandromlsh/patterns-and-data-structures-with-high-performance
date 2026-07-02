#pragma once
#include <atomic>
#include <utility>
#include <cstddef>

namespace practice {

  struct BaseControlBlock {
    std::atomic<int> shared_count{1};

    virtual void dispose() = 0;
    virtual void destroy() = 0;
  };

  template<typename T>
  struct PointerControlBlock : BaseControlBlock {
    T * ptr_;

    explicit PointerControlBlock(T * p) : ptr_{p} {}

    void dispose() override { delete ptr_; }
    void destro() override { delete this; }

  };

  template<typename T>
  struct InplaceControlBlock : BaseControlBlock {
    // align storage
    alignas(T) std::byte storage_[sizeof(T)]; //allocate an array of bytes

    // to use the ptr we need to reinterpret it as the struct
    T * get_ptr() {
      return reinterpret_cast<T*>(storage_);
    }

    // the memory is allocated in this block directly when we created it
    // so we do not deallocate it, simply call the destructor
    void dispose() override {
      get_ptr()->~T();
    }
    void destroy() override {  delete this;}
  };


  template<typename T>
  class shared_ptr {
    T * ptr_ = nullptr;
    BaseControlBlock * cb_ = nullptr; //use the base class

    // Friend declaration for a shared ptr with other parameter, needed for polymorphic constructors
    template<typename TT>
    friend class shared_ptr;

    // Declare make_shared as friend, to allow it access to the private constructor
    template<typename U, typename ... Args>
    friend shared_ptr<U> make_shared(Args&& ... args);

    // private constructor for make shared
    shared_ptr(T * ptr, BaseControlBlock * cb) : ptr_{ptr},cb_{cb} {}

    void release() noexcept {
      if (cb_) {
        // Atomically decrement. If it reach 0 we are elast ownler
        if (cb_->shared_count.fetch_sub(1,std::memory_order_acq_rel) == 1) {
          cb_->dispose();
          cb_->destroy();
        }
      }
      ptr_ = nullptr;
      cb_ = nullptr;
    }

  public:
    constexpr shared_ptr() noexcept = default;
    constexpr shared_ptr(std::nullptr_t) noexcept {}

    // Constructor from raw pointer
    explicit shared_ptr(T * p) {
      if (p) {
        ptr_ = p;
        cb_ = new PointerControlBlock(p);
      }
    }

    // Destructor
    ~shared_ptr() { release(); }

    // copy semantics
    shared_ptr(const shared_ptr& other) noexcept : ptr_{other.ptr_},cb_{other.cb_} {
      if (cb_) {
        cb_->shared_count.fetch_add(1,std::memory_order_relaxed);
      }
    }

    shared_ptr& operator=(const shared_ptr& other) noexcept {
        shared_ptr temp(other);
        swap(temp);
      return *this;
    }

    // move semantics
    shared_ptr(shared_ptr&& other) noexcept : ptr_{std::exchange(other.ptr_,nullptr)},
                                              cb_{std::exchange(other.cb_,nullptr)} {}

    shared_ptr& operator=(shared_ptr&& other) noexcept {
        shared_ptr temp(std::move(other));
        swap(temp);
      return *this;
    }

    // Polymorphic copy constructor
    template<typename U>
    shared_ptr(const shared_ptr<U>& other) noexcept :ptr_{other.ptr_},cb_{other.cb_} {
      if (cb_) {
        cb_->shared_count.fetch_add(1,std::memory_order_relaxed);
      }
    }

  };

  // Both ways of writing make share are absolutely equvalent
  template<typename T, typename ... Args>
  shared_ptr<T> make_shared(Args&& ... args) {
    InplaceControlBlock<T> * cb = new InplaceControlBlock<T>();
    T * ptr = cb->get_ptr();
    new(ptr) T(std::forward<Args>(args) ...);
    return shared_ptr<T>(ptr,cb);
  }

  // template<typename T, typename ... Args>
  // shared_ptr<T> make_shared(Args&& ... args) {
  //   InplaceControlBlock<T> * cb = new InplaceControlBlock<T>();
  //   T * ptr = ::new(cb->get_ptr()) T(std::forward<Args>(args) ...);
  //   return shared_ptr<T>(ptr,cb);
  // }

  // The local placement new, if the operator is not overload, fallsback to the 
  // global one, making it equivalent


}