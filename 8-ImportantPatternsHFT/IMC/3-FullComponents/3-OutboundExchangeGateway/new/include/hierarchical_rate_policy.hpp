#pragma once
// ---------------------------------------------------------------------------
// hierarchical_rate_policy.hpp
//
// Real exchange connections rarely have just one throttle. A command must
// clear ALL applicable limits: the session-wide limit, its message-type
// limit, and sometimes a per-instrument limit. HierarchicalRatePolicy
// composes several TokenBuckets and enforces "all clear before any debit" --
// otherwise a command could partially consume one budget while being
// rejected by another, silently wasting capacity.
// ---------------------------------------------------------------------------
#include "order_command.hpp"
#include "token_bucket.hpp"
#include "types.hpp"
#include <array>
#include <chrono>
#include <optional>
#include <unordered_map>

namespace gw {

[[nodiscard]] inline RateClass classifyCommand(const OrderCommand& command) noexcept {
    switch (command.kind) {
        case CommandKind::NewOrder:      return RateClass::NewOrder;
        case CommandKind::Cancel:        return RateClass::Cancel;
        case CommandKind::Replace:       return RateClass::Replace;
        case CommandKind::MassCancel:    return RateClass::MassCancel;
        case CommandKind::Heartbeat:
        case CommandKind::Logon:
        case CommandKind::Logout:
        case CommandKind::ResendRequest: return RateClass::Session;
    }
    return RateClass::Session;
}

[[nodiscard]] inline Credits classifyCost(const OrderCommand&) noexcept {
    // Most exchanges cost every message 1 credit; some weight cancels
    // cheaper than new orders. Centralised here so the rule can change
    // without touching the scheduler.
    return 1;
}

struct RatePolicyConfig {
    Credits session_capacity{100};
    Credits session_refill_per_second{100};

    std::array<Credits, toIndex(RateClass::Count)> class_capacity{
        /*Session*/ 20, /*Cancel*/ 100, /*Replace*/ 50, /*NewOrder*/ 50, /*MassCancel*/ 5};
    std::array<Credits, toIndex(RateClass::Count)> class_refill_per_second{
        /*Session*/ 20, /*Cancel*/ 100, /*Replace*/ 50, /*NewOrder*/ 50, /*MassCancel*/ 5};
};

class HierarchicalRatePolicy {
public:
    HierarchicalRatePolicy(RatePolicyConfig config, TimePoint now)
        : config_(config), session_bucket_(config.session_capacity, config.session_refill_per_second, now) {
        for (std::size_t i = 0; i < toIndex(RateClass::Count); ++i) {
            class_buckets_[i] = TokenBucket(config.class_capacity[i], config.class_refill_per_second[i], now);
        }
    }

    // All-or-nothing: only debits every applicable bucket if every one of
    // them independently has capacity right now.
    [[nodiscard]] bool tryAcquire(const OrderCommand& command, TimePoint now) {
        const auto rate_class = classifyCommand(command);
        const auto cost = classifyCost(command);

        auto& class_bucket = class_buckets_[toIndex(rate_class)];
        TokenBucket* instrument_bucket = findInstrumentBucket(command, now);

        // Preflight: would every bucket admit this without mutating state?
        if (session_bucket_.retryAfter(cost, now).count() > 0) return false;
        if (class_bucket.retryAfter(cost, now).count() > 0) return false;
        if (instrument_bucket && instrument_bucket->retryAfter(cost, now).count() > 0) return false;

        // Commit: safe now because every gate was already checked above and
        // this whole function runs on the single session-owner thread.
        (void)session_bucket_.tryAcquire(cost, now);
        (void)class_bucket.tryAcquire(cost, now);
        if (instrument_bucket) { (void)instrument_bucket->tryAcquire(cost, now); }
        return true;
    }

    [[nodiscard]] std::chrono::nanoseconds retryAfter(const OrderCommand& command, TimePoint now) const {
        const auto rate_class = classifyCommand(command);
        const auto cost = classifyCost(command);

        auto wait = std::max(session_bucket_.retryAfter(cost, now),
                              class_buckets_[toIndex(rate_class)].retryAfter(cost, now));

        if (const TokenBucket* instrument_bucket = findInstrumentBucketConst(command)) {
            wait = std::max(wait, instrument_bucket->retryAfter(cost, now));
        }
        return wait;
    }

private:
    [[nodiscard]] TokenBucket* findInstrumentBucket(const OrderCommand& command, TimePoint now) {
        if (command.kind != CommandKind::NewOrder) return nullptr; // example policy: only new orders capped per-instrument
        const auto instrument_id = std::get<NewOrderRequest>(command.payload).instrument_id;
        auto it = instrument_buckets_.find(instrument_id);
        if (it == instrument_buckets_.end()) {
            it = instrument_buckets_.emplace(instrument_id, TokenBucket(20, 20, now)).first;
        }
        return &it->second;
    }

    [[nodiscard]] const TokenBucket* findInstrumentBucketConst(const OrderCommand& command) const {
        if (command.kind != CommandKind::NewOrder) return nullptr;
        const auto instrument_id = std::get<NewOrderRequest>(command.payload).instrument_id;
        auto it = instrument_buckets_.find(instrument_id);
        return it == instrument_buckets_.end() ? nullptr : &it->second;
    }

    RatePolicyConfig config_;
    TokenBucket session_bucket_;
    std::array<TokenBucket, toIndex(RateClass::Count)> class_buckets_{
        TokenBucket(1, 1, TimePoint{}), TokenBucket(1, 1, TimePoint{}), TokenBucket(1, 1, TimePoint{}),
        TokenBucket(1, 1, TimePoint{}), TokenBucket(1, 1, TimePoint{})};
    mutable std::unordered_map<InstrumentId, TokenBucket> instrument_buckets_;
};

} // namespace gw
