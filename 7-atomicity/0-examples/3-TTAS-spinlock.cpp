#include <atomic>
#include <vector>
#include <thread>
#include <cassert>
#include <iostream>

#include <immintrin.h>

constexpr std::size_t n_threads = 5;
constexpr int n_pushes = 1000;

class SpinLock {
  std::atomic<bool> locked_{false};
public:
  void lock() {
    for(;;) {
      if (!locked_.exchange(true,std::memory_order_acquire)) {
        return;
      }
      // go into the relax loop
      while(locked_.load(std::memory_order_relaxed)) {
        _mm_pause();
      }
    }
  }

  void unlock() {
    locked_.store(false,std::memory_order_release);
  }
};

void work_in_vector(std::size_t id,SpinLock& sl,std::vector<int>& vec) {
  for (int i = 0; i < n_pushes;++i) {
    sl.lock();
    vec.push_back(id);
    sl.unlock();
  }
}

int main() {
  std::vector<std::thread> threads;
  std::vector<int> shared_vec;
  SpinLock sl;

  for (std::size_t i = 0; i < n_threads;++i) {
    threads.emplace_back(work_in_vector,i,std::ref(sl),std::ref(shared_vec));
    
  }

  for (auto& t : threads) {
    t.join();
  }



  assert(shared_vec.size() == 5000);
  for (auto & el : shared_vec) {
    std::cout << el << ",";
  }
  std::cout << std::endl;
}