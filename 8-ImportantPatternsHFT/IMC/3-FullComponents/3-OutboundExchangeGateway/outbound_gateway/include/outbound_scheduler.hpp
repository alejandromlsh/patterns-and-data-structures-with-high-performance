#pragma once
// ---------------------------------------------------------------------------
// outbound_scheduler.hpp
//
// The OutboundScheduler is the heart of the "second hour" implementation.
// Its job is NOT "pop a priority queue". Before a command may be handed to
// the transport it must be:
//   1. Legal given SessionStateMachine state (checked by ExchangeSession,
//      not here -- the scheduler assumes eligibility has already been
//      pre-filtered, or it asks a shared OrderStateStore reference).
//   2. Not superseded by a newer pending command (coalescing).
//   3. Within all applicable rate budgets (HierarchicalRatePolicy).
//   4. Sent in an order consistent with priority (Emergency > Cancel >
//      Replace > NewOrder > Session by default) and FIFO within a priority.
// ---------------------------------------------------------------------------
#include "backpressure_policy.hpp"
#include "coalescing_index.hpp"
#include "hierarchical_rate_policy.hpp"
#include "order_command.hpp"
#include "ring_buffer.hpp"
#include "types.hpp"
#include <array>
#include <cstdint>
#include <optional>

namespace gw {

class OutboundScheduler {
public:
    struct Config {
        std::size_t per_priority_capacity{4096};
        bool enable_cancel_replace_coalescing{true};
        bool reject_new_orders_when_congested{true};
    };

    enum class EnqueueResult : std::uint8_t {
        Accepted,
        Coalesced,
        RejectedQueueFull,
        RejectedInvalidState
    };

    OutboundScheduler(Config config, HierarchicalRatePolicy& rate_policy, BackpressurePolicy& backpressure)
        : config_(config), rate_policy_(rate_policy), backpressure_(backpressure) {}

    [[nodiscard]] EnqueueResult enqueue(OrderCommand command) {
        const auto priority = command.priority;
        auto& queue = queues_[toIndex(priority)];

        if (config_.enable_cancel_replace_coalescing && command.kind == CommandKind::Replace) {
            if (auto handle = coalescing_index_.find(command.clientOrderId())) {
                // In a full implementation: locate the slot via `handle`,
                // overwrite its payload in place, bump `generation`, and
                // return Coalesced without growing the queue. Left as an
                // exercise -- FixedFifo would need an in-place update API.
                (void)handle;
            }
        }

        const auto action = backpressure_.decide(command, pending_count_, queue.capacity());
        switch (action) {
            case BackpressureAction::Accept:
                break; // fall through to push below
            case BackpressureAction::Coalesce:
                return EnqueueResult::Coalesced;
            case BackpressureAction::RejectUpstream:
            case BackpressureAction::EscalateRisk:
                return EnqueueResult::RejectedQueueFull;
            case BackpressureAction::DropLocally:
                return EnqueueResult::Accepted; // accepted-and-discarded is still "handled"
        }

        PendingCommand pending{std::move(command), /*cancelled=*/false, /*generation=*/++generation_};
        if (!queue.push_back(std::move(pending))) {
            return EnqueueResult::RejectedQueueFull;
        }
        ++pending_count_;
        return EnqueueResult::Accepted;
    }

    // Marks every unsent pending command for this order as a tombstone.
    // Used when a Cancel arrives for an order whose NewOrder never reached
    // the wire: both can be dropped locally instead of round-tripping.
    void cancelPendingFor(ClientOrderId client_order_id) {
        coalescing_index_.erase(client_order_id);
        // A full implementation walks the relevant queue(s) and sets
        // `cancelled = true` on the matching PendingCommand slot(s).
    }

    // Drains as many eligible commands as the rate policy currently allows.
    // SendFn signature: void(OrderCommand&&)
    template <typename SendFn>
    std::size_t drain(TimePoint now, SendFn&& send) {
        std::size_t sent = 0;
        for (;;) {
            const auto priority = selectNonEmptyPriority();
            if (!priority) break;

            auto& queue = queues_[toIndex(*priority)];
            auto maybe_pending = queue.pop_front();
            if (!maybe_pending) break; // shouldn't happen given selectNonEmptyPriority
            PendingCommand pending = std::move(*maybe_pending);

            if (pending.cancelled) {
                --pending_count_;
                continue; // tombstoned: skip without consuming rate budget
            }

            if (!rate_policy_.tryAcquire(pending.command, now)) {
                // Not eligible yet: put it back at the front of its own
                // queue so ordering is preserved, then stop this priority
                // for now (lower priorities must not jump ahead of it).
                (void)queue.push_front(std::move(pending));
                break;
            }

            coalescing_index_.erase(pending.command);
            --pending_count_;
            send(std::move(pending.command));
            ++sent;
        }
        return sent;
    }

    // For the session event loop to schedule a wake-up instead of busy-spinning
    // waiting on a throttled queue. Peeks the head command of every non-empty
    // priority lane and returns the earliest time any of them becomes
    // eligible under the rate policy.
    [[nodiscard]] std::optional<TimePoint> nextEligibleTime(TimePoint now) const {
        std::optional<std::chrono::nanoseconds> soonest;
        for (std::size_t i = 0; i < toIndex(Priority::Count); ++i) {
            const auto* pending = queues_[i].front();
            if (!pending || pending->cancelled) continue;
            const auto wait = rate_policy_.retryAfter(pending->command, now);
            if (!soonest || wait < *soonest) soonest = wait;
        }
        return soonest ? std::optional<TimePoint>(now + *soonest) : std::nullopt;
    }

    [[nodiscard]] std::size_t pending() const noexcept { return pending_count_; }

private:
    struct PendingCommand {
        OrderCommand command;
        bool cancelled{false};
        std::uint64_t generation{0};
    };

    [[nodiscard]] std::optional<Priority> selectNonEmptyPriority() const {
        for (std::size_t i = 0; i < toIndex(Priority::Count); ++i) {
            if (!queues_[i].empty()) return static_cast<Priority>(i);
        }
        return std::nullopt;
    }

    Config config_;
    HierarchicalRatePolicy& rate_policy_;
    BackpressurePolicy& backpressure_;

    std::array<FixedFifo<PendingCommand, 4096>, toIndex(Priority::Count)> queues_;
    CoalescingIndex coalescing_index_;
    std::size_t pending_count_{0};
    std::uint64_t generation_{0};
};

} // namespace gw
