#pragma once
// ---------------------------------------------------------------------------
// backpressure_policy.hpp
//
// "The queue is full, return false" is not a policy -- it silently treats a
// cancel the same as a new order, which is exactly backwards for risk. This
// makes the decision explicit and testable, and keeps it out of
// OutboundScheduler's control flow.
// ---------------------------------------------------------------------------
#include "order_command.hpp"
#include <cstdint>

namespace gw {

enum class BackpressureAction : std::uint8_t {
    Accept,          // Capacity is fine, enqueue normally
    Coalesce,        // Replace an existing unsent pending command instead of growing the queue
    RejectUpstream,  // Tell the producer now: do not accept, do not silently drop
    DropLocally,     // Safe to discard without notifying (e.g. cancel of an order never transmitted)
    EscalateRisk      // Reserved lane exhausted too: raise an operational alarm
};

struct SchedulerCapacity {
    std::size_t emergency_reserve{64};   // Kill switch / mass cancel lane
    std::size_t cancel_reserve{512};     // Risk-reducing lane, protected from new-order bursts
    std::size_t normal_capacity{8192};   // Shared by replace/new-order/session traffic
};

class BackpressurePolicy {
public:
    explicit BackpressurePolicy(SchedulerCapacity capacity) : capacity_(capacity) {}

    [[nodiscard]] BackpressureAction decide(const OrderCommand& command,
                                             std::size_t pending,
                                             std::size_t capacity) const noexcept {
        switch (command.kind) {
            case CommandKind::MassCancel:
                return pending < capacity_.emergency_reserve + capacity ? BackpressureAction::Accept
                                                                          : BackpressureAction::EscalateRisk;
            case CommandKind::Cancel:
                return pending < capacity_.cancel_reserve + capacity ? BackpressureAction::Accept
                                                                       : BackpressureAction::EscalateRisk;
            case CommandKind::Replace:
                return pending < capacity ? BackpressureAction::Accept : BackpressureAction::Coalesce;
            case CommandKind::NewOrder:
                return pending < capacity ? BackpressureAction::Accept : BackpressureAction::RejectUpstream;
            default: // Session traffic: never blocked by application backpressure
                return BackpressureAction::Accept;
        }
    }

private:
    SchedulerCapacity capacity_;
};

} // namespace gw
