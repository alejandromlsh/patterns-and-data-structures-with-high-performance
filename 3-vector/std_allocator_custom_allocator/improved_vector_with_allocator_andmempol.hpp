#pragma once
#include <memory>
#include <utility>
#include <stdexcept>

namespace practice {

// ==========================================
// 1. FREE-LIST LAZY MEMORY POOL
// ==========================================
/*
================================================================================
TERMINOLOGY & DESIGN EXPLANATION

Why this is called a "Lazy" Memory Pool (or Caching Allocator):
- It is "Lazy" because it defers all memory allocation until the exact moment 
  an object is requested. It does not pre-allocate a large block at startup.
- It still uses a "Free List" to store deallocated objects, but the free list 
  starts empty and only grows as objects are destroyed and recycled.
  
Other Important Memory Pool Types for Interviews:

1. Fixed-Block Arena (The original version you had):
   - Pre-allocates a massive array (e.g., `new Chunk[1024]`) at startup.
   - Pros: Zero latency spikes during runtime; all memory is contiguous (cache friendly).
   - Cons: High initial memory footprint; if it runs out, it crashes or must reallocate.

2. Dynamically Growing Arena (Slab Allocator):
   - Pre-allocates a block (e.g., 1024 elements). If it runs out, it allocates 
     ANOTHER block of 1024 elements.
   - Requires an internal container (like std::vector) to track all the 1024-element 
     blocks so they can be freed in the destructor.

3. Lock-Free Memory Pool (Concurrent HFT Standard):
   - Similar to a Fixed-Block Arena, but uses `std::atomic` and Compare-And-Swap (CAS)
     operations on the `next` pointers to allow multiple threads to allocate and 
     deallocate simultaneously without mutex locks.
================================================================================
*/

template <typename T>
class MemoryPool {
private:
    union Chunk {
        alignas(T) unsigned char storage[sizeof(T)];
        Chunk* next;
    };

    // Only stores blocks that have been USED and then FREED.
    // It starts entirely empty.
    Chunk* free_list_{nullptr};

public:
    // Starts completely empty. Zero allocations from the OS.
    MemoryPool() = default;

    ~MemoryPool() {
        // Only clean up the chunks that are currently sitting in the free list.
        // NOTE: This assumes that all active objects have been destroyed and 
        // returned to the pool before the pool itself is destroyed.
        // In a real system, the container (like std::list) guarantees this.
        Chunk* current = free_list_;
        while (current != nullptr) {
            Chunk* next = current->next;
            // Free the raw memory back to the OS
            ::operator delete(current);
            current = next;
        }
    }

    // Disable copy/move
    MemoryPool(const MemoryPool&) = delete;
    MemoryPool& operator=(const MemoryPool&) = delete;

    void* allocate() {
        // If we have recycled memory, use it! (O(1) fast path)
        if (free_list_) {
            Chunk* allocated = free_list_;
            free_list_ = free_list_->next;
            return allocated;
        }
        
        // If we have no recycled memory, ask the OS for EXACTLY ONE object. (Slow path)
        // We use global operator new to avoid calling the constructor of Chunk.
        return ::operator new(sizeof(Chunk));
    }

    void deallocate(void* ptr) {
        if (!ptr) return;
        
        // RECYCLING: Instead of calling ::operator delete, we push it onto the free list!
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