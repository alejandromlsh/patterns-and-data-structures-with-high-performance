#include <iostream>
#include <cassert>
#include <stdexcept>
#include <type_traits>
#include <utility>
#include "src/vector_practice.hpp"

template<typename T>
using test_vec = practice::vector<T>;

// -------------------------------------------------------
// Tracker — to verify the Rule of Five and Memory Safety
// -------------------------------------------------------
struct Tracker {
    static int alive;
    int value;
    Tracker(int v = 0) : value(v) { ++alive; }
    Tracker(const Tracker& o) : value(o.value) { ++alive; }
    Tracker(Tracker&& o) noexcept : value(o.value) { ++alive; o.value = -1; }
    Tracker& operator=(const Tracker& o) { value = o.value; return *this; }
    Tracker& operator=(Tracker&& o) noexcept { value = o.value; o.value = -1; return *this; }
    ~Tracker() { --alive; }
};
int Tracker::alive = 0;

// -------------------------------------------------------
// STATIC ASSERTIONS
// Tests your class layout and interface contracts at compile time
// -------------------------------------------------------
void static_checks() {
    // Must be copyable and movable
    static_assert(std::is_copy_constructible_v<test_vec<int>>);
    static_assert(std::is_move_constructible_v<test_vec<int>>);
    static_assert(std::is_copy_assignable_v<test_vec<int>>);
    static_assert(std::is_move_assignable_v<test_vec<int>>);

    // Size type must be unsigned
    static_assert(std::is_unsigned_v<test_vec<int>::size_type>);

    // value_type must match T
    static_assert(std::is_same_v<test_vec<int>::value_type, int>);
    static_assert(std::is_same_v<test_vec<Tracker>::value_type, Tracker>);
}

// -------------------------------------------------------
// CONSTRUCTION
// -------------------------------------------------------
void test_construction() {
    // Default: empty, no allocation required
    {
        test_vec<int> v;
        assert(v.size() == 0);
        assert(v.capacity() == 0);
        assert(v.begin() == nullptr);
        assert(v.end() == nullptr);
    }
}

// -------------------------------------------------------
// RULE OF FIVE
// -------------------------------------------------------
void test_rule_of_five() {
    // Copy constructor: deep copy, independent memory
    {
        test_vec<Tracker> v1;
        v1.push_back(Tracker{7});
        v1.push_back(Tracker{8});
        
        test_vec<Tracker> v2(v1);
        assert(v2.size() == 2);
        assert(Tracker::alive == 4); // both own their elements (2 in v1, 2 in v2)
        v2[0].value = 99;
        assert(v1[0].value == 7);    // v1 must be unaffected
    }
    assert(Tracker::alive == 0);

    // Move constructor: steals memory, leaves source empty
    {
        test_vec<Tracker> v1;
        v1.push_back(Tracker{5});
        
        test_vec<Tracker> v2(std::move(v1));
        assert(v1.size() == 0);
        assert(v1.capacity() == 0); 
        assert(v2.size() == 1);
        assert(v2[0].value == 5);
        assert(Tracker::alive == 1);
    }
    assert(Tracker::alive == 0);

    // Copy assignment: deep copy, self-assignment safe
    {
        test_vec<Tracker> v1; v1.push_back(Tracker{1});
        test_vec<Tracker> v2; v2.push_back(Tracker{2});
        
        v2 = v1;
        assert(v2.size() == 1);
        assert(Tracker::alive == 2);
        v2[0].value = 99;
        assert(v1[0].value == 1); // deep copy verified
    }
    assert(Tracker::alive == 0);

    // Self copy assignment: must not crash or corrupt
    {
        test_vec<int> v; 
        v.push_back(1); v.push_back(2);
        v = v;
        assert(v.size() == 2);
        assert(v[0] == 1);
    }

    // Move assignment: steals memory
    {
        test_vec<Tracker> v1; v1.push_back(Tracker{9});
        test_vec<Tracker> v2;
        v2 = std::move(v1);
        assert(v1.size() == 0);
        assert(v2.size() == 1);
        assert(Tracker::alive == 1);
    }
    assert(Tracker::alive == 0);
    
    // Destructor: all elements destroyed
    {
        { 
            test_vec<Tracker> v; 
            v.push_back(Tracker{0}); 
        }
        assert(Tracker::alive == 0);
    }
}

// -------------------------------------------------------
// CAPACITY AND GROWTH
// -------------------------------------------------------
// void test_capacity() {
//     // push_back growth: capacity must double on reallocation (or go 0->1)
//     {
//         test_vec<int> v;
//         assert(v.capacity() == 0);
//         v.push_back(1); 
//         assert(v.capacity() == 1);
//         v.push_back(2); 
//         assert(v.capacity() == 2);
//         v.push_back(3);
//         assert(v.capacity() >= 4);
//     }

