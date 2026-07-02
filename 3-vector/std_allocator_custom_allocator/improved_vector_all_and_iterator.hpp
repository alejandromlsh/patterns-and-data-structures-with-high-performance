#pragma once
#include <memory>
#include <utility>
#include <stdexcept>

namespace practice {

// ==========================================
// 1. FREE-LIST MEMORY POOL
// ==========================================
template <typename T, std::size_t PoolSize = 1024>
class MemoryPool {
private:
    // A union allows us to use the same memory space for storing 
    // the object OR a pointer to the next free block.
    union Chunk {
        alignas(T) unsigned char storage[sizeof(T)];
        Chunk* next;
    };

    Chunk* pool_{nullptr};
    Chunk* free_list_{nullptr};

public:
    MemoryPool() {
        pool_ = new Chunk[PoolSize];
        free_list_ = pool_;
        
        // Link all chunks into a singly linked list
        for (std::size_t i = 0; i < PoolSize - 1; ++i) {
            pool_[i].next = &pool_[i + 1];
        }
        pool_[PoolSize - 1].next = nullptr;
    }

    ~MemoryPool() {
        delete[] pool_;
    }

    // Disable copy/move to prevent pool corruption
    MemoryPool(const MemoryPool&) = delete;
    MemoryPool& operator=(const MemoryPool&) = delete;

    void* allocate() {
        if (!free_list_) {
            throw std::bad_alloc(); // In a real system, you might allocate a new block here
        }
        // Pop from free list
        Chunk* allocated = free_list_;
        free_list_ = free_list_->next;
        return allocated;
    }

    void deallocate(void* ptr) {
        if (!ptr) return;
        // Push back onto free list
        Chunk* chunk = static_cast<Chunk*>(ptr);
        chunk->next = free_list_;
        free_list_ = chunk;
    }
};

// ==========================================
// 2. CUSTOM ALLOCATOR ADAPTER
// ==========================================
template <typename T, std::size_t PoolSize = 1024>
class PoolAllocator {
private:
    MemoryPool<T, PoolSize>* pool_; // Pointer so allocator remains lightweight/copyable

public:
    using value_type = T;
    using size_type = std::size_t;
    using difference_type = std::ptrdiff_t;

    PoolAllocator(MemoryPool<T, PoolSize>* pool) noexcept : pool_(pool) {}

    // Required by std::allocator_traits for rebinding to other types (though less relevant for our specific vector)
    template <typename U>
    PoolAllocator(const PoolAllocator<U, PoolSize>& other) noexcept : pool_(other.get_pool()) {}

    T* allocate(std::size_t n) {
        if (n > 1) {
            // Memory pools are usually fixed-size block allocators (O(1) for 1 object).
            // For continuous arrays (n > 1) like a vector's backing buffer, we fall back to global new.
            return static_cast<T*>(::operator new(n * sizeof(T)));
        }
        return static_cast<T*>(pool_->allocate());
    }

    void deallocate(T* p, std::size_t n) noexcept {
        if (n > 1) {
            ::operator delete(p);
        } else {
            pool_->deallocate(p);
        }
    }

    MemoryPool<T, PoolSize>* get_pool() const { return pool_; }

    // Boilerplate for allocator equality
    bool operator==(const PoolAllocator& other) const noexcept { return pool_ == other.pool_; }
    bool operator!=(const PoolAllocator& other) const noexcept { return pool_ != other.pool_; }
};

// ==========================================
// 3. THE VECTOR (from previous step)
// ==========================================
template<typename T, typename Allocator = std::allocator<T>>
class vector {
public:
    using size_type = std::size_t;
    using alloc_traits = std::allocator_traits<Allocator>;

    vector() noexcept(noexcept(Allocator())) = default;
    
    // Constructor taking an explicit allocator instance
    explicit vector(const Allocator& alloc) noexcept : alloc_(alloc) {}

