#include <iostream>
#include <thread>
#include <vector>
#include <atomic>
#include <cassert>
#include <numeric>
#include <algorithm>

#include "lockFreeABAStack.hpp"


// ─── Move-only type: verifies T doesn't need to be copyable ──────────────────
struct MoveOnly {
    int x;
    explicit MoveOnly(int v = 0) : x(v) {}
    MoveOnly(const MoveOnly&)            = delete;
    MoveOnly& operator=(const MoveOnly&) = delete;
    MoveOnly(MoveOnly&& o) noexcept : x(o.x) {}
    MoveOnly& operator=(MoveOnly&& o) noexcept { x = o.x; return *this; }
};

// ─── 1. Empty stack pop returns false ────────────────────────────────────────
void test_empty_pop() {
    LockFreeStack<int> s;
    int out;
    assert(!s.pop(out));
    std::cout << "[PASS] test_empty_pop\n";
}

// ─── 2. LIFO order is preserved ──────────────────────────────────────────────
void test_lifo_order() {
    LockFreeStack<int> s;
    s.push(1); s.push(2); s.push(3);

    int out;
    assert(s.pop(out) && out == 3);
    assert(s.pop(out) && out == 2);
    assert(s.pop(out) && out == 1);
    assert(!s.pop(out));
    std::cout << "[PASS] test_lifo_order\n";
}

// ─── 3. Push/pop interleaved ──────────────────────────────────────────────────
void test_interleaved_push_pop() {
    LockFreeStack<int> s;
    int out;

    s.push(10);
    assert(s.pop(out) && out == 10);
    assert(!s.pop(out));

    s.push(20); s.push(30);
    assert(s.pop(out) && out == 30);
    s.push(40);
    assert(s.pop(out) && out == 40);
    assert(s.pop(out) && out == 20);
    assert(!s.pop(out));
    std::cout << "[PASS] test_interleaved_push_pop\n";
}

// ─── 4. Move-only type compiles and works ─────────────────────────────────────
void test_move_only() {
    LockFreeStack<MoveOnly> s;
    s.push(MoveOnly{42});
    s.push(MoveOnly{7});

    MoveOnly out{0};
    assert(s.pop(out) && out.x == 7);
    assert(s.pop(out) && out.x == 42);
    assert(!s.pop(out));
    std::cout << "[PASS] test_move_only\n";
}

// ─── 5. Large single-threaded volume ─────────────────────────────────────────
void test_high_volume_single_thread() {
    LockFreeStack<int> s;
    constexpr int N = 100'000;

    for (int i = 0; i < N; ++i) s.push(i);

    int out;
    for (int i = N - 1; i >= 0; --i) {
        assert(s.pop(out) && out == i);
    }
    assert(!s.pop(out));
    std::cout << "[PASS] test_high_volume_single_thread\n";
}

// ─── 6. Multi-thread: N producers, M consumers, all items accounted for ──────
void test_mpmc() {
    LockFreeStack<int> s;

    constexpr int PRODUCERS     = 4;
    constexpr int CONSUMERS     = 4;
    constexpr int PER_PRODUCER  = 25'000;
    constexpr int TOTAL         = PRODUCERS * PER_PRODUCER;

    std::atomic<int> produced{0};
    std::atomic<int> consumed{0};

    std::vector<std::thread> producers, consumers;

    for (int p = 0; p < PRODUCERS; ++p) {
        producers.emplace_back([&, p]() {
            for (int i = 0; i < PER_PRODUCER; ++i) {
                s.push(p * PER_PRODUCER + i);
                produced.fetch_add(1, std::memory_order_relaxed);
            }
        });
    }

    for (int c = 0; c < CONSUMERS; ++c) {
        consumers.emplace_back([&]() {
            int val;
            while (consumed.load(std::memory_order_relaxed) < TOTAL) {
                if (s.pop(val)) {
                    consumed.fetch_add(1, std::memory_order_relaxed);
                } else {
                    std::this_thread::yield();
                }
            }
        });
    }

    for (auto& t : producers) t.join();
    for (auto& t : consumers) t.join();

    assert(produced.load() == TOTAL);
    assert(consumed.load() == TOTAL);

    int leftover;
    assert(!s.pop(leftover));
    std::cout << "[PASS] test_mpmc (" << TOTAL << " items, "
              << PRODUCERS << "P/" << CONSUMERS << "C)\n";
}

// ─── 7. Concurrent pushes only: all items recoverable afterwards ─────────────
void test_concurrent_push_then_drain() {
    LockFreeStack<int> s;

    constexpr int THREADS = 8;
    constexpr int PER_THREAD = 10'000;
    constexpr int TOTAL = THREADS * PER_THREAD;

    std::vector<std::thread> threads;
    for (int t = 0; t < THREADS; ++t) {
        threads.emplace_back([&, t]() {
            for (int i = 0; i < PER_THREAD; ++i)
                s.push(t * PER_THREAD + i);
        });
    }
    for (auto& t : threads) t.join();

    // Drain single-threaded and count
    int count = 0, val;
    while (s.pop(val)) ++count;
    assert(count == TOTAL);
    std::cout << "[PASS] test_concurrent_push_then_drain (" << TOTAL << " items)\n";
}

// ─── 8. ABA tag sanity: tag increments on every push/pop ─────────────────────
void test_tag_increments() {
    // We can't observe the tag externally, but we can stress the CAS path by
    // having one thread rapidly push/pop while another does the same,
    // and verify no item is lost or duplicated.
    LockFreeStack<int> s;
    std::atomic<int> total_popped{0};
    constexpr int OPS = 50'000;

    auto worker = [&](int base) {
        int val;
        for (int i = 0; i < OPS; ++i) {
            s.push(base + i);
            if (s.pop(val)) total_popped.fetch_add(1, std::memory_order_relaxed);
        }
    };

    std::thread t1(worker, 0);
    std::thread t2(worker, OPS);
    t1.join(); t2.join();

    // Drain remainder
    int val;
    while (s.pop(val)) total_popped.fetch_add(1, std::memory_order_relaxed);

    assert(total_popped.load() == 2 * OPS);
    std::cout << "[PASS] test_tag_increments (ABA stress)\n";
}

void test_use_after_free_stress() {
    // Run with: g++ -fsanitize=address -g
    // ASan will catch the use-after-free even if it doesn't crash natively
    LockFreeStack<int> s;
    constexpr int OPS = 500'000;
    std::atomic<bool> go{false};

    // One thread that does nothing but push/pop rapidly (maximizes frees)
    std::thread producer([&]() {
        while (!go.load()) {}
        for (int i = 0; i < OPS; ++i) s.push(i);
    });

    // One thread that pops rapidly (maximizes the load→CAS window exposure)
    std::thread consumer([&]() {
        while (!go.load()) {}
        int val;
        int count = 0;
        while (count < OPS) {
            if (s.pop(val)) ++count;
        }
    });

    go.store(true);
    producer.join();
    consumer.join();
}

// ─────────────────────────────────────────────────────────────────────────────
int main() {
    test_empty_pop();
    test_lifo_order();
    test_interleaved_push_pop();
    test_move_only();
    test_high_volume_single_thread();
    test_mpmc();
    test_concurrent_push_then_drain();
    test_tag_increments();
    // std::cout << "\nAll tests no focused in hazard pointers passed.\n";

    // test_use_after_free_stress() ;

    std::cout << "\nAll tests passed.\n";
    return 0;
}