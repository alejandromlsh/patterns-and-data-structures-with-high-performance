#pragma once
// ---------------------------------------------------------------------------
// session_state_machine.hpp
//
// SPECIAL EXPLANATION:
//
// SessionStateMachine owns *connectivity and protocol lifecycle*, never
// individual orders (that is OrderStateStore's job). The critical interview
// point: "TCP connected" and "safe to send application traffic" are NOT the
// same thing. A session must also be logged on, sequence-synchronized, and
// past any mandatory recovery step before an order is allowed out.
//
// Typical transitions:
//   Disconnected -> Connecting -> TcpConnected -> LogonSent -> Active
//   Active       -> Recovering              (sequence gap / reconnect)
//   Active       -> LogoutSent -> Closing    (graceful shutdown)
//   Recovering   -> Active                   (reconciliation complete)
//   Any          -> Failed / Disconnected    (fatal protocol error, socket close)
// ---------------------------------------------------------------------------
#include <cstdint>

namespace gw {

enum class SessionState : std::uint8_t {
    Disconnected,
    Connecting,
    TcpConnected,
    LogonSent,
    Active,
    Recovering,
    LogoutSent,
    Closing,
    Failed
};

enum class SessionEvent : std::uint8_t {
    ConnectSucceeded,
    ConnectFailed,
    LogonReceived,
    LogonRejected,
    LogoutReceived,
    LogoutTimeout,
    SocketClosed,
    HeartbeatTimeout,
    SequenceGapDetected,
    RecoveryComplete,
    AdminRequestedLogout
};

class SessionStateMachine {
public:
    [[nodiscard]] SessionState state() const noexcept { return state_; }

    // Application orders/cancels/replaces/mass-cancels.
    [[nodiscard]] bool canSendApplicationTraffic() const noexcept {
        return state_ == SessionState::Active;
    }

    // Logon/Logout/Heartbeat/TestRequest/ResendRequest -- allowed in a
    // wider set of states than application traffic.
    [[nodiscard]] bool canSendSessionTraffic() const noexcept {
        switch (state_) {
            case SessionState::TcpConnected:
            case SessionState::LogonSent:
            case SessionState::Active:
            case SessionState::Recovering:
            case SessionState::LogoutSent:
                return true;
            default:
                return false;
        }
    }

    void onEvent(SessionEvent event) {
        switch (state_) {
            case SessionState::Disconnected:
                if (event == SessionEvent::ConnectSucceeded) state_ = SessionState::TcpConnected;
                break;
            case SessionState::Connecting:
                if (event == SessionEvent::ConnectSucceeded) state_ = SessionState::TcpConnected;
                else if (event == SessionEvent::ConnectFailed) state_ = SessionState::Disconnected;
                break;
            case SessionState::TcpConnected:
                if (event == SessionEvent::LogonReceived) state_ = SessionState::Active;
                else if (event == SessionEvent::LogonRejected) state_ = SessionState::Failed;
                else if (event == SessionEvent::SocketClosed) state_ = SessionState::Disconnected;
                break;
            case SessionState::LogonSent:
                if (event == SessionEvent::LogonReceived) state_ = SessionState::Active;
                else if (event == SessionEvent::LogonRejected) state_ = SessionState::Failed;
                else if (event == SessionEvent::SocketClosed) state_ = SessionState::Disconnected;
                break;
            case SessionState::Active:
                if (event == SessionEvent::SequenceGapDetected) state_ = SessionState::Recovering;
                else if (event == SessionEvent::AdminRequestedLogout) state_ = SessionState::LogoutSent;
                else if (event == SessionEvent::HeartbeatTimeout) state_ = SessionState::Failed;
                else if (event == SessionEvent::SocketClosed) state_ = SessionState::Disconnected;
                break;
            case SessionState::Recovering:
                if (event == SessionEvent::RecoveryComplete) state_ = SessionState::Active;
                else if (event == SessionEvent::SocketClosed) state_ = SessionState::Disconnected;
                break;
            case SessionState::LogoutSent:
                if (event == SessionEvent::LogoutReceived) state_ = SessionState::Closing;
                else if (event == SessionEvent::LogoutTimeout) state_ = SessionState::Closing;
                break;
            case SessionState::Closing:
                if (event == SessionEvent::SocketClosed) state_ = SessionState::Disconnected;
                break;
            case SessionState::Failed:
                if (event == SessionEvent::ConnectSucceeded) state_ = SessionState::TcpConnected;
                break;
        }
    }

private:
    SessionState state_{SessionState::Disconnected};
};

} // namespace gw
