#include <iostream>
#include <cassert>
#include <memory>
#include <utility>
#include <type_traits>

#include "unique_ptr.hpp"
#include "unique_ptr_practice.hpp"
#include "move_forward_practice.hpp"

practice::unique_ptr<int> practice_ptr{};

// Replace this alias with your custom unique_ptr implementation.
// e.g., template <typename T, typename D = std::default_delete<T>> using test_ptr = my_std::unique_ptr<T, D>;
// template <typename T, typename D = std::default_delete<T>>
// using test_ptr = std::unique_ptr<T, D>;

// template <typename T, typename D = mine::default_delete<T>>
// using test_ptr = mine::unique_ptr<T, D>;

template <typename T, typename D = std::default_delete<T>>
using test_ptr = practice::unique_ptr<T, D>;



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
int Tracker::alive = 0;

// Derived class to test upcasting / polymorphic behavior.
struct DerivedTracker : Tracker {
    DerivedTracker(int v = 0) : Tracker(v) {}
    ~DerivedTracker() override = default;
};

// Custom deleter to verify deleter behavior and Empty Base Class Optimization (EBCO).
static int custom_deleter_calls = 0;

struct CustomDeleter {
    void operator()(Tracker* p) const {
        ++custom_deleter_calls;
        delete p;
    }
};

void test_construction() {
    {
        test_ptr<Tracker> p;
        assert(p.get() == nullptr);
        assert(!p);
    }
    {
        test_ptr<Tracker> p(nullptr);
        assert(p.get() == nullptr);
    }
    {
        test_ptr<Tracker> p(new Tracker(42));
        assert(p.get() != nullptr);
        assert(p->value == 42);
        assert((*p).value == 42);
        assert(Tracker::alive == 1);
    }
    assert(Tracker::alive == 0); // Out of scope, should delete
}

void test_move_semantics() {
  {
    test_ptr<Tracker> p1(new Tracker(10));
    test_ptr<Tracker> p2(std::move(p1));
    assert(p1.get() == nullptr);
    assert(p2.get() != nullptr);
    assert(p2->value == 10);
    assert(Tracker::alive == 1);
    
    test_ptr<Tracker> p3;
    p3 = std::move(p2);
    assert(p2.get() == nullptr);
    assert(p3.get() != nullptr);
    assert(p3->value == 10);
    assert(Tracker::alive == 1);
    
    // Self-move edge case
    // Tracker* raw = p3.get();
    p3 = std::move(p3);
    // Self move must not crash but result is undefined. In gcc it will get assigned to nullptr
    // assert(p3.get() == raw); // Standard leaves this valid but unspecified, custom ptrs should not crash.
  }
  assert(Tracker::alive == 0);
}

void test_modifiers() {
    test_ptr<Tracker> p(new Tracker(1));
    Tracker* raw = p.release();
    assert(p.get() == nullptr);
    assert(Tracker::alive == 1); // Released, not destroyed
    
    p.reset(raw);
    assert(p.get() == raw);
    assert(Tracker::alive == 1);
    
    p.reset(new Tracker(2));
    assert(Tracker::alive == 1); // Old one deleted, new one created
    assert(p->value == 2);
    
    p.reset(nullptr);
    assert(p.get() == nullptr);
    assert(Tracker::alive == 0);
    
    p.reset();
    assert(p.get() == nullptr);
}

void test_swap() {
    test_ptr<Tracker> p1(new Tracker(1));
    test_ptr<Tracker> p2(new Tracker(2));
    p1.swap(p2);
    assert(p1->value == 2);
    assert(p2->value == 1);
    
    // Global swap
    using std::swap;
    swap(p1, p2);
    assert(p1->value == 1);
    assert(p2->value == 2);
}

void test_polymorphism() {
    test_ptr<DerivedTracker> p1(new DerivedTracker(99));
    test_ptr<Tracker> p2(std::move(p1)); // Upcast move via converting constructor
    assert(p1.get() == nullptr);
    assert(p2->value == 99);
    assert(Tracker::alive == 1);
}

void test_custom_deleter() {
    custom_deleter_calls = 0;
    {
        test_ptr<Tracker, CustomDeleter> p(new Tracker(5));
    }
    assert(custom_deleter_calls == 1);
    assert(Tracker::alive == 0);
}

void test_const() {
    const test_ptr<Tracker> cp(new Tracker(7));
    assert(cp.get() != nullptr);
    assert(cp->value == 7);     // operator-> on const
    assert((*cp).value == 7);   // operator*  on const
    assert(static_cast<bool>(cp));
}

