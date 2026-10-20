#pragma once
// ---------------------------------------------------------------------------
// outbound_scheduler.hpp
//
// The OutboundScheduler is the heart of the "second hour" implementation.
// Its job is NOT "pop a priority queue". Before a command may be handed to
// the transport it must be:
//   1. Legal given SessionStateMachine state and OrderStateStore state
//      (checked by ExchangeSession, NOT here -- the scheduler has no
//      compile-time dependency on either, and assumes eligibility was
//      pre-filtered at the ingress drain point).
//   2. Not superseded by a newer pending command (coalescing).
//   3. Within all applicable rate budgets (HierarchicalRatePolicy).
//   4. Sent in an order consistent with priority (Emergency > Cancel >
//      Replace > NewOrder > Session by default) and FIFO within a priority.
//
// ---------------------------------------------------------------------------
// SLOT / GENERATION INVARIANT (read before touching the coalescing code)
//
// Coalescing must modify an element in the MIDDLE of a FIFO lane. Physically
// erasing from the middle of a FixedFifo would mean shifting elements, which
// is O(n) and would invalidate every recorded position. So instead:
//
//   * At push time we record the element's PHYSICAL buffer slot plus a
//     monotonically increasing `generation` into CoalescingIndex.
//   * A slot is stable for the lifetime of its element (push_back/push_front
//     move head_/count_, they never relocate elements), and a pop_front
//     followed by push_front of the same element returns it to the SAME slot,
//     so a throttled requeue does not invalidate the index.
//   * A popped slot may later be reused by a different command. `generation`
//     is what makes that detectable: a lookup re-verifies generation AND
//     client order id AND the tombstone flag before trusting the pointer.
//   * Every path that removes an element from a lane erases the index entry,
//     but ONLY if the entry still refers to that exact generation. Erasing
//     unconditionally would drop a newer entry for the same order that lives
//     in a different lane (e.g. a Cancel in the Cancel lane while a NewOrder
//     for the same order is still in the NewOrder lane).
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
    // Compile-time storage per lane. Config::per_priority_capacity is a
    // runtime soft cap that may lower, but never raise, this bound.
    static constexpr std::size_t kLaneStorage = 4096;

    struct Config {
        std::size_t per_priority_capacity{kLaneStorage};
        bool enable_cancel_replace_coalescing{true};
        bool reject_new_orders_when_congested{true};
    };

    enum class EnqueueResult : std::uint8_t {
        Accepted,
        Coalesced,             // Superseded an older unsent command in place
        ResolvedLocally,       // Cancel annihilated an unsent NewOrder: nothing will be sent
        RejectedQueueFull,
        RejectedInvalidState   // e.g. a Replace behind an unsent Cancel
    };

    OutboundScheduler(Config config, HierarchicalRatePolicy& rate_policy, BackpressurePolicy& backpressure)
        : config_(config), rate_policy_(rate_policy), backpressure_(backpressure) {
        if (config_.per_priority_capacity == 0 || config_.per_priority_capacity > kLaneStorage) {
            config_.per_priority_capacity = kLaneStorage;
        }
    }

    [[nodiscard]] EnqueueResult enqueue(OrderCommand command) {
        const auto priority = command.priority;
        if (toIndex(priority) >= toIndex(Priority::Count)) {
            return EnqueueResult::RejectedInvalidState;
        }
        const ClientOrderId client_order_id = command.clientOrderId();

        // ---- Coalescing against an existing unsent command for this order --
        // Implements the rules table documented in coalescing_index.hpp.
        if (config_.enable_cancel_replace_coalescing && client_order_id != 0) {
            if (auto located = locate(client_order_id)) {
                const auto existing_kind = located->pending->command.kind;

                if (command.kind == CommandKind::Replace && existing_kind == CommandKind::Replace) {
                    // Newest Replace wins. Overwrite in place: the queue does
                    // not grow, FIFO position is retained, and the older
                    // payload never reaches the wire.
                    const std::uint64_t generation = ++generation_;
                    located->pending->command    = std::move(command);
                    located->pending->generation = generation;
                    coalescing_index_.insert(client_order_id,
                                             CoalescingIndex::Handle{located->handle.priority,
                                                                     located->handle.slot, generation});
                    return EnqueueResult::Coalesced;
                }

                if (command.kind == CommandKind::Cancel && existing_kind == CommandKind::Replace) {
                    // Cancel supersedes a pending Replace: amending an order
                    // we are about to pull is wasted budget. Tombstone the
                    // Replace and let the Cancel enqueue normally below.
                    located->pending->cancelled = true;
                    coalescing_index_.erase(client_order_id);
                } else if (command.kind == CommandKind::Cancel && existing_kind == CommandKind::NewOrder) {
                    // The NewOrder never touched the wire, so both sides can
                    // be annihilated locally: zero exchange messages, zero
                    // rate budget, no round trip. The caller MUST react to
                    // ResolvedLocally by forgetting the order in
                    // OrderStateStore, since no exchange reply will arrive.
                    located->pending->cancelled = true;
                    coalescing_index_.erase(client_order_id);
                    return EnqueueResult::ResolvedLocally;
                } else if (command.kind == CommandKind::Replace && existing_kind == CommandKind::Cancel) {
                    // The order is already being pulled; amending it is not a
                    // meaningful intent. Refuse rather than racing ourselves.
                    return EnqueueResult::RejectedInvalidState;
                }
            }
        }

        auto& queue = queues_[toIndex(priority)];

        // Runtime soft cap, so Config::per_priority_capacity has real effect.
        if (queue.size() >= config_.per_priority_capacity) {
            return EnqueueResult::RejectedQueueFull;
        }

        auto action = backpressure_.decide(command, pending_count_, config_.per_priority_capacity);
        if (action == BackpressureAction::RejectUpstream && command.kind == CommandKind::NewOrder &&
            !config_.reject_new_orders_when_congested) {
            // Operator opted for best-effort admission over fast rejection.
            action = BackpressureAction::Accept;
        }
        switch (action) {
            case BackpressureAction::Accept:
                break; // fall through to push below
            case BackpressureAction::Coalesce:
                // Congested and nothing to coalesce against (we would have
                // returned above if there were): refuse rather than grow.
                return EnqueueResult::RejectedQueueFull;
            case BackpressureAction::RejectUpstream:
            case BackpressureAction::EscalateRisk:
                return EnqueueResult::RejectedQueueFull;
            case BackpressureAction::DropLocally:
                return EnqueueResult::ResolvedLocally; // handled by discarding
        }

        const std::uint64_t generation = ++generation_;
        PendingCommand pending{std::move(command), /*cancelled=*/false, generation};
        if (!queue.push_back(std::move(pending))) {
            return EnqueueResult::RejectedQueueFull;
        }
        ++pending_count_;

        if (client_order_id != 0) {
            coalescing_index_.insert(client_order_id,
                                     CoalescingIndex::Handle{priority,
                                                             static_cast<std::uint32_t>(queue.back_slot()),
                                                             generation});
        }
        return EnqueueResult::Accepted;
    }

    // Marks every unsent pending command for this order as a tombstone.
    // Used when a Cancel arrives for an order whose NewOrder never reached
    // the wire: both can be dropped locally instead of round-tripping.
    // Returns how many pending commands were tombstoned.
    std::size_t cancelPendingFor(ClientOrderId client_order_id) {
        if (client_order_id == 0) return 0;
        coalescing_index_.erase(client_order_id);
        std::size_t tombstoned = 0;
        for (auto& queue : queues_) {
            queue.for_each_mutable([&](PendingCommand& pending) {
                if (pending.cancelled) return;
                if (pending.command.clientOrderId() != client_order_id) return;
                pending.cancelled = true;
                ++tombstoned;
            });
        }
        return tombstoned;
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
                // Generation-guarded so a newer entry for the same order in
                // another lane is not collateral damage.
                eraseIndexIfPointsTo(pending.command.clientOrderId(), pending.generation);
                continue; // tombstoned: skip without consuming rate budget
            }

            if (!rate_policy_.tryAcquire(pending.command, now)) {
                // Not eligible yet: put it back at the front of its own
                // queue so ordering is preserved, then stop this priority
                // for now (lower priorities must not jump ahead of it).
                // push_front returns the element to the SAME physical slot it
                // came from, so any CoalescingIndex handle stays valid.
                (void)queue.push_front(std::move(pending));
                break;
            }

            eraseIndexIfPointsTo(pending.command.clientOrderId(), pending.generation);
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

    // Number of orders currently tracked as "newest unsent command" by the
    // coalescing index. Exposed for tests and operational introspection.
    [[nodiscard]] std::size_t coalescingIndexSize() const noexcept { return coalescing_index_.size(); }