    // 1. Copy Constructor
    vector(const vector& other) : capacity_{other.size_}, size_{other.size_} {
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

    size_type size() const noexcept { return size_; }
    size_type capacity() const noexcept { return capacity_; }
    T& operator[](size_type i) { return data_[i]; }
    
    void push_back(const T& val) { emplace_back(val); }
    void push_back(T&& val) { emplace_back(std::move(val)); }

    template<typename... Args>
    T& emplace_back(Args&&... args) {
        if (size_ == capacity_) reallocate(capacity_ == 0 ? 1 : capacity_ * 2);
        alloc_traits::construct(alloc_, data_ + size_, std::forward<Args>(args)...);
        return data_[size_++];
    }

    void clear() noexcept {
        while (size_ > 0) alloc_traits::destroy(alloc_, data_ + --size_);
    }

    void swap(vector& other) noexcept {
        std::swap(data_, other.data_);
        std::swap(size_, other.size_);
        std::swap(capacity_, other.capacity_);
        std::swap(alloc_, other.alloc_);
    }
  /////////////////////// ITERATOR ///////////////////////////////////
  // La forma mas facil es simplementt
  // using iterator = T *;
  // using const_iterator = const T*;
  // PAra un vector, como los datos son adjacentes en la memoria un puntero simple es un iterator.
  // SI queremos escribi euna clase iterator seria:
  class iterator {
    public:
        // 1. The 5 required type aliases for STL compatibility
        using iterator_concept  = std::contiguous_iterator_tag; // C++20
        using iterator_category = std::random_access_iterator_tag; // Backwards compatibility
        using value_type        = T;
        using difference_type   = std::ptrdiff_t;
        using pointer           = T*;
        using reference         = T&;

        // 2. Constructors
        iterator() = default;
        explicit iterator(pointer ptr) : ptr_(ptr) {}

        // 3. Dereferencing
        reference operator*() const { return *ptr_; }
        pointer operator->() const { return ptr_; }

        // 4. Pre/Post Increment & Decrement
        iterator& operator++() { ++ptr_; return *this; } // Pre
        iterator operator++(int) { iterator tmp = *this; ++(*this); return tmp; } // Post
        
        iterator& operator--() { --ptr_; return *this; }
        iterator operator--(int) { iterator tmp = *this; --(*this); return tmp; }

        // 5. Arithmetic operations (Random Access)
        iterator& operator+=(difference_type offset) { ptr_ += offset; return *this; }
        iterator operator+(difference_type offset) const { return iterator(ptr_ + offset); }
        
        iterator& operator-=(difference_type offset) { ptr_ -= offset; return *this; }
        iterator operator-(difference_type offset) const { return iterator(ptr_ - offset); }
        
        // Distance between two iterators
        difference_type operator-(const iterator& other) const { return ptr_ - other.ptr_; }

        // Index operator
        reference operator[](difference_type offset) const { return *(ptr_ + offset); }

        // 6. C++20 Spaceship operator (Replaces ==, !=, <, <=, >, >=)
        auto operator<=>(const iterator& other) const = default;

    private:
        pointer ptr_{nullptr};
    };

    // Vector methods that return the iterator
    iterator begin() { return iterator(data_); }
    iterator end() { return iterator(data_ + size_); }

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
            while (i > 0) alloc_traits::destroy(alloc_, new_data + --i);
            alloc_traits::deallocate(alloc_, new_data, new_cap);
            throw;
        }
        
        clear();
        if (data_) alloc_traits::deallocate(alloc_, data_, capacity_);
        data_ = new_data;
        capacity_ = new_cap;
        size_ = i;
    }
};

} // namespace practice

/* 
// USAGE EXAMPLE:
int main() {
    practice::MemoryPool<int> pool;
    practice::PoolAllocator<int> allocator(&pool);
    practice::vector<int, practice::PoolAllocator<int>> my_vec(allocator);
    
    my_vec.push_back(10);
}
*/