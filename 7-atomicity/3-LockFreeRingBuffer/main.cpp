#include "lock_free_ring_buffer.hpp"

#include <cassert>
#include <atomic>
#include <iostream>
#include <vector>
#include <thread>

// ─── RingBuffer compile-time checks ──────────────────────────────────────────
static_assert(RingBuffer<int, 4>::capacity() == 4);

void test_ring_buffer_basic() {
    RingBuffer<int, 4> rb;  // capacity = N-1 = 3
    assert(rb.empty());
    assert(rb.size() == 0);

    assert(rb.push(10));
    assert(rb.push(20));
    assert(rb.push(30));
    assert(rb.push(40));   
    assert(!rb.push(60));   // full


    assert(rb.size() == 4);
    assert(!rb.empty());

    int out;
    rb.pop(out);
    assert(out == 10);
    rb.pop(out);
    assert(out == 20);    
    rb.pop(out);
    assert(out == 30);

    // assert(rb.pop().value() == 10);
    // assert(rb.pop().value() == 20);
    // assert(rb.pop().value() == 30);
    // assert(!rb.pop().has_value());

    std::cout << "[PASS] ring_buffer basic\n";
}

void test_ring_buffer_spsc() {
    RingBuffer<long long, 1024> rb;
    constexpr long long N = 100'000LL;
    std::atomic<long long> sum_recv{0};

    std::thread producer([&] {
        for (long long i = 0; i < N; ++i)
            while (!rb.push(i)) {}
    });

    std::thread consumer([&] {
        long long received = 0;
        while (received < N) {
            long long v;
            bool res = rb.pop(v);
            if (res) { sum_recv += v; ++received; }
        }
    });

    producer.join();
    consumer.join();

    long long expected = N * (N - 1) / 2;
    assert(sum_recv.load() == expected);
    std::cout << "[PASS] ring_buffer SPSC throughput (N=" << N << ")\n";
}

int main() {
    test_ring_buffer_basic();
    test_ring_buffer_spsc();
    std::cout << "\nAll tests passed.\n";
}
