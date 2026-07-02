#include "lru_cache.hpp"
#include <iostream>
#include <cassert>

void test_leetcode_example() {
    LRUCache<int> lRUCache(2);
    lRUCache.put(1, 1); // cache is {1=1}
    lRUCache.put(2, 2); // cache is {1=1, 2=2}
    assert(lRUCache.get(1) == 1);    // return 1
    lRUCache.put(3, 3); // LRU key was 2, evicts key 2, cache is {1=1, 3=3}
    assert(lRUCache.get(2) == -1);   // returns -1 (not found)
    lRUCache.put(4, 4); // LRU key was 1, evicts key 1, cache is {4=4, 3=3}
    assert(lRUCache.get(1) == -1);   // return -1 (not found)
    assert(lRUCache.get(3) == 3);    // return 3
    assert(lRUCache.get(4) == 4);    // return 4
    std::cout << "[-] test_leetcode_example passed!\n";
}

void test_capacity_one() {
    LRUCache<int> cache(1);
    cache.put(2, 1);
    assert(cache.get(2) == 1);
    cache.put(3, 2); // evicts key 2
    assert(cache.get(2) == -1);
    assert(cache.get(3) == 2);
    std::cout << "[-] test_capacity_one passed!\n";
}

void test_update_existing_key() {
    LRUCache<int> cache(2);
    cache.put(2, 1);
    cache.put(2, 2); // Updates value for key 2 to 2
    assert(cache.get(2) == 2);
    cache.put(1, 1);
    cache.put(4, 1); // LRU is key 2, so it evicts key 2
    assert(cache.get(2) == -1);
    std::cout << "[-] test_update_existing_key passed!\n";
}

void test_splice_correctness() {
    LRUCache<int> cache(3);
    cache.put(1, 1);
    cache.put(2, 2);
    cache.put(3, 3); // list: [3, 2, 1]
    
    // Accessing 1 should move it to the front
    assert(cache.get(1) == 1); // list: [1, 3, 2]
    
    // Adding 4 should evict 2 (the new LRU)
    cache.put(4, 4); // list: [4, 1, 3]
    
    assert(cache.get(2) == -1); // 2 was evicted
    assert(cache.get(3) == 3);  // 3 is still present
    assert(cache.get(1) == 1);  // 1 is still present
    assert(cache.get(4) == 4);  // 4 is still present
    std::cout << "[-] test_splice_correctness passed!\n";
}

int main() {
    std::cout << "Running LRU Cache tests...\n";
    test_leetcode_example();
    test_capacity_one();
    test_update_existing_key();
    test_splice_correctness();
    std::cout << "\nAll tests passed successfully! Implementation is correct.\n";
    return 0;
}