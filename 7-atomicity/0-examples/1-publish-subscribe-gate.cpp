// Goal: 
// Prove that an atomic variable can protect non-atomic variables, but only by controlling the timeline.
// The Rule: 
// Use release to publish non-atomic data. Use acquire to wait for and read that data.

#include <atomic>
#include <thread>
#include <string>
#include <iostream>
#include <cassert>
#include <chrono>

#include <emmintrin.h> //x86 instructions

// Shared unsafe variables
std::string shared_message{""};
int shared_value{0};


// ATOMIC FLAG
std::atomic<bool> data_ready{false};

void producer_thread() {
  // Set the variables to the needed values
  shared_message = "I WORK IN CITADEL!!!";
  shared_value = 200'000;

  // std::this_thread::sleep_for(std::chrono::seconds(3));
  // Now store the atomic flag with relase, we want to write everything prior into the ram
  data_ready.store(true,std::memory_order_release);
}

void consumer_thread() {
  // Now wait for this flag, and guaranteeing that after it we have load eveything from ram into our registries
  while(!data_ready.load(std::memory_order_acquire)) {
    _mm_pause(); // modern call to avoid overpowered consumption in the loop 
  }

  assert(shared_message == "I WORK IN CITADEL!!!");
  assert(shared_value == 200'000);
}


int main() {
  std::thread t_producer{producer_thread};
  std::thread t_consumer{consumer_thread};

  t_producer.join();
  t_consumer.join();

   std::cout << "Level 2 passed: Non-atomic data safely transferred\n";


}