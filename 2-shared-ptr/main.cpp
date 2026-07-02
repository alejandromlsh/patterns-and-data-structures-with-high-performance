#include <iostream>
#include <cassert>
#include <utility>

// Include your implementation here
#include "shared_ptr_practice.hpp"

// Global tracker to ensure no memory leaks occur during testing.
struct Tracker {
    static int alive;
    int value;

    Tracker(int v = 0) : value(v) { ++alive; }
    virtual ~Tracker() { --alive; }

    // Disable copying for the tracked object itself
    Tracker(const Tracker&) = delete;
    Tracker& operator=(const Tracker&) = delete;
};

struct DerivedTracker : Tracker {
    DerivedTracker(int v = 0) : Tracker(v) {}
    ~DerivedTracker() override = default;
};

int Tracker::alive = 0;

void test_shared_ptr_basic() {
    {
        practice::shared_ptr<Tracker> p1(new Tracker(100));
        assert(p1.use_count() == 1);
        assert(p1->value == 100);
        assert(Tracker::alive == 1);

        {
            practice::shared_ptr<Tracker> p2 = p1; // Copy construction
            assert(p1.use_count() == 2);
            assert(p2.use_count() == 2);
            assert(p2->value == 100);
            assert(p1.get() == p2.get());
            assert(Tracker::alive == 1); // Still only 1 Tracker alive
        }

        assert(p1.use_count() == 1); // p2 went out of scope, count drops
        assert(Tracker::alive == 1);
    }
    assert(Tracker::alive == 0); // p1 went out of scope, memory freed
}

void test_shared_ptr_move() {
    practice::shared_ptr<Tracker> p1(new Tracker(200));
    practice::shared_ptr<Tracker> p2 = std::move(p1); // Move construction

    assert(p1.get() == nullptr);
    assert(p1.use_count() == 0);
    
    assert(p2.get() != nullptr);
    assert(p2.use_count() == 1);
    assert(p2->value == 200);
    assert(Tracker::alive == 1);
}

void test_shared_ptr_assignment() {
    practice::shared_ptr<Tracker> p1(new Tracker(1));
    practice::shared_ptr<Tracker> p2(new Tracker(2));
    
    assert(Tracker::alive == 2);

    p1 = p2; // Copy assignment, p1's old Tracker(1) should be destroyed
    
    assert(p1.use_count() == 2);
    assert(p2.use_count() == 2);
    assert(Tracker::alive == 1); // Tracker(1) is dead
    assert(p1->value == 2);
    assert(p2->value == 2);

    // Self-assignment check
    p1 = p1;
    assert(p1.use_count() == 2);
    assert(Tracker::alive == 1);
}

void test_shared_ptr_move_assignment() {
    practice::shared_ptr<Tracker> p1(new Tracker(10));
    practice::shared_ptr<Tracker> p2(new Tracker(20));

    p1 = std::move(p2); // Move assignment

    assert(p1.use_count() == 1);
    assert(p1->value == 20); // p1 took ownership of p2's object
    assert(p2.get() == nullptr);
    assert(p2.use_count() == 0);
    assert(Tracker::alive == 1); // Tracker(10) was properly destroyed
}

void test_make_shared() {
    {
        auto p1 = practice::make_shared<Tracker>(300);
        assert(p1.use_count() == 1);
        assert(p1->value == 300);
        assert(Tracker::alive == 1);

        auto p2 = p1;
        assert(p1.use_count() == 2);
        assert(p2.use_count() == 2);
    }
    assert(Tracker::alive == 0); // Control block and object destroyed together
}

void test_boolean_and_dereference() {
    practice::shared_ptr<Tracker> p1;
    assert(!p1); // Operator bool

    p1 = practice::make_shared<Tracker>(404);
    assert(p1);
    assert((*p1).value == 404); // Operator *
}

void test_shared_ptr_polymorphism() {
    {
        // 1. Polymorphic Construction (Upcasting)
        practice::shared_ptr<DerivedTracker> derived(new DerivedTracker(99));
        practice::shared_ptr<Tracker> base = derived; // Copy upcast

        assert(base.use_count() == 2);
        assert(derived.use_count() == 2);
        assert(base->value == 99);
        assert(Tracker::alive == 1);
        
        // 2. Polymorphic Assignment
        practice::shared_ptr<Tracker> base2;
        base2 = derived; // Assignment upcast
        assert(base2.use_count() == 3);

        // 3. Polymorphic Move Construction
        practice::shared_ptr<Tracker> base_moved(std::move(derived)); // Move upcast
        assert(base_moved.use_count() == 3); // base, base2, base_moved
        assert(derived.use_count() == 0);
        assert(derived.get() == nullptr);
        
        // 4. Polymorphic make_shared
        practice::shared_ptr<Tracker> base_made = practice::make_shared<DerivedTracker>(42);
        assert(base_made->value == 42);
        assert(Tracker::alive == 2); // The original (99) and the new made one (42)
    }
    
    // Everything goes out of scope here.
    assert(Tracker::alive == 0);
    std::cout << "[-] Polymorphism tests passed!\n";
}

int main() {
    std::cout << "Starting practice::shared_ptr tests...\n";

    test_shared_ptr_basic();
    test_shared_ptr_move();
    test_shared_ptr_assignment();
    test_shared_ptr_move_assignment();
    test_make_shared();
    test_boolean_and_dereference();

    // New polymorphic test
    test_shared_ptr_polymorphism();

    // Final safety check
    assert(Tracker::alive == 0);
    
    std::cout << "All tests passed! No memory leaks detected.\n";
    return 0;
}