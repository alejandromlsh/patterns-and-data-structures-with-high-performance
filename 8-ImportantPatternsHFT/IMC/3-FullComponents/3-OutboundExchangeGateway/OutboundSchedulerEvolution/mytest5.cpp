#include <algorithm>
#include <array>
#include <chrono>
#include <cstdint>
#include <iostream>
#include <unordered_map>
using Clock = std::chrono::steady_clock;
using TimePoint = Clock::time_point;
using Credits = std::uint64_t;

using OrderID = std::uint64_t;
using InstrumentID = std::uint32_t;

/////////////////////
// Enums and structs
// Type of command
enum class CommandKind : std::uint8_t {
  NewOrder,
  Cancel,
  Replace,
  MassCancel,
  HeartBeat
};

// Different kind of messages the exchange accept
enum class RateClass : std::uint8_t {
  Session,
  Cancel,
  Replace,
  NewOrder,
  MassCancel,
  Count
};

[[nodiscard]] constexpr std::size_t toIndex(RateClass rc) noexcept {
  return static_cast<std::size_t>(rc);
}

// Priority: Represent our priority. Which messages are more crucial and should
// be choosen in any given moment
enum class Priority : std::uint8_t {
  Emergency = 0,
  Cancel = 1,
  Replace = 2,
  NewOrder = 3,
  Session = 4,
  Count
};
[[nodiscard]] constexpr std::size_t toIndex(Priority p) noexcept {
  return static_cast<std::size_t>(p);
}

// Backpressure actions. 3 different choices
enum class BackPressureActions : std::uint8_t {
  Accept,
  Reject,
  EscalateUpstream
};

struct CommandOrder {
  OrderID order_id;
  InstrumentID instrument_id;
  CommandKind kind{CommandKind::NewOrder};
  Priority priority{Priority::NewOrder};
};

[[nodiscard]] inline RateClass classify_command(CommandOrder command) {
  switch (command.kind)
  {
  case CommandKind::NewOrder:
    return RateClass::NewOrder;
  case CommandKind::Cancel:
    return RateClass::Cancel;
  case CommandKind::Replace:
    return RateClass::Replace;
  case CommandKind::MassCancel:
    return RateClass::MassCancel;
  case CommandKind::HeartBeat:
    return RateClass::Session;
  }
  return RateClass::Session;
}

struct RatePolicyConfig {
  Credits session_capacity{100};
  Credits session_refill_per_second{100};
  std::array<Credits, toIndex(RateClass::Count)> class_capacity{20, 50, 50,
                                                                    100, 5};

  std::array<Credits, toIndex(RateClass::Count)> class_refill_per_second{
      20, 50, 50, 100, 5};
};

///////////////////////

// Task: Single thread FIFO ring buffer that allows reinserting
template <typename T, std::size_t CAPACITY>
  requires(CAPACITY > 1) && ((CAPACITY & (CAPACITY - 1)) == 0) &&
          std::is_nothrow_move_assignable_v<T> &&
          std::is_nothrow_move_constructible_v<T>
class FixedFIFO {
 public:
  [[nodiscard]] bool push_back(T value) noexcept {
    if ((head_ - tail_) == CAPACITY) {
      return false;  // buffer full
    }
    buffer_[head_++ & mask_] = std::move(value);
    return true;
  }

  // reinsertion, in case we took one element to try to send but then it was not
  // possible
  [[nodiscard]] bool push_front(T value) noexcept {
    if ((head_ - tail_) == CAPACITY) {
      return false;  // buffer full although this should never happen since is
                     // use Single threaded and is a reinsertion
    }
    buffer_[--tail_ & mask_] = std::move(value);
    return true;
  }

  [[nodiscard]] bool pop_front(T& out) noexcept {
    if ((head_ - tail_) == 0) {
      return false;  // buffer empty
    }
    out = std::move(buffer_[tail_++ & mask_]);
    return true;
  }

  [[nodiscard]] bool empty() const noexcept { return head_ == tail_; }

  static constexpr std::size_t capacity() noexcept { return CAPACITY; }
  [[nodiscard]] std::size_t size() const noexcept { return head_ - tail_; }

