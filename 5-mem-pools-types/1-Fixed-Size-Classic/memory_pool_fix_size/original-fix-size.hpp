#include <cstddef>
#include <new>
#include <vector>
#include <list>
#include <iostream>
#include <memory>
#include <cstring>
#include <functional>

// ==============================
// 1. The Thread-Local Memory Pool
// ==============================
template <std::size_t BlockSize, std::size_t PoolSize>
class MemoryPool {
private:
    struct Node { Node* next; };
    
    Node* free_list_ = nullptr;
    void* chunk_ = nullptr;

    // Issue 1: Fix alignment. Ensure BlockSize is at least the size of Node, 
    // and a multiple of the system's maximum alignment requirement.
    static constexpr std::size_t Alignment = alignof(std::max_align_t);
    static constexpr std::size_t AlignedBlockSize = 
        (BlockSize >= sizeof(Node) ? BlockSize : sizeof(Node));
    static constexpr std::size_t ActualBlockSize = 
        (AlignedBlockSize + Alignment - 1) & ~(Alignment - 1); // Round up to nearest Alignment

    static constexpr std::size_t capacity_bytes_ = PoolSize * ActualBlockSize;

    // Private constructor for singleton
    MemoryPool() noexcept {
        // Allocate aligned memory (C++17 aligned new)
        chunk_ = ::operator new(capacity_bytes_, std::align_val_t{Alignment});

        // Issue 3: Pre-fault the memory pages by touching every byte.
        // This ensures page faults happen now, not during trading hours.
        std::memset(chunk_, 0, capacity_bytes_);

        // Initialize the free list
        char* start = static_cast<char*>(chunk_);
        for (std::size_t i = 0; i < PoolSize; ++i) {
            Node* node = reinterpret_cast<Node*>(start + i * ActualBlockSize);
            node->next = free_list_;
            free_list_ = node;
        }
    }

    ~MemoryPool() {
        ::operator delete(chunk_, std::align_val_t{Alignment});
    }

public:
    // Delete copy/move semantics
    MemoryPool(const MemoryPool&) = delete;
    MemoryPool& operator=(const MemoryPool&) = delete;

    // Issue 5: Global/Thread-Local access point
    static MemoryPool& get_instance() noexcept {
        // thread_local ensures thread-safety without locks
        // It initializes exactly once per thread.
        thread_local MemoryPool instance; /// the thread local means that we only have one per thread
        // this helps with a lot of things. For example the custom deleter dont need a pointer to the pool now
        // so is Early base class optimizised and only occupy 8 bytes. whis reduces the cache misses
        return instance;
    }

    // Issue 6: Add noexcept
    void* allocate() noexcept {
        if (!free_list_) [[unlikely]] return nullptr; // Pool exhausted
        Node* node = free_list_;
        free_list_ = free_list_->next;
        return node;
    }

    void deallocate(void* p) noexcept {
        if (!p) [[unlikely]] return;
        Node* node = static_cast<Node*>(p);
        node->next = free_list_;
        free_list_ = node;
    }
};

// ==============================
// 2. The Stateless Custom Deleter
// ==============================
template <class T, std::size_t BlockSize, std::size_t PoolSize>
struct PoolDeleter {
    // Issue 5: Stateless deleter. No member variables.
    // std::unique_ptr using this will be exactly 8 bytes (size of a raw pointer).
    void operator()(T* p) const noexcept {
        if (p) {
            p->~T(); 
            MemoryPool<BlockSize, PoolSize>::get_instance().deallocate(p);
        }
    }
};

// Custom make_unique utilizing the stateless deleter
template <class T, std::size_t BlockSize, std::size_t PoolSize, class... Args>
std::unique_ptr<T, PoolDeleter<T, BlockSize, PoolSize>> 
make_pool_unique(Args&&... args) {
    static_assert(sizeof(T) <= BlockSize, "Type T is larger than BlockSize");
    
    void* mem = MemoryPool<BlockSize, PoolSize>::get_instance().allocate();
    if (!mem) [[unlikely]] {
        throw std::bad_alloc(); // No slow-path fallback. Strict HFT behavior.
    }
    
    T* obj = new (mem) T(std::forward<Args>(args)...); // Placement new
    return std::unique_ptr<T, PoolDeleter<T, BlockSize, PoolSize>>(obj); 
}

// ==============================
// 3. The Allocator Adapter
// ==============================
template <class T, std::size_t BlockSize, std::size_t PoolSize>
class PoolAllocator {
public:
    using value_type = T;

    // Stateless allocator! No pointer to pool needed.
    PoolAllocator() = default;

    template <class U>
    PoolAllocator(const PoolAllocator<U, BlockSize, PoolSize>&) noexcept {}

    template <class U>
    struct rebind {
        using other = PoolAllocator<U, BlockSize, PoolSize>;
    };

    T* allocate(std::size_t n) {
        // Issue 4: Removed massive branching and owns().
        // Only supports single object allocations (standard for list/node based containers).
        if (n == 1 && sizeof(T) <= BlockSize) [[likely]] {
            if (void* ptr = MemoryPool<BlockSize, PoolSize>::get_instance().allocate()) {
                return static_cast<T*>(ptr);
            }
        }
        throw std::bad_alloc();
    }

    void deallocate(T* p, std::size_t n) noexcept {
        if (n == 1 && sizeof(T) <= BlockSize) [[likely]] {
            MemoryPool<BlockSize, PoolSize>::get_instance().deallocate(p);
        }
    }
};

// Equality operators
template <class T, class U, std::size_t B, std::size_t P>
bool operator==(const PoolAllocator<T, B, P>&, const PoolAllocator<U, B, P>&) noexcept { return true; }

template <class T, class U, std::size_t B, std::size_t P>
bool operator!=(const PoolAllocator<T, B, P>&, const PoolAllocator<U, B, P>&) noexcept { return false; }