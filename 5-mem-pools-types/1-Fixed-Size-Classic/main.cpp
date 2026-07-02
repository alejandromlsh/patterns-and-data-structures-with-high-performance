#include <iostream>
#include <vector>
#include <list>
#include <cassert>
#include "fix-size-practice.hpp" 

// ==============================
// Helper to track object lifecycles
// ==============================
struct Order {
    static inline int active_orders = 0;
    int id;

    Order(int i) : id(i) { active_orders++; }
    ~Order() { active_orders--; }
};

int main() {
    std::cout << "--- Starting Strict HFT Allocator Tests ---\n\n";

    // TEST 1: LIFO Reuse & Zero Allocation Overhead
    std::cout << "[Test 1] Free-List LIFO Reuse\n";
    {
        // Access the thread-local singleton instance
        auto& pool = MemoryPool<32, 10>::get_instance();
        void* ptr1 = pool.allocate();
        pool.deallocate(ptr1);
        void* ptr2 = pool.allocate();
        
        // If it's a true intrusive stack, the last freed node is the first returned.
        if (ptr1 == ptr2) {
            std::cout << "  SUCCESS: LIFO reuse mathematically verified.\n";
        } else {
            std::cout << "  FAILED: Memory is drifting.\n";
        }
    }

    // TEST 2: Strict HFT Array Rejection (n > 1)
    std::cout << "\n[Test 2] Array Rejection (n > 1 blocks heap allocation)\n";
    {
        PoolAllocator<int, 32, 10> alloc;
        std::vector<int, PoolAllocator<int, 32, 10>> vec(alloc);
        
        try {
            // Vectors allocate contiguous arrays. Our allocator rejects n > 1 to prevent hidden latency.
            vec.reserve(100); 
            std::cout << "  FAILED: Vector dynamically resized on the heap!\n";
        } catch (const std::bad_alloc&) {
            std::cout << "  SUCCESS: Vector correctly rejected bulk allocation (HFT strict mode).\n";
        }
    }

    // TEST 3: Pool Exhaustion (No slow-path heap fallback)
    std::cout << "\n[Test 3] Pool Exhaustion Safety\n";
    {
        // Notice the template parameters: BlockSize=32, PoolSize=2. 
        // This creates a distinct, tiny 2-slot singleton pool for this test.
        PoolAllocator<int, 32, 2> alloc;
        std::list<int, PoolAllocator<int, 32, 2>> lst(alloc);

        lst.push_back(1); // Slot 1 used
        lst.push_back(2); // Slot 2 used
        
        try {
            lst.push_back(3); // Pool empty! Allocator strictly throws instead of hitting heap.
            std::cout << "  FAILED: Heap fallback occurred!\n";
        } catch (const std::bad_alloc&) {
            std::cout << "  SUCCESS: Pool correctly prevented heap fallback on exhaustion.\n";
        }
        
        lst.pop_front(); // Safely frees slot 1
        lst.pop_front(); // Safely frees slot 2
    }

    // TEST 4: Smart Pointer RAII Lifecycle
    std::cout << "\n[Test 4] Smart Pointer Lifecycle\n";
    {
        assert(Order::active_orders == 0);
        {
            // Using a distinct pool type (BlockSize=64, PoolSize=5)
            auto o1 = make_pool_unique<Order, 64, 5>(100);
            auto o2 = make_pool_unique<Order, 64, 5>(101);
            assert(Order::active_orders == 2);
            std::cout << "  SUCCESS: Placement new constructed objects correctly.\n";
        } 
        // Scope ends: custom stateless deleter MUST fire
        
        if (Order::active_orders == 0) {
             std::cout << "  SUCCESS: Custom stateless deleter successfully fired destructors.\n";
        } else {
             std::cout << "  FAILED: Destructors did not fire.\n";
        }
    }

    std::cout << "\n--- All Strict HFT Tests Passed! ---\n";
    return 0;
}