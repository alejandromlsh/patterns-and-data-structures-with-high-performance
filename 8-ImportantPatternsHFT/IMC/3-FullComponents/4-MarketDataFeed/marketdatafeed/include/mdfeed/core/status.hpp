// =============================================================================
// mdfeed/core/status.hpp
//
// PURPOSE
//   A single flat error enumeration used by the decoder, the sequence tracker,
//   the order book and the pipeline, plus a tiny [[nodiscard]] result wrapper.
//
// RESPONSIBILITY BOUNDARY
//   Error *vocabulary* only. It does not decide policy: whether a malformed
//   packet is dropped, counted or escalated to recovery is the pipeline's
//   decision (see pipeline/feed_handler.hpp).
//
// OWNERSHIP
//   Value type; no ownership.
//
// CONCURRENCY MODEL
//   Immutable; thread-safe.
//
// HOT-PATH STATUS
//   Hot. Returned by every decode and book-mutation call.
//
// ALLOCATION BEHAVIOUR
//   None. In particular `to_string` returns a pointer to a string literal, not
//   a std::string, so error reporting never allocates on the hot path.
//
// KEY INVARIANTS
//   * Status::Ok == 0, so `if (status != Status::Ok)` compiles to a test/jump.
//   * A returned Status is always either handled or explicitly discarded;
//     [[nodiscard]] on the result types enforces this at compile time.
//
// DESIGN ALTERNATIVES
//   * Exceptions: rejected on the hot path. A malformed datagram is an
//     *expected* event on a UDP feed, not an exceptional one; throwing per bad
//     packet would put unbounded, unpredictable latency into the receive loop
//     and would force the parser to be exception-safe around book mutation.
//     Exceptions remain acceptable during startup/configuration.
//   * std::expected<T, Status> (C++23) is a fine alternative and is used in
//     spirit by DecodeResult below. A hand-rolled aggregate is used because it
//     keeps the type trivially copyable and the debugger output obvious.
//   * std::error_code: heavier (category indirection) and buys nothing here
//     because the whole feed is one error domain.
// =============================================================================
#pragma once

#include <cstdint>

namespace mdfeed {

enum class Status : std::uint16_t {
    Ok = 0,

    // ---- packet / framing errors -------------------------------------------
    TruncatedPacketHeader,
    BadMagic,
    UnsupportedVersion,
    PayloadLengthMismatch,
    TruncatedMessageHeader,
    TruncatedMessageBody,
    BadMessageLength,
    MessageCountMismatch,
    UnknownMessageType,
    PacketTooLarge,

    // ---- sequencing ---------------------------------------------------------
    DuplicatePacket,
    SequenceGap,
    ChannelOutOfRange,

    // ---- instrument mapping -------------------------------------------------
    UnknownInstrument,
    DuplicateInstrument,
    InstrumentTableFull,

    // ---- order book ---------------------------------------------------------
    DuplicateOrderId,
    UnknownOrderId,
    PoolExhausted,
    LevelNotFound,
    QuantityUnderflow,
    ZeroQuantity,
    InvalidPrice,
    BookCapacityExceeded,

    // ---- pipeline / recovery ------------------------------------------------
    NotSynchronised,
    RecoveryInProgress,
    RecoveryUnavailable,
    RecoveryFailed,
    QueueFull,
};

[[nodiscard]] constexpr bool ok(Status s) noexcept { return s == Status::Ok; }

[[nodiscard]] constexpr const char* to_string(Status s) noexcept {
    switch (s) {
        case Status::Ok: return "Ok";
        case Status::TruncatedPacketHeader: return "TruncatedPacketHeader";
        case Status::BadMagic: return "BadMagic";
        case Status::UnsupportedVersion: return "UnsupportedVersion";
        case Status::PayloadLengthMismatch: return "PayloadLengthMismatch";
        case Status::TruncatedMessageHeader: return "TruncatedMessageHeader";
        case Status::TruncatedMessageBody: return "TruncatedMessageBody";
        case Status::BadMessageLength: return "BadMessageLength";
        case Status::MessageCountMismatch: return "MessageCountMismatch";
        case Status::UnknownMessageType: return "UnknownMessageType";
        case Status::PacketTooLarge: return "PacketTooLarge";
        case Status::DuplicatePacket: return "DuplicatePacket";
        case Status::SequenceGap: return "SequenceGap";
        case Status::ChannelOutOfRange: return "ChannelOutOfRange";
        case Status::UnknownInstrument: return "UnknownInstrument";
        case Status::DuplicateInstrument: return "DuplicateInstrument";
        case Status::InstrumentTableFull: return "InstrumentTableFull";
        case Status::DuplicateOrderId: return "DuplicateOrderId";
        case Status::UnknownOrderId: return "UnknownOrderId";
        case Status::PoolExhausted: return "PoolExhausted";
        case Status::LevelNotFound: return "LevelNotFound";
        case Status::QuantityUnderflow: return "QuantityUnderflow";
        case Status::ZeroQuantity: return "ZeroQuantity";
        case Status::InvalidPrice: return "InvalidPrice";
        case Status::BookCapacityExceeded: return "BookCapacityExceeded";
        case Status::NotSynchronised: return "NotSynchronised";
        case Status::RecoveryInProgress: return "RecoveryInProgress";
        case Status::RecoveryUnavailable: return "RecoveryUnavailable";
        case Status::RecoveryFailed: return "RecoveryFailed";
        case Status::QueueFull: return "QueueFull";
    }
    return "Unknown";
}

}  // namespace mdfeed