void test_make_unique() {
    // Default construction via make_unique
    {
        auto p = practice::make_unique<Tracker>();
        assert(p.get() != nullptr);
        assert(Tracker::alive == 1);
    }
    assert(Tracker::alive == 0);

    // Construction with arguments — tests perfect forwarding of int
    {
        auto p = practice::make_unique<Tracker>(42);
        assert(p->value == 42);
        assert(Tracker::alive == 1);
    }
    assert(Tracker::alive == 0);

    // Return from function — tests implicit move on return (NRVO / move)
    {
        auto factory = [](int v) {
            return practice::make_unique<Tracker>(v);
        };
        auto p = factory(99);
        assert(p->value == 99);
        assert(Tracker::alive == 1);
    }
    assert(Tracker::alive == 0);

    // make_unique result can be move-assigned
    {
        test_ptr<Tracker> p;
        p = practice::make_unique<Tracker>(7);
        assert(p->value == 7);
    }
    assert(Tracker::alive == 0);
}



// void test_array() {
//     test_ptr<Tracker[]> arr(new Tracker[3]);
//     assert(arr[0].value == 0);
//     assert(Tracker::alive == 3);
// }

void test_practice_move_and_forward() {

    // -------------------------------------------------------
    // SECTION 1: testing practice::move
    // The only contract: it casts any argument to T&&
    // We verify this by observing which constructor gets called
    // -------------------------------------------------------

    struct MoveProbe {
        enum class Kind { Default, Copy, Move } last_ctor;
        MoveProbe()                      : last_ctor(Kind::Default) {}
        MoveProbe(const MoveProbe&)      : last_ctor(Kind::Copy)    {}
        MoveProbe(MoveProbe&&) noexcept  : last_ctor(Kind::Move)    {}
    };

    // move on lvalue must trigger move constructor, not copy
    {
        MoveProbe a;
        MoveProbe b(practice::move(a));
        assert(b.last_ctor == MoveProbe::Kind::Move);
    }

    // move on rvalue must still trigger move constructor
    {
        MoveProbe b(practice::move(MoveProbe{}));
        assert(b.last_ctor == MoveProbe::Kind::Move);
    }

    // without move, passing lvalue triggers copy constructor
    {
        MoveProbe a;
        MoveProbe b(a);  // no practice::move — reference binding
        assert(b.last_ctor == MoveProbe::Kind::Copy);
    }

    // -------------------------------------------------------
    // SECTION 2: testing practice::forward
    // The contract: preserves value category of original argument
    // -------------------------------------------------------

    struct ForwardProbe {
        enum class Kind { Lvalue, Rvalue } kind;
        ForwardProbe(int&)  : kind(Kind::Lvalue) {}
        ForwardProbe(int&&) : kind(Kind::Rvalue) {}
    };

    // Wrapper that uses practice::forward — simulates what make_unique does
    auto wrap = [](auto&& arg) {
        return ForwardProbe(practice::forward<decltype(arg)>(arg));
    };

    // lvalue must arrive as lvalue
    {
        int x = 5;
        ForwardProbe p = wrap(x);
        assert(p.kind == ForwardProbe::Kind::Lvalue);
    }

    // rvalue must arrive as rvalue
    {
        ForwardProbe p = wrap(42);
        assert(p.kind == ForwardProbe::Kind::Rvalue);
    }

    // without forward, named arg inside wrap is always lvalue — must fail
    {
        auto bad_wrap = [](auto&& arg) {
            return ForwardProbe(arg);  // no forward — arg has a name, so lvalue
        };
        ForwardProbe p = bad_wrap(42);  // 42 is rvalue but arrives as lvalue
        assert(p.kind == ForwardProbe::Kind::Lvalue);  // proves forward is needed
    }

    // forward preserves lvalue — does NOT steal from it
    {
        int x = 99;
        auto lval_wrap = [](auto&& arg) -> int& {
            return practice::forward<decltype(arg)>(arg);
        };
        int& ref = lval_wrap(x);
        assert(&ref == &x);  // same address — no copy, no move, no steal
        assert(x == 99);
    }

    std::cout << "practice::move and practice::forward tests passed!\n";
}



int main() {

  mine::unique_ptr<int> just_using;



    // SFINAE checks for deleted copy semantics
    static_assert(!std::is_copy_constructible<test_ptr<Tracker>>::value, "unique_ptr must not be copy constructible");
    static_assert(!std::is_copy_assignable<test_ptr<Tracker>>::value, "unique_ptr must not be copy assignable");
    
    // If this fails, your unique_ptr is 16 bytes instead of 8 bytes!
    // You need to implement EBCO or use [[no_unique_address]].
    static_assert(sizeof(test_ptr<int>) == sizeof(int*), "unique_ptr size overhead detected!");
    static_assert(sizeof(test_ptr<Tracker, CustomDeleter>) == sizeof(Tracker*), "EBCO failed for custom deleter!");

    test_construction();
    test_move_semantics();
    test_modifiers();
    test_swap();
    test_polymorphism();
    test_custom_deleter();
    test_const();
    // test_array(); 
    test_make_unique();
    test_practice_move_and_forward();
    
    // Final memory leak check
    assert(Tracker::alive == 0);
    std::cout << "All edge cases passed successfully without memory leaks!\n";
    return 0;
}