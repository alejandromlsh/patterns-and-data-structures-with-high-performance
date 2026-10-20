#pragma once
// ---------------------------------------------------------------------------
// heartbeat_controller.hpp
//
// Heartbeat is session LIVENESS, not "send a message every N seconds no
// matter what". Any outbound or inbound activity resets the relevant timer;
// a Heartbeat/TestRequest exchange lets both sides tell an idle connection
// apart from a dead/unresponsive one.
// ---------------------------------------------------------------------------
#include "types.hpp"
#include <chrono>
#include <cstdint>

namespace gw {

class HeartbeatController {
public:
    struct Action {
        enum class Kind : std::uint8_t { None, SendHeartbeat, SendTestRequest, DeclareTimeout };
        Kind kind{Kind::None};
    };

    explicit HeartbeatController(std::chrono::seconds interval, TimePoint now)
        : interval_(interval), last_inbound_(now), last_outbound_(now) {}

    void onInboundActivity(TimePoint now) noexcept {
        last_inbound_ = now;
        test_request_outstanding_ = false;
    }

    void onOutboundActivity(TimePoint now) noexcept { last_outbound_ = now; }

    // Call periodically from the session's timer tick; convert the returned
    // Action into an actual session-level OrderCommand (Heartbeat/TestRequest)
    // or a SessionEvent (HeartbeatTimeout).
    [[nodiscard]] Action poll(TimePoint now) noexcept {
        const auto since_inbound = std::chrono::duration_cast<std::chrono::seconds>(now - last_inbound_);
        const auto since_outbound = std::chrono::duration_cast<std::chrono::seconds>(now - last_outbound_);

        if (test_request_outstanding_ && since_inbound >= interval_) {
            return Action{Action::Kind::DeclareTimeout};
        }
        if (since_inbound >= interval_ && !test_request_outstanding_) {
            test_request_outstanding_ = true;
            return Action{Action::Kind::SendTestRequest};
        }
        if (since_outbound >= interval_) {
            return Action{Action::Kind::SendHeartbeat};
        }
        return Action{Action::Kind::None};
    }

private:
    std::chrono::seconds interval_;
    TimePoint last_inbound_;
    TimePoint last_outbound_;
    bool test_request_outstanding_{false};
};

} // namespace gw
