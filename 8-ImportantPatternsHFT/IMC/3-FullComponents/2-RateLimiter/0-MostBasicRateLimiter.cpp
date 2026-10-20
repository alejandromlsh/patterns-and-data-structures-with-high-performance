#include <algorithm>
#include <chrono>
#include <cstdint>
#include <mutex>

class TockenBucketLimiter {
  double capacity_;    // max amount of tokens
  double refill_rate;  // tokens added per second
  double tokens;       // amount of tokens in any given moment

  std::mutex mtx;
  std::chrono::steady_clock::time_point last_check;

 public:
  TockenBucketLimiter(double max_capacity, double tokens_per_second)
      : capacity_{max_capacity},
        refill_rate{tokens_per_second},
        tokens{max_capacity},
        last_check{std::chrono::steady_clock::now()} {}

  bool allow_request(double tokens_requested = 1.0) {
    std::unique_lock lock(mtx);
    auto now = std::chrono::steady_clock::now();

    // Compute time since last check
    std::chrono::duration<double> elapsed = now - last_check;
    last_check = now;

    // recargar el tubo
    tokens = std::min(capacity_,tokens + (elapsed.count() * refill_rate));

    // check if there is enough tokens
    if (tokens_requested <= tokens) {
      tokens -= tokens_requested;
      return true;
    }
    return false;
  }
};


int main() {
  //set up
  TockenBucketLimiter limiter(10000000,100);

  //// some work
  double n_request_to_send = 100;
  if (limiter.allow_request(n_request_to_send)) {
    //send those n_request
  }

  // some more work
  n_request_to_send = 2000;
  if (limiter.allow_request(n_request_to_send)) {
    // send request
  }
}