private:
    struct PendingCommand {
        OrderCommand command;
        bool cancelled{false};
        std::uint64_t generation{0};
    };

    struct Located {
        PendingCommand* pending;
        CoalescingIndex::Handle handle;
    };

    // Resolves an index handle to a live, verified pending command. Returns
    // nullopt if the handle is stale (slot reused, generation moved on, the
    // element was tombstoned, or the identity does not match).
    [[nodiscard]] std::optional<Located> locate(ClientOrderId client_order_id) {
        const auto handle = coalescing_index_.find(client_order_id);
        if (!handle) return std::nullopt;
        if (toIndex(handle->priority) >= toIndex(Priority::Count)) return std::nullopt;
        auto* pending = queues_[toIndex(handle->priority)].at_slot(handle->slot);
        if (!pending) return std::nullopt;
        if (pending->generation != handle->generation) return std::nullopt; // slot reused
        if (pending->cancelled) return std::nullopt;
        if (pending->command.clientOrderId() != client_order_id) return std::nullopt;
        return Located{pending, *handle};
    }

    void eraseIndexIfPointsTo(ClientOrderId client_order_id, std::uint64_t generation) {
        if (client_order_id == 0) return;
        const auto handle = coalescing_index_.find(client_order_id);
        if (handle && handle->generation == generation) {
            coalescing_index_.erase(client_order_id);
        }
    }

    [[nodiscard]] std::optional<Priority> selectNonEmptyPriority() const {
        for (std::size_t i = 0; i < toIndex(Priority::Count); ++i) {
            if (!queues_[i].empty()) return static_cast<Priority>(i);
        }
        return std::nullopt;
    }

    Config config_;
    HierarchicalRatePolicy& rate_policy_;
    BackpressurePolicy& backpressure_;

    std::array<FixedFifo<PendingCommand, kLaneStorage>, toIndex(Priority::Count)> queues_;
    CoalescingIndex coalescing_index_;
    std::size_t pending_count_{0};
    std::uint64_t generation_{0};
};

} // namespace gw
