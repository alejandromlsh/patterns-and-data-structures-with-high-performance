// Goal: 
// Protect a complex block of code (like modifying a std::vector) so multiple threads can safely use it concurrently.
// The Rule: 
// Use atomic exchange to build a lock. A lock ensures only one thread enters a block of code at a time (Mutual Exclusion).

#include <atomic>
#include <vector>
#include <thread>
#include <cassert>
#include <iostream>

#include <immintrin.h>





class SpinLock {

  std::atomic<bool> locked_{false};

public:

  void lock() {
    while(locked_.exchange(true,std::memory_order_acquire)) {
      _mm_pause();
    }
  }

  void unlock() {
    locked_.store(false,std::memory_order_release);
  }

};

SpinLock my_lock;
std::vector<std::size_t> shared_vector;

void vector_work(std::size_t thread_id) {
  
  for (std::size_t i = 0; i < 1000; ++i) {
    my_lock.lock();


    shared_vector.push_back(thread_id);

    my_lock.unlock();

  }

}

int main() {

  std::vector<std::thread> threads;

  for (std::size_t i = 0; i < 5;++i) {
    threads.emplace_back(vector_work,i);
  }

  for (auto & t : threads) {
    t.join();
  }

  assert(shared_vector.size() == 5000); // assure no data race has make stores lost

  // simply to take a look
  for (auto & el: shared_vector) {
    std::cout << el << ",";
  }
  std::cout << std::endl;
  

}