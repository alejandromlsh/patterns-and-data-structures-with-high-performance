#pragma once
#include <array>
#include <atomic>
#include <type_traits>
#include <optional>
#include <cassert>
#include <iostream>
#include <thread>
#include <chrono>

/*
  Single Producer Single Consumer
*/


template<std::size_t SIZE>
    requires ((SIZE & (SIZE - 1)) == 0)
class RingBuffer {
public:
  RingBuffer() = default;

  RingBuffer(const RingBuffer& other) = delete;
  RingBuffer(RingBuffer&& other) = delete;
  
  RingBuffer& operator=(const RingBuffer& other) = delete;
  RingBuffer& operator=(RingBuffer&& other) = delete;

  bool push(std::int64_t val) noexcept {
    std::size_t head = head_.load(std::memory_order_relaxed);
    if ((head - cached_tail_) == SIZE) {
      cached_tail_ = tail_.load(std::memory_order_acquire);
      if ((head - cached_tail_) == SIZE) {
        return false; // full
      }
    }
    buffer_[head & mask_] = val;
    head_.store(head + 1,std::memory_order_release);
    return true;
  }

  bool pop(std::int64_t& out) {
    std::size_t tail = tail_.load(std::memory_order_relaxed);
    if ((cached_head_ - tail) == 0) {
      cached_head_ = head_.load(std::memory_order_acquire);
      if ((cached_head_ - tail) == 0) {
        return false;
      }
    }
  }




private:
  std::atomic<std::size_t> head_{0};
  std::size_t cached_tail_{0};

  std::atomic<std::size_t> tail_{0};
  std::size_t cached_head_{0};

  std::array<std::int64_t,SIZE> buffer_;

  std::size_t mask_ = SIZE - 1;
};

#if defined(__x86_64__) || defined(_M_X64)
    #include <immintrin.h> // For _mm_pause()
#endif

// ... [Insert your RingBuffer class here exactly as provided] ...

// Helper function to prevent CPU pipeline flushes during tight spin-loops
inline void spin_pause() {
#if defined(__x86_64__) || defined(_M_X64)
    _mm_pause();
#else
    std::this_thread::yield();
#endif
}

void test_concurrent_spsc() {
    // 1024 capacity to force frequent wrapping and cache-line boundary crossings
    RingBuffer<1024> rb;
    constexpr std::uint64_t NUM_MESSAGES = 50'000'000;

    std::cout << "--- Iniciando test concurrente (Stress Test) ---" << std::endl;
    auto start_time = std::chrono::high_resolution_clock::now();

    // PRODUCER THREAD
    std::thread producer([&rb]() {
        for (std::uint64_t i = 1; i <= NUM_MESSAGES; ++i) {
            // Spin until push is successful
            while (!rb.push(i)) {
                spin_pause();
            }
        }
    });

    // CONSUMER THREAD
    std::thread consumer([&rb]() {
        for (std::uint64_t i = 1; i <= NUM_MESSAGES; ++i) {
            std::uint64_t val = 0;
            // Spin until pop is successful
            while (!rb.pop(val)) {
                spin_pause();
            }
            
            // THE MOST CRITICAL ASSERTION:
            // If acquire/release semantics are flawed, 'val' might read stale memory
            // resulting in out-of-order numbers or garbage data.
            if (val != i) {
                std::cerr << "[FATAL] Corrupción de datos detectada. Esperado: " 
                          << i << ", Obtenido: " << val << std::endl;
                std::abort();
            }
        }
    });

    producer.join();
    consumer.join();

    auto end_time = std::chrono::high_resolution_clock::now();
    std::chrono::duration<double> diff = end_time - start_time;

    std::cout << "[OK] " << NUM_MESSAGES << " mensajes transferidos exitosamente sin corrupción." << std::endl;
    std::cout << "[INFO] Tiempo transcurrido: " << diff.count() << " segundos." << std::endl;
    std::cout << "[INFO] Throughput: " << (NUM_MESSAGES / diff.count()) / 1'000'000.0 << " millones ops/sec." << std::endl;
}

int main() {
    // 1. Keep your original sanity checks
    RingBuffer<4> rb;
    std::uint64_t value = 0;
    
    std::cout << "--- Iniciando pruebas unitarias básicas ---" << std::endl;
    assert(rb.push(10)); assert(rb.push(20)); assert(rb.push(30)); assert(rb.push(40));
    assert(!rb.push(50));
    assert(rb.pop(value) && value == 10);
    assert(rb.pop(value) && value == 20);
    assert(rb.push(50)); assert(rb.push(60)); assert(!rb.push(70));
    assert(rb.pop(value) && value == 30); assert(rb.pop(value) && value == 40);
    assert(rb.pop(value) && value == 50); assert(rb.pop(value) && value == 60);
    assert(!rb.pop(value));
    std::cout << "[OK] Pruebas básicas (Single-thread) superadas.\n\n";

    // 2. Run the rigorous concurrent lock-free test
    test_concurrent_spsc();

    return 0;
}