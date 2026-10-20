#pragma once
// ---------------------------------------------------------------------------
// types.hpp
//
// Core value types shared by every component of the outbound exchange
// gateway. Nothing here owns state or does I/O -- it is pure vocabulary.
// ---------------------------------------------------------------------------
#include <chrono>
#include <cstdint>

namespace gw {

// ---- Identifiers -----------------------------------------------------------
// Use integer ticks/ids, never floating point, for anything that touches
// the wire or a hash map key. Doubles introduce rounding and equality bugs.
using ClientOrderId   = std::uint64_t;   // Assigned by us, unique per session/day
using ExchangeOrderId = std::uint64_t;   // Assigned by the exchange on ack
using RequestId       = std::uint64_t;   // Correlates a request with its response
using InstrumentId    = std::uint32_t;   // Local dense id, mapped from symbol
using PriceTicks      = std::int64_t;    // Integer price in minimum tick units
using Quantity        = std::uint64_t;   // Integer shares/contracts/lots

using Clock     = std::chrono::steady_clock; // Monotonic: never use system_clock for durations
using TimePoint = Clock::time_point;

// ---- Order semantics --------------------------------------------------------
enum class Side : std::uint8_t { Buy, Sell };

enum class TimeInForce : std::uint8_t {
    Day,   // Valid for the trading day
    IOC,   // Immediate-or-cancel
    FOK,   // Fill-or-kill
    GTC    // Good-till-cancel
};

// The kind of intent a command carries. Session-lifecycle kinds
// (Heartbeat/Logon/Logout/ResendRequest) travel through the same pipeline as
// application traffic so that ordering and rate accounting stay consistent.
enum class CommandKind : std::uint8_t {
    NewOrder,
    Cancel,
    Replace,
    MassCancel,
    Heartbeat,
    Logon,
    Logout,
    ResendRequest
};

[[nodiscard]] constexpr bool isApplicationCommand(CommandKind kind) noexcept {
    return kind == CommandKind::NewOrder ||
           kind == CommandKind::Cancel ||
           kind == CommandKind::Replace ||
           kind == CommandKind::MassCancel;
}

// ---- Scheduling priority -----------------------------------------------------
// Finite, known set of priority lanes -> array of FIFOs, not a heap.
// Ordered so that toIndex(Priority::Emergency) == 0 is drained first.
enum class Priority : std::uint8_t {
    Emergency = 0,  // Kill switch / mass cancel
    Cancel    = 1,  // Risk-reducing: cancels
    Replace   = 2,  // Risk-neutral/reducing amendments
    NewOrder  = 3,  // Risk-adding: new orders
    Session   = 4,  // Logon/Logout/Heartbeat/ResendRequest
    Count
};

[[nodiscard]] constexpr std::size_t toIndex(Priority p) noexcept {
    return static_cast<std::size_t>(p);
}

// ---- Rate-limit classification ----------------------------------------------
// Deliberately separate from Priority: an exchange may throttle message
// *types* independently of how urgently we want to send them locally.
enum class RateClass : std::uint8_t {
    Session,
    Cancel,
    Replace,
    NewOrder,
    MassCancel,
    Count
};

[[nodiscard]] constexpr std::size_t toIndex(RateClass c) noexcept {
    return static_cast<std::size_t>(c);
}

} // namespace gw