 private:
  static constexpr std::size_t mask_ = CAPACITY - 1;

  std::size_t head_{0};
  std::size_t tail_{0};

  std::array<T, CAPACITY> buffer_;
};

// Task: Does this Order has budget?
class TokenBucket {
 public:
  TokenBucket(Credits capacity, Credits refill_per_second, TimePoint now)
      : capacity_{capacity},
        available_{capacity},
        refill_per_second_{refill_per_second},
        last_refill_{now} {}

  TokenBucket() noexcept : TokenBucket(1, 1, TimePoint{}) {
    // necessary for the array
  }

  [[nodiscard]] bool try_acquire(Credits cost = 1, TimePoint now=Clock::now()) noexcept {
    refill(now);

    if (cost > available_) {
      return false;
    }
    available_ -= cost;
    return true;
  }

  [[nodiscard]] std::chrono::nanoseconds retry_after(Credits cost = 1,
                                                     TimePoint now = Clock::now()) noexcept {
    // check refill without mutating
    Credits available = available_;
    const auto elapsed = std::chrono::duration_cast<std::chrono::nanoseconds>(
        now - last_refill_);

    Credits gained = static_cast<Credits>(
        (static_cast<__int128_t>(elapsed.count() * refill_per_second_)) /
        1'000'000'000LL);

    available = std::min(capacity_, available + gained);
    if (cost <= available) {
      return std::chrono::nanoseconds::zero();
    }
    /////
    Credits deficit = cost - available;

    const auto nanoseconds =
        (static_cast<__int128_t>(deficit) * 1'000'000'000LL) /
        refill_per_second_;
    return std::chrono::nanoseconds{static_cast<std::int64_t>(nanoseconds)};
  }

 private:
  Credits capacity_;
  Credits available_;
  Credits refill_per_second_;
  TimePoint last_refill_;

  void refill(TimePoint now) {
    const auto elapsed = std::chrono::duration_cast<std::chrono::nanoseconds>(
        now - last_refill_);

    Credits gained = static_cast<Credits>(
        (static_cast<__int128_t>(elapsed.count()) * refill_per_second_) /
        1'000'000'000LL);

    if (gained <= 0) {
      return;
    }
    available_ = std::min(capacity_, available_ + gained);
    last_refill_ = now;
  }
};

// Does this message has session and class budged
class HierarchicalRatePolicy {
 public:
  HierarchicalRatePolicy(RatePolicyConfig config, TimePoint now = Clock::now())
      : session_bucket_(config.session_capacity,
                        config.session_refill_per_second, now) {
    for (std::size_t rate_class = 0; rate_class < toIndex(RateClass::Count);
         ++rate_class) {
      class_buckets_[rate_class] =
          TokenBucket(config.class_capacity[rate_class],
                      config.class_refill_per_second[rate_class], now);
    }
  }

   [[nodiscard]] bool try_acquire(CommandOrder command, TimePoint now) noexcept {
    auto & class_bucket = class_buckets_[toIndex(classify_command(command))];

    if (class_bucket.retry_after(cost,now).count() > 0) return false;
    if (session_bucket_.retry_after(cost,now).count() > 0) return false;

    (void)class_bucket.try_acquire(cost,now);
    (void)session_bucket_.try_acquire(cost,now);
    return true;
   }

 private:
 Credits cost = 1;
  TokenBucket session_bucket_;
  std::array<TokenBucket, toIndex(RateClass::Count)> class_buckets_;
};

// Check if FIFOS full to accept incoming messages, and decide what to do if
// full in function of command kind
class BackpressurePolicy {
 public:
  [[nodiscard]] BackPressureActions decide(const CommandOrder& command,
                                           std::size_t capacity,
                                           std::size_t pending) noexcept {
    switch (command.kind) {
        // this 2 cases are more tricky so escalate
      case CommandKind::Cancel:
      case CommandKind::MassCancel:
        return pending < capacity ? BackPressureActions::Accept
                                  : BackPressureActions::EscalateUpstream;

      default:
        return pending < capacity ? BackPressureActions::Accept
                                  : BackPressureActions::Reject;
    }
  }
};

// Task: Which message go out next
class OutboundScheduler {
 public:
  static constexpr std::size_t fifo_capacity = 1024;
  enum class EnqueueResult : std::uint8_t { Accepted, RejectedFIFOfull };

  OutboundScheduler(HierarchicalRatePolicy& rate_policy, BackpressurePolicy backpressure) :
  hirarchical_rate_policy_{rate_policy},backpressure_policy_{backpressure} {}

  [[nodiscard]] EnqueueResult enqueue(CommandOrder command) {
    auto& queue = queues_by_priority_[toIndex(command.priority)];
    const auto action = backpressure_policy_.decide(command,fifo_capacity,pending_);
    if (action != BackPressureActions::Accept) return EnqueueResult::RejectedFIFOfull;
    if (!queue.push_back(std::move(command))) return EnqueueResult::RejectedFIFOfull;
    ++pending_;

    return EnqueueResult::Accepted;
  }

  // Return the number of drained messages
  template <typename SendFunction>
  std::size_t drain(TimePoint now, SendFunction&& send) {
    std::size_t sent = 0;
    for (std::size_t i = 0; i < toIndex(Priority::Count);++i) {
      auto & queue = queues_by_priority_[i];
      for (;;) {
        CommandOrder command;
        if (!queue.pop_front(command)) break;
        if (!hirarchical_rate_policy_.try_acquire(command,now)) {
          (void)queue.push_front(std::move(command));
          return sent;
          // if no budget to send, reintegrate in its position and return sent.
          // What if there is no budget from certain message but there is for the next?
        }
        --pending_;
        send(command);
        ++sent;
      }
    }
    return sent;
  }
  std::size_t pending() const noexcept {return pending_;}
 private:
  HierarchicalRatePolicy& hirarchical_rate_policy_;
  BackpressurePolicy& backpressure_policy_;
  std::array<FixedFIFO<CommandOrder, fifo_capacity>, toIndex(Priority::Count)>
      queues_by_priority_;
  std::size_t pending_{0};
};
////////////////// New
struct CoalescingHandle {
  Priority priority{};
  std::uint64_t generation{0};
};

class CoalescingIndex {
  public:
  [[nodiscard]] std::optional<CoalescingHandle> find(OrderID id) const {
    auto it = latest_.find(id);
    return it== latest_.end() ? std::nullopt : std::optional<CoalescingHandle>(it->second);
  }

  void insert(OrderID id,CoalescingHandle handle) {latest_[id] = handle;}
  void erase(OrderID id) {latest_.erase(id);}

  private:
    std::unordered_map<OrderID,CoalescingHandle> latest_;
}


////////////

int main() {
  TimePoint now = Clock::now();
  RatePolicyConfig cfg;
  cfg.session_capacity = 2;
  cfg.session_refill_per_second = 2;
  HierarchicalRatePolicy rate_policy(cfg, now);
  BackpressurePolicy backpressure;
  OutboundScheduler scheduler(rate_policy, backpressure);

  // Enqueue a NewOrder FIRST, then a Cancel -- priority must still win.
  (void)scheduler.enqueue({1,100,CommandKind::NewOrder, Priority::NewOrder});
  (void)scheduler.enqueue({2,0,CommandKind::Cancel, Priority::Cancel});
  (void)scheduler.enqueue({3,0,CommandKind::Cancel, Priority::Cancel});
  (void)scheduler.enqueue({4,101,CommandKind::NewOrder, Priority::NewOrder});

  std::cout << "-- enqueued NewOrder(1), Cancel(2), Cancel(3), NewOrder(4) in that ARRIVAL order --\n";
  std::cout << "-- session budget is only 2/s, so drain() can send exactly 2 before throttling --\n";

  std::size_t sent = scheduler.drain(now, [](const CommandOrder& c) {
    std::cout << "  SENT client_order_id=" << c.order_id
               << (c.kind == CommandKind::Cancel ? "  (Cancel)" : "  (NewOrder)") << "\n";
  });
  std::cout << "  drained " << sent << " commands this pass, " << scheduler.pending() << " still pending\n";
  std::cout << "  -> notice: BOTH Cancels went out before any NewOrder, despite arriving after NewOrder(1)\n";

  std::cout << "step4 OK\n";
  return 0;
}