//     // push_back does not invalidate previous values after reallocation
//     {
//         test_vec<int> v;
//         for (int i = 0; i < 100; ++i)
//             v.push_back(i);
//         assert(v.size() == 100);
//         for (int i = 0; i < 100; ++i)
//             assert(v[i] == i);
//     }
// }

// -------------------------------------------------------
// ELEMENT ACCESS
// -------------------------------------------------------
void test_element_access() {
    test_vec<int> v;
    v.push_back(10);
    v.push_back(20);

    // operator[]
    assert(v[0] == 10);
    assert(v[1] == 20);

    // const access
    const test_vec<int>& cv = v;
    assert(cv[0] == 10);
    assert(cv[1] == 20);
}

// -------------------------------------------------------
// MODIFIERS
// -------------------------------------------------------
void test_modifiers() {
    // push_back lvalue
    {
        test_vec<Tracker> v;
        Tracker t{42};
        v.push_back(t);               // copy
        assert(t.value == 42);        // original unaffected
        assert(Tracker::alive == 2);  // t + v[0]
    }
    assert(Tracker::alive == 0);

    // push_back rvalue
    {
        test_vec<Tracker> v;
        v.push_back(Tracker{7});      // move from temporary
        assert(v[0].value == 7);
        assert(Tracker::alive == 1);
    }
    assert(Tracker::alive == 0);

    // emplace_back: constructs in-place, no extra copies
    {
        test_vec<Tracker> v;
        v.emplace_back(1);
        assert(Tracker::alive == 1);
        assert(v[0].value == 1);
    }
    assert(Tracker::alive == 0);

    // clear: destroys all elements, keeps capacity
    {
        test_vec<Tracker> v;
        v.push_back(Tracker{0});
        size_t cap = v.capacity();
        v.clear();
        assert(v.size() == 0);
        assert(v.capacity() == cap); // capacity must be preserved
        assert(Tracker::alive == 0);
    }

    // swap: swaps content and capacity
    {
        test_vec<int> v1; v1.push_back(1); v1.push_back(2);
        test_vec<int> v2; v2.push_back(4);
        v1.swap(v2);
        assert(v1.size() == 1 && v1[0] == 4);
        assert(v2.size() == 2 && v2[0] == 1);
    }
}

// -------------------------------------------------------
// ITERATORS
// -------------------------------------------------------
void test_iterators() {
    test_vec<int> v;
    v.push_back(1); v.push_back(2); v.push_back(3);

    // Range-for loop (requires begin/end)
    int sum = 0;
    for (int x : v) sum += x;
    assert(sum == 6);

    // begin/end arithmetic
    assert(v.end() - v.begin() == 3);
    assert(*(v.begin()) == 1);
    assert(*(v.end() - 1) == 3);
}

// -------------------------------------------------------
// MEMORY SAFETY — the HFT-specific section
// -------------------------------------------------------
void test_memory_safety() {
    // No memory leak on repeated push_back + clear cycles
    {
        test_vec<Tracker> v;
        for (int round = 0; round < 5; ++round) {
            for (int i = 0; i < 20; ++i)
                v.emplace_back(i);
            v.clear();
            assert(Tracker::alive == 0);
        }
    }
}

/////////////CAPACITY

void test_capacity() {
    // reserve: increases capacity without changing size
    {
        test_vec<int> v;
        v.reserve(100);
        assert(v.capacity() >= 100);
        assert(v.size() == 0);
    }

    // reserve: must not decrease capacity
    {
        test_vec<int> v;
        v.reserve(100);
        size_t cap = v.capacity();
        v.reserve(10);
        assert(v.capacity() >= cap); // must not shrink
    }

    // push_back growth
    {
        test_vec<int> v;
        v.reserve(1);
        v.push_back(1); 
        v.push_back(2); // triggers reallocation
        assert(v.capacity() >= 2);
    }

    // resize: grows and value-initializes new elements
    {
        test_vec<int> v;
        v.push_back(1);
        v.resize(3);
        assert(v.size() == 3);
        assert(v[0] == 1);
        assert(v[1] == 0); // new elements must be default-initialized
        assert(v[2] == 0);
    }

    // resize: shrinks without reallocation
    {
        test_vec<Tracker> v;
        v.reserve(5);
        for(int i=0; i<5; ++i) v.emplace_back(1);
        
        v.resize(2);
        assert(v.size() == 2);
        assert(Tracker::alive == 2); // 3 elements must have been destroyed
    }
    assert(Tracker::alive == 0);
}

int main() {
    static_checks();
    test_construction();
    assert(Tracker::alive == 0);

    test_rule_of_five();
    assert(Tracker::alive == 0);

    test_capacity();
    assert(Tracker::alive == 0);

    test_element_access();

    test_modifiers();
    assert(Tracker::alive == 0);

    test_iterators();

    test_memory_safety();
    assert(Tracker::alive == 0);

    test_capacity();

    std::cout << "All practice::vector tests passed!\n";
    return 0;
}