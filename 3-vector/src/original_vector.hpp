#pragma once
#include <memory>
#include <utility>



//// Notas
// allocator_traits as a smart adapter or translator between a container (like vector) and an allocator.

// An allocator only needs to provide the bare minimum (allocate and deallocate). 
// std::allocator_traits will automatically generate or fill in the blanks for everything else.

// Allocator traits es como un puente seguro hacia tu allocator.
// Si tu allocator tiene un metodo allocate() allocator traits lo utiliza. Si no lo has implementado, usa el operator new() por defecto
// Lo mismo con construct. Tiene tu allocator un construct() method? SI asi es, lo usa. Si no, utiliza placement new.
// Igual con destruct. Si tu allocator tiene un  metodo destruct(), lo utiliza. Si no invoca directamente al destructor con ptr->~T()

// 5. alloc_traits::select_on_container_copy_construction(other.alloc_)
// Compartir el mismo memory pool que el elemento del que copias? O no. 

// "Should the new vector share the same memory pool as the original vector, or should it allocate from a different pool (or fall back to the heap)?"
// alloc_traits::select_on_container_copy_construction asks the allocator what it wants to do.
// For stateless allocators (like std::allocator), a copy is identical. 
// But for stateful allocators (like an allocator attached to a specific MemoryPool), copying the vector raises a massive architectural question:

namespace practice {

template<typename T, typename Allocator = std::allocator<T>>
class vector {
public:
    using size_type = std::size_t;
    using alloc_traits = std::allocator_traits<Allocator>;
    using value_type = T;
    

    vector() noexcept(noexcept(Allocator())) = default;

    // 1. Copy Constructor
    vector(const vector& other) : size_{other.size_}, capacity_{other.size_} {
        // select_on_container_copy_construction copies the allocator correctly
        alloc_ = alloc_traits::select_on_container_copy_construction(other.alloc_);
        data_ = alloc_traits::allocate(alloc_, capacity_);
        for (size_type i = 0; i < size_; ++i) {
            alloc_traits::construct(alloc_, data_ + i, other.data_[i]);
        }
    }

    // 2. Move Constructor
    vector(vector&& other) noexcept 
        : data_{std::exchange(other.data_, nullptr)},
          size_{std::exchange(other.size_, 0)},
          capacity_{std::exchange(other.capacity_, 0)},
          alloc_{std::move(other.alloc_)} {}

    // 3. Destructor
    ~vector() {
        clear();
        if (data_) alloc_traits::deallocate(alloc_, data_, capacity_);
    }

    // 4. Copy Assignment
    vector& operator=(const vector& other) {
        if (this == &other) return *this;
        // Copy-and-swap idiom: Provides Strong Exception Guarantee
        vector tmp(other); 
        swap(tmp);
        return *this;
    }

    // 5. Move Assignment
    vector& operator=(vector&& other) noexcept {
        if (this == &other) return *this;
        clear();
        if (data_) alloc_traits::deallocate(alloc_, data_, capacity_);
        
        data_ = std::exchange(other.data_, nullptr);
        size_ = std::exchange(other.size_, 0);
        capacity_ = std::exchange(other.capacity_, 0);
        alloc_ = std::move(other.alloc_);
        return *this;
    }

    // Basic Access
    size_type size() const noexcept { return size_; }
    size_type capacity() const noexcept { return capacity_; }
    T& operator[](size_type i) { return data_[i]; }
    const T& operator[](size_type i) const { return data_[i]; }
    T* begin() { return data_; }
    T* end() { return data_ + size_; }

    // Core Modifiers
    void push_back(const T& val) { emplace_back(val); }
    void push_back(T&& val) { emplace_back(std::move(val)); }

    template<typename... Args>
    T& emplace_back(Args&&... args) {
        if (size_ == capacity_){
          reallocate(capacity_ == 0 ? 1 : capacity_ * 2);
        } 
        alloc_traits::construct(alloc_, data_ + size_, std::forward<Args>(args)...);
        return data_[size_++];
    }

    void clear() noexcept {
      while (size_ > 0) {
        alloc_traits::destroy(alloc_, data_ + --size_);
      }
    }

    void swap(vector& other) noexcept {
        std::swap(data_, other.data_);
        std::swap(size_, other.size_);
        std::swap(capacity_, other.capacity_);
        std::swap(alloc_, other.alloc_);
    }


    //////////////// CAPACITY ////////////////////
    void reserve(size_type new_cap) {
    if (new_cap > capacity_) {
        reallocate(new_cap);
    }
    }

    void resize(size_type new_size) {
        if (new_size < size_) {
            // Shrink: Destroy elements from the back down to new_size
            while (size_ > new_size) {
                alloc_traits::destroy(alloc_, data_ + --size_);
            }
        } else if (new_size > size_) {
            // Grow: Reserve memory, then default-construct new elements
            reserve(new_size);
            for (; size_ < new_size; ++size_) {
                alloc_traits::construct(alloc_, data_ + size_);
            }
        }
    }

private:
    T* data_{nullptr};
    size_type size_{0};
    size_type capacity_{0};
    [[no_unique_address]] Allocator alloc_; 

    void reallocate(size_type new_cap) {
        T* new_data = alloc_traits::allocate(alloc_, new_cap);
        size_type i = 0;
        try {
            for (; i < size_; ++i) {
                alloc_traits::construct(alloc_, new_data + i, std::move_if_noexcept(data_[i]));
            }
        } catch (...) {
            while (i > 0) {
              alloc_traits::destroy(alloc_, new_data + --i);
            }
            alloc_traits::deallocate(alloc_, new_data, new_cap);
            throw;
        }
        clear();
        if (data_) {
          alloc_traits::deallocate(alloc_, data_, capacity_);
        }
        data_ = new_data;
        capacity_ = new_cap;
        size_ = i;
    }
};

}