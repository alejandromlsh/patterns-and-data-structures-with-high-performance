#include <algorithm>
#include <array>
#include <chrono>
#include <cstdint>
#include <iostream>
#include <stdexcept>
#include <thread>

using Clock = std::chrono::steady_clock;
using TimePoint = Clock::time_point;
using Credits = std::uint64_t;

class TokenBucket {
 public:
  TokenBucket() : TokenBucket(1, 1, TimePoint{}) {}
  TokenBucket(Credits capacity, Credits refill_per_second,
              TimePoint now = Clock::now())
      : available_{capacity},
        capacity_{capacity},
        refill_per_second_{refill_per_second},
        last_refill_{now} {
    // CAPACity o refill per second podrian ser 0, si las queremos apagar para
    // un tipo determinado de mensaje if (capacity <= 0 || refill_per_second <=
    // 0) {
    //   throw std::invalid_argument(
    //       "capacity and refill must be strictly positive");
    // }
  }
  [[nodiscard]] bool try_acquire(Credits cost, TimePoint now) noexcept {
    refill(now);
    if (cost > available_) {
      return false;
    }
    available_ -= cost;
    return true;
  }

  // Esta funcion queremos que no modifique el estado de la clase. Por eso no
  // podemos invocar a refill
  [[nodiscard]] std::chrono::nanoseconds retry_after(
      Credits cost, TimePoint now) const noexcept {
    /// Parte equivalente a refill. Calculamos projected que es equivalente a
    /// gained; calculamos si hay altun credito mas available en el momento de
    /// la llamada
    Credits available = available_;
    const auto elapsed = std::chrono::duration_cast<std::chrono::nanoseconds>(
        now - last_refill_);
    const Credits projected_gain =
        (elapsed.count() > 0)
            ? static_cast<Credits>((static_cast<__int128_t>(elapsed.count()) *
                                    refill_per_second_) /
                                   1'000'000'000LL)
            : 0;
    available = std::min(capacity_, available + projected_gain);

    if (available >= cost) {
      return std::chrono::nanoseconds::zero();  // retry now
    }

    const Credits deficit = cost - available;
    if (refill_per_second_ == 0)
      return std::chrono::nanoseconds::
          max();  // si por algun motivo lo configuramos asi para algun mensaje

    const auto nanoseconds =
        (static_cast<__int128_t>(deficit) / refill_per_second_) *
        1'000'000'000LL;
    return std::chrono::nanoseconds{static_cast<std::int64_t>(nanoseconds)};
  }

  [[nodiscard]] Credits available() const noexcept { return available_; }
  [[nodiscard]] Credits capacity() const noexcept { return capacity_; }

 private:
  Credits available_;
  Credits capacity_;
  Credits refill_per_second_;
  TimePoint last_refill_;

  void refill(TimePoint now) noexcept {
    auto elapsed = std::chrono::duration_cast<std::chrono::nanoseconds>(
        now - last_refill_);
    if (elapsed.count() <= 0) return;

    const Credits gained = static_cast<Credits>(
        (static_cast<__int128_t>(elapsed.count()) * refill_per_second_) /
        1'000'000'000LL);

    // el check es necessario porque la division es entera y trunca. los tokens
    // no se devuelven fraccionalmente si ganamos un token cada 10 microsegundos
    // y solo han pasado 10 nanosegundos gain es, y debe ser 0
    if (gained > 0) {
      available_ = std::min(capacity_, available_ + gained);
      last_refill_ = now;  // only update if there is a gain. Otherwise we would
                           // loose fractions of time that are valid
    }
  }
};

using ClientOrderId = std::uint64_t;
using InstrumentId = std::int64_t;

enum class CommandType : std::uint8_t {
  NewOrder,
  Cancel,
  Replace,
  MassCancel,
  HeartBeat
};

enum class Priority : std::uint8_t {
  Emergency = 0,
  Cancel = 1,
  Replace = 2,
  NewOrder = 3,
  Session = 4,
  Count
};

// short function to take priority and extract a inex, for the array of
// TokenBuckets
[[nodiscard]] constexpr std::size_t toIndex(Priority p) noexcept {
  return static_cast<std::size_t>(p);
}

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

struct OrderCommand {
  // Side side
  CommandType type{CommandType::NewOrder};
  Priority priority{Priority::NewOrder};
  ClientOrderId client_order_id{0};
  InstrumentId instrumentId{0};
  /////
  Credits cost = 1;
};

[[nodiscard]] inline RateClass classify_command_into_rateclass(
    const OrderCommand order) noexcept {
  switch (order.type) {
    case CommandType::NewOrder:
      return RateClass::NewOrder;
      break;  // unnecesary since we return
    case CommandType::Cancel:
      return RateClass::Cancel;
    case CommandType::Replace:
      return RateClass::Replace;
    case CommandType::MassCancel:
      return RateClass::MassCancel;
    case CommandType::HeartBeat:
      return RateClass::Session;
  }
  return RateClass::Session;
}

struct RatePolicyConfig {
  Credits session_capacity{100};
  Credits session_refill_per_second{100};
  std::array<Credits, toIndex(RateClass::Count)> class_capacity{
      20, 100, 50, 50, 5};  // puedes usar todo tu seesion budget en Cancel,
                            // pero no en MassCance;
  std::array<Credits, toIndex(RateClass::Count)> class_refill_per_second{
      20, 100, 50, 50, 5};
};

class HierarchicalRatePolicy {
 public:
  HierarchicalRatePolicy(RatePolicyConfig config, TimePoint now)
      : session_bucket_(config.session_capacity,
                        config.session_refill_per_second, now) {
    for (std::size_t i = 0; i < toIndex(RateClass::Count); ++i) {
      class_buckets_[i] = TokenBucket(config.class_capacity[i],
                                      config.class_refill_per_second[i], now);
    }
  }

  [[nodiscard]] bool tryAcquire(const OrderCommand& command,
                                TimePoint now) noexcept {
    const auto rate_class = classify_command_into_rateclass(command);
    auto& class_bucket = class_buckets_[toIndex(rate_class)];

    Credits cost = command.cost;

    if (session_bucket_.retry_after(cost, now).count() > 0) return false;
    if (class_bucket.retry_after(cost, now).count() > 0) return false;

    // now we know there is budget, since rety_aget return - or less
    (void)session_bucket_.try_acquire(cost, now);
    (void)class_bucket.try_acquire(cost, now);
    return true;
  }

  std::chrono::nanoseconds retryAfter(const OrderCommand& command,
                                      TimePoint now) noexcept {
    Credits cost = command.cost;
    const auto rate_class = classify_command_into_rateclass(command);

    return std::max(session_bucket_.retry_after(cost, now),
                    class_buckets_[toIndex(rate_class)].retry_after(cost, now));
  }

 private:
  TokenBucket session_bucket_;
  std::array<TokenBucket, toIndex(RateClass::Count)> class_buckets_;
};

using CommandKind = CommandType;

// A basic FIFO ring buffer,. but it must support insertion at tail
// in case the scheduler takes a element from it but fail to deliver, it must
// place it back in its position to keep the priorities
template <typename T, std::size_t CAPACITY>
  requires(CAPACITY > 1) && ((CAPACITY & (CAPACITY - 1)) == 0) &&
          std::is_nothrow_move_assignable_v<T> &&
          std::is_nothrow_move_constructible_v<T>
class FixedFIFO {
 public:
  FixedFIFO() = default;
  ~FixedFIFO() = default;
  FixedFIFO(const FixedFIFO& other) = delete;
  FixedFIFO& operator=(const FixedFIFO& other) = delete;

  [[nodiscard]] bool push_back(T value) noexcept {
    if ((head_ - tail_) == CAPACITY) {
      return false;  // full buffer
    }
    buffer_[head_++ & mask_] = std::move(value);
    return true;
  }

  [[nodiscard]] bool push_front(T value) noexcept {
    if ((head_ - tail_) == 0) {
      return false;  // full
    }
    buffer_[--tail_ & mask_] = std::move(value);
    return true;
  }

  [[nodiscard]] std::optional<T> pop_front() noexcept {
    if ((head_ - tail_) == 0) {
      return std::nullopt;  // empty
    }
    T val{std::move(buffer_[tail_++ & mask_])};
    return val;
  }
  static constexpr std::size_t capacity() { return CAPACITY; }
  std::size_t size() const noexcept { return head_ - tail_; }
  bool empty() const noexcept { return head_ == tail_; }

 private:
  static constexpr std::size_t mask_ = CAPACITY - 1;

  std::size_t head_{0};

  std::size_t tail_{0};

  std::array<T, CAPACITY> buffer_;
};

///// BACK PRESSURE. WHAT TO DO WHEN THE FIFO ARE FULL

// HierarchicalRatePolicy -> its task is to say if a message can get out or not
// FIFO -> task is to contain elements and tell when they become full
// // BackPressurePolicy -> What to do when messages are arriving and the FIFOS
// are full.
//                           - Acept them and erase something that was there?
//                           - Reject and loose them
//                           - EscalateRisk to some element to decide what to do
//                           or notify somehting
enum class BackpressureAction : std::uint8_t {
  Accept,
  RejectUpstream,
  EscalateRisk
};

class BackpressurePolicy {
 public:
  /// A toy version
  [[nodiscard]] BackpressureAction decide(const OrderCommand& command,
                                          std::size_t pending,
                                          std::size_t capacity) {
    switch (command.type) {
      case CommandType::Cancel:
      case CommandType::MassCancel:
        // Both types above are tricky and dangerous if forgotten so escalate
        // ristk
        return pending < capacity ? BackpressureAction::Accept
                                  : BackpressureAction::EscalateRisk;
      default:
        // for normal types, simplu rekect
        return pending < capacity ? BackpressureAction::Accept
                                  : BackpressureAction::RejectUpstream;
        break;
    }
  }
};

///// Now we finally reach the scheduler itself: one FixedFifo per priority lane

class OutboundScheduler {
 public:
  static constexpr std::size_t kLaneCapacity = 64;

  enum class EnqueueResult : std::uint8_t { Accepted, RejectedQueueFull };

  OutboundScheduler(HierarchicalRatePolicy& rate_policy,
                    BackpressurePolicy& backpressure)
      : rate_policy_(rate_policy), backpressure_(backpressure) {}

  [[nodiscard]] EnqueueResult enqueue(OrderCommand command) {
    auto& queue = queues_by_priority_[toIndex(command.priority)];
    const auto action = backpressure_.decide(command, pending_, kLaneCapacity);
    if (action != BackpressureAction::Accept)
      return EnqueueResult::RejectedQueueFull;
    if (!queue.push_back(std::move(command))) {
      return EnqueueResult::RejectedQueueFull;
    }
    ++pending_;
    return EnqueueResult::Accepted;
  }

  template <typename SendFn>
  std::size_t drain(TimePoint now, SendFn&& send) {
    std::size_t sent = 0;
    // First loop is to go queue by queue starting for the queue with biggest
    // priority
    for (std::size_t i = 0; i < toIndex(Priority::Count); ++i) {
      auto& queue = queues_by_priority_[i];
      // second loop iterate in such queue elsement by element
      for (;;) {
        auto maybe_cmd = queue.pop_front();
        if (!maybe_cmd) break;  // necesary because is a optional
        OrderCommand cmd = std::move(maybe_cmd.value());
        if (!rate_policy_.tryAcquire(cmd, now)) {
          (void)queue.push_front(std::move(
              cmd));  // devolver a la queue preservando el sitio. Y parar drain
          return sent;
        }
        --pending_;
        send(cmd);  // el callback que pasamos y que se encarga de actualmente
                    // enviar
        ++sent;
      }
    }
    return sent;
  }

  [[nodiscard]] std::size_t pending() const noexcept {return pending_;}

 private:
  HierarchicalRatePolicy& rate_policy_;
  BackpressurePolicy& backpressure_;
  std::array<FixedFIFO<OrderCommand, kLaneCapacity>, toIndex(Priority::Count)>
      queues_by_priority_;
  std::size_t pending_{0};  // is this not a array as well?
};

int main() {
  TimePoint now = Clock::now();
  RatePolicyConfig cfg;
  cfg.session_capacity = 2;
  cfg.session_refill_per_second = 2;
  HierarchicalRatePolicy rate_policy(cfg, now);
  BackpressurePolicy backpressure;
  OutboundScheduler scheduler(rate_policy, backpressure);

  // Enqueue a NewOrder FIRST, then a Cancel -- priority must still win.
  (void)scheduler.enqueue({CommandKind::NewOrder, Priority::NewOrder, 1, 100});
  (void)scheduler.enqueue({CommandKind::Cancel, Priority::Cancel, 2, 0});
  (void)scheduler.enqueue({CommandKind::Cancel, Priority::Cancel, 3, 0});
  (void)scheduler.enqueue({CommandKind::NewOrder, Priority::NewOrder, 4, 101});

  std::cout << "-- enqueued NewOrder(1), Cancel(2), Cancel(3), NewOrder(4) in "
               "that ARRIVAL order --\n";
  std::cout << "-- session budget is only 2/s, so drain() can send exactly 2 "
               "before throttling --\n";

  std::size_t sent = scheduler.drain(now, [](const OrderCommand& c) {
    std::cout << "  SENT client_order_id=" << c.client_order_id
              << (c.type == CommandKind::Cancel ? "  (Cancel)" : "  (NewOrder)")
              << "\n";
  });
  std::cout << "  drained " << sent << " commands this pass, "
            << scheduler.pending() << " still pending\n";
  std::cout << "  -> notice: BOTH Cancels went out before any NewOrder, "
               "despite arriving after NewOrder(1)\n";

  std::cout << "step4 OK\n";
  return 0;
}
