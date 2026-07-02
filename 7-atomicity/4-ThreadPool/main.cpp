#include "thread_pool_practice.hpp"

#include <cassert>
#include <atomic>
#include <iostream>
#include <vector>

using namespace practice;

// ─── ThreadPool tests ─────────────────────────────────────────────────────────
void test_thread_pool_basic() {
    ThreadPool pool(4);

    // auto f1 = pool.submit([] { return 42; });
    std::future<int> f1 = pool.submit([] { return 42; });

    assert(f1.get() == 42);

    // auto f2 = pool.submit([](int a, int b) { return a + b; }, 10, 32);
    std::future<int> f2 = pool.submit([](int a, int b) { return a + b; }, 10, 32);
    assert(f2.get() == 42);

    std::cout << "[PASS] thread_pool basic\n";
}

void test_thread_pool_parallel_accumulate() {
    ThreadPool pool(std::thread::hardware_concurrency());
    constexpr int N = 1'000;

    std::vector<std::future<int>> futs;
    futs.reserve(N);
    for (int i = 0; i < N; ++i)
        futs.push_back(pool.submit([i] { return i; }));

    long long total = 0;
    for (auto& f : futs) total += f.get();

    assert(total == (long long)N * (N - 1) / 2);
    std::cout << "[PASS] thread_pool parallel_accumulate (N=" << N << ")\n";
}

void test_thread_pool_exception_propagation() {
    ThreadPool pool(2);
    auto fut = pool.submit([]() -> int { throw std::runtime_error("boom"); });
    try {
        fut.get();
        assert(false && "should have thrown");
    } catch (const std::runtime_error& e) {
        assert(std::string(e.what()) == "boom");
    }
    std::cout << "[PASS] thread_pool exception propagation\n";
}

int main() {
    test_thread_pool_basic();
    test_thread_pool_parallel_accumulate();
    test_thread_pool_exception_propagation();
    std::cout << "\nAll tests passed.\n";
}
