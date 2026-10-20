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

    return std::max(
        session_bucket_.retry_after(cost, now),
        class_buckets_[toIndex(rate_class)].retry_after(cost, now));
  }

 private:
  TokenBucket session_bucket_;
  std::array<TokenBucket, toIndex(RateClass::Count)> class_buckets_;
};

using CommandKind = CommandType;
int main() {
  TimePoint now = Clock::now();
  RatePolicyConfig cfg;
  cfg.session_capacity = 3;
  cfg.session_refill_per_second = 3;
  HierarchicalRatePolicy policy(cfg, now);

  OrderCommand cancel1{CommandKind::Cancel, Priority::Cancel, 1, 0};
  OrderCommand cancel2{CommandKind::Cancel, Priority::Cancel, 2, 0};
  OrderCommand newOrder1{CommandKind::NewOrder, Priority::NewOrder, 3, 42};

  std::cout << "-- session cap=3/s is the binding constraint even though "
               "Cancel class cap=100/s --\n";
  for (int i = 1; i <= 5; ++i) {
    bool ok = policy.tryAcquire(cancel1, now);
    std::cout << "  cancel attempt " << i << ": "
              << (ok ? "SENT" : "THROTTLED (session-wide budget exhausted)")
              << "\n";
  }

  std::cout << "-- a NewOrder right now is ALSO blocked, because it shares the "
               "same session bucket --\n";
  bool ok = policy.tryAcquire(newOrder1, now);
  std::cout << "  new order attempt: " << (ok ? "SENT" : "THROTTLED") << "\n";

  (void)cancel2;
  std::cout << "step3 OK\n";
  return 0;
}
