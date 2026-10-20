// =============================================================================
// mdfeed/core/types.hpp
//
// PURPOSE
//   Vocabulary types shared by every module of the inbound market-data feed:
//   identifiers, integer prices, quantities, sides and sequence numbers.
//
// RESPONSIBILITY BOUNDARY
//   Type definitions and tiny constexpr helpers only. No I/O, no state, no
//   protocol knowledge, no book knowledge. Every other module depends on this
//   header, so it must stay dependency-free and cheap to include.
//
// OWNERSHIP
//   All types here are trivially copyable value types. They are copied freely
//   and never own heap memory, so there is no ownership question to answer.
//
// CONCURRENCY MODEL
//   Immutable definitions; safe to use from any thread.
//
// HOT-PATH STATUS
//   Hot. Everything is a fixed-width scalar or a small struct so that the
//   compiler can keep pipeline state in registers.
//
// ALLOCATION BEHAVIOUR
//   None.
//
// KEY INVARIANTS
//   * Prices are signed integer ticks. Never floating point: binary feeds
//     publish integers, and float arithmetic would make price-level keys
//     non-associative and book aggregation non-reproducible.
//   * Quantities are unsigned; subtracting below zero is a protocol error and
//     must be detected explicitly rather than wrapped.
//   * kInvalidOrderId / kInvalidPrice are reserved sentinels and never appear
//     as live values.
//
// DESIGN ALTERNATIVES
//   * Strong typedefs (a `Price` class wrapping std::int64_t) would prevent
//     mixing a price with a quantity at compile time. It is the right choice in
//     a production codebase; here plain aliases keep the interview-sized code
//     readable and greppable. The trade-off is documented in DESIGN_GUIDE.md.
//   * Decimal price representation was rejected: exchange feeds already publish
//     integer ticks plus a scale factor carried in the instrument definition.
// =============================================================================
#pragma once

#include <cstdint>
#include <limits>

namespace mdfeed {

// Signed because some venues publish negative prices (spreads, energy
// products) and because subtraction of two prices must not wrap.
using Price = std::int64_t;

// Unsigned: a resting quantity is never negative. Underflow is a protocol
// violation that the book reports as a Status, not something we silently wrap.
using Quantity = std::uint64_t;

using OrderId = std::uint64_t;
using InstrumentId = std::uint32_t;

// Packet-level sequence number, per channel. 64-bit so that a long trading day
// cannot wrap and so gap arithmetic never overflows.
using SeqNum = std::uint64_t;

// Nanoseconds since an unspecified epoch. Feed timestamps are venue-defined;
// the pipeline never interprets them, it only propagates them.
using Timestamp = std::int64_t;

using ChannelId = std::uint8_t;
using SessionId = std::uint32_t;

// Fixed underlying type: the value is serialised on the wire, so its width must
// be part of the ABI rather than an implementation detail of the compiler.
enum class Side : std::uint8_t {
    Buy = 0,
    Sell = 1,
};

[[nodiscard]] constexpr Side opposite(Side side) noexcept {
    return side == Side::Buy ? Side::Sell : Side::Buy;
}

[[nodiscard]] constexpr const char* to_string(Side side) noexcept {
    return side == Side::Buy ? "Buy" : "Sell";
}

inline constexpr OrderId kInvalidOrderId = 0;
inline constexpr InstrumentId kInvalidInstrumentId = 0;
inline constexpr Price kInvalidPrice = std::numeric_limits<Price>::min();

// Index type used by the fixed-capacity node pool and by intrusive lists.
// 32-bit indices instead of pointers: they halve the size of a book node,
// survive pool reallocation, and make the whole book relocatable/serialisable.
using NodeIndex = std::uint32_t;
inline constexpr NodeIndex kNullNode = std::numeric_limits<NodeIndex>::max();

}  // namespace mdfeed
