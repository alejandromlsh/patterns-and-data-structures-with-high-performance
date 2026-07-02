// Goal: 
// Prove that an atomic variable perfectly protects itself from being corrupted by multiple threads.
// The Rule: 
// Use relaxed when you only care about the counter itself, and no other variables rely on it.

#include <atomic>
#include <thread>
#include <cassert>
#include <iostream>
#include <vector>


std::atomic<int> counter{0};
std::size_t len = 10'000;


void work_increment() {
  for (std::size_t i = 0; i < len;++i) {
    counter.fetch_add(1,std::memory_order_relaxed);
  }
}

int main() {
  std::vector<std::thread> threads;

  for (std::size_t i = 0; i < 10;++i) {
    threads.emplace_back(work_increment);
  }

  for (auto&t : threads) {
    t.join();
  }

  assert(counter.load() == 100'000);
  std::cout << "all increments were added, as mathematically should be. No store has override other\n";
}