#pragma once

#include <atomic>
#include <utility>
#include <cstddef>

namespace practice {

// The base control block interface
struct ControlBlockBase {
    std::atomic<int> shared_count{1};
    // Note: A full implementation would also have weak_count here.
    
    virtual ~ControlBlockBase() = default;
    virtual void dispose() = 0; // Destroys the managed object
    virtual void destroy() = 0; // Destroys the control block itself
};

// Control block for pointer-based construction (two allocations)
template <typename T>
struct PointerControlBlock : ControlBlockBase {
    T* ptr_;
    explicit PointerControlBlock(T* p) : ptr_(p) {}
    
    void dispose() override { delete ptr_; }
    void destroy() override { delete this; }
};

// Control block for make_shared (single allocation)
template <typename T>
struct InplaceControlBlock : ControlBlockBase {
    // Aligned storage to hold the object alongside the counters
    alignas(T) std::byte storage_[sizeof(T)];
    
    T* get_ptr() { return reinterpret_cast<T*>(storage_); }
    
    void dispose() override {
        // Explicitly call the destructor, don't use delete because we manage memory
        get_ptr()->~T(); 
    }
    void destroy() override { delete this; }
};

template <typename T>
class shared_ptr {
private:
    T* ptr_ = nullptr;
    ControlBlockBase* cb_ = nullptr;

    // 1 polymorphic friend : 
    // Allows shared_ptr<Base> to access shared_ptr<Derived>'s private data
    // necessary for the polymorphic constructor
    template <typename U> 
    friend class shared_ptr;

    // 2. make_shared friend: 
    //Allows the global make_shared function to call the private constructor below
    template <typename U, typename... Args>
    friend shared_ptr<U> make_shared(Args&&... args);

    // Private constructor used strictly by make_shared
    shared_ptr(T* p, ControlBlockBase* cb) : ptr_(p), cb_(cb) {}

    void release() noexcept {
        if (cb_) {
            // Atomically decrement. If it reaches 0 (we were the last owner)
            if (cb_->shared_count.fetch_sub(1, std::memory_order_acq_rel) == 1) {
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

    // Construction from raw pointer
    explicit shared_ptr(T* p) {
        if (p) {
            ptr_ = p;
            cb_ = new PointerControlBlock<T>(p);
        }
    }

    // Destructor
    ~shared_ptr() { release(); }

    // Copy Semantics
    shared_ptr(const shared_ptr& other) noexcept : ptr_(other.ptr_), cb_(other.cb_) {
        if (cb_) {
            cb_->shared_count.fetch_add(1, std::memory_order_relaxed);
        }
    }

    shared_ptr& operator=(const shared_ptr& other) noexcept {
        // if (this != &other) {
        shared_ptr temp(other); // Copy-and-swap idiom
        swap(temp);
        // }
        return *this;
    }

    // Move Semantics
    shared_ptr(shared_ptr&& other) noexcept : ptr_(other.ptr_), cb_(other.cb_) {
        other.ptr_ = nullptr;
        other.cb_ = nullptr;
    }

    shared_ptr& operator=(shared_ptr&& other) noexcept {
      shared_ptr temp(std::move(other)); // move and swap
      swap(temp);
        // if (this != &other) {
        //     release();
        //     ptr_ = std::exchange(other.ptr_, nullptr);
        //     cb_ = std::exchange(other.cb_, nullptr);
        // }
        return *this;
    }

    // polymorphic constructors

    // --- Polymorphic (Upcasting) Copy Constructor ---
    // Example: shared_ptr<Base> p2 = shared_ptr<Derived>(new Derived());
    template <typename U>
    shared_ptr(const shared_ptr<U>& other) noexcept : ptr_(other.ptr_), cb_(other.cb_) {
        if (cb_) {
            cb_->shared_count.fetch_add(1, std::memory_order_relaxed);
        }
    }

    // --- Polymorphic (Upcasting) Move Constructor ---
    template<typename U>
    shared_ptr(shared_ptr<U>&& other) noexcept : ptr_{std::exchange(other.ptr_,nullptr)},
                                              cb_{std::exchange(other.cb_,nullptr)} {}


    // --- Polymorphic Copy Assignment ---
    template <typename U>
    shared_ptr& operator=(const shared_ptr<U>& other) noexcept {
        // Copy-and-swap idiom works beautifully here too
        shared_ptr<T> temp(other); // Logic managed by copy constructor
        swap(temp);
        return *this;
    }
    
    // --- Polymorphic (Upcasting) Move Assignment ---
    template<typename U>
    shared_ptr & operator=(shared_ptr<U>&& other) noexcept {
      // Aqui usamos Move-and-Swap for shared_ptr idiom
      // no es igual que en el unique_ptr porque la logica es mas compleja.
      // hay control blocl, contadores, etc
      // Move and swap un temporary object es la forma profesional dehacer esto
      // Para ello usamos el move constructor
      shared_ptr<T> temp(std::move(other)); //All the complex pointer logic is delegated to the move constructor (
      swap(temp); // swap just swaps two pointers. 
      return *this;
    }


    ///



    // Modifiers and Observers//
    void swap(shared_ptr& other) noexcept {
        std::swap(ptr_, other.ptr_);
        std::swap(cb_, other.cb_);
    }

    T* get() const noexcept { return ptr_; }
    T& operator*() const noexcept { return *ptr_; }
    T* operator->() const noexcept { return ptr_; }
    explicit operator bool() const noexcept { return ptr_ != nullptr; }

    int use_count() const noexcept {
        return cb_ ? cb_->shared_count.load(std::memory_order_relaxed) : 0;
    }

};

// make_shared implementation
template <typename T, typename... Args>
shared_ptr<T> make_shared(Args&&... args) {
    auto* cb = new InplaceControlBlock<T>();
    // Placement new: construct T directly into the pre-allocated byte storage
    T* p = new (cb->get_ptr()) T(std::forward<Args>(args)...);
    return shared_ptr<T>(p, cb);
}

} // namespace practice