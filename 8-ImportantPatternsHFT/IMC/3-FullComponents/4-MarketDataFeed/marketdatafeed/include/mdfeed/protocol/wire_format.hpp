// =============================================================================
// mdfeed/protocol/wire_format.hpp
//
// PURPOSE
//   Defines "MDF/1", an original compact binary incremental market-data
//   protocol *inspired by* the shape of common exchange feeds (fixed-width
//   integers, small typed messages, a packet header carrying a sequence number).
//   It is NOT the NASDAQ ITCH specification, contains no text from any venue
//   specification, and matches no real venue byte-for-byte.
//
// RESPONSIBILITY BOUNDARY
//   Layout constants, field offsets, message-type codes and the decoded message
//   struct. Contains no parsing logic (decoder.hpp), no book logic, no I/O.
//
// OWNERSHIP
//   `FeedMessage` is a self-contained trivially copyable value: it owns copies
//   of every scalar it needs, including the fixed-size symbol and participant
//   character arrays. It therefore never points into the receive buffer, so it
//   may safely outlive the datagram it was decoded from. This is the single most
//   important lifetime decision in the parsing layer.
//
// CONCURRENCY MODEL
//   Plain data; no synchronisation. A FeedMessage can be copied across a queue.
//
// HOT-PATH STATUS
//   Hot. sizeof(FeedMessage) is ~96 bytes (two cache lines) and it is passed by
//   const-reference to appliers, by value only where a copy is wanted.
//
// ALLOCATION BEHAVIOUR
//   None, ever. Fixed-size std::array members instead of std::string.
//
// KEY INVARIANTS
//   * All multi-byte fields are big-endian on the wire.
//   * Prices are signed 64-bit integer ticks; the tick→decimal scale lives in
//     the instrument definition, not in the price field.
//   * Every message begins with a 4-byte header {length, type, flags} where
//     `length` counts the header itself, so an unknown message type can always
//     be skipped without understanding it (forward compatibility).
//   * Declared body sizes below are exact for known types: a length mismatch is
//     a hard framing error, not something to tolerate.
//
// DESIGN ALTERNATIVES
//   * std::variant<AddOrder, CancelOrder, ...> instead of one wide struct:
//     type-safe and self-documenting, and a good production choice. Rejected
//     here because visiting a variant on the hot path either costs an indirect
//     jump through a dispatch table or forces every applier to be a template,
//     and because the flat struct keeps the decoder's per-field assignments
//     obvious in an interview setting. The trade-off is that unused fields are
//     carried along, which is cheap for a struct that stays in L1.
//   * Self-describing / TLV-per-field encoding (FIX tag=value, SBE with
//     schemas): far more flexible, considerably more expensive to parse.
//     Incremental depth feeds use fixed layouts precisely because the parse cost
//     must be a handful of loads.
//   * A `#pragma pack` struct overlaid on the buffer: fastest to write, but it
//     is undefined behaviour (strict aliasing, alignment) and offers no bounds
//     checking on hostile input. Explicitly not used anywhere in this project.
// =============================================================================
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>

#include "mdfeed/core/types.hpp"

namespace mdfeed::protocol {

inline constexpr std::uint16_t kMagic = 0x4D44;  // 'M','D'
inline constexpr std::uint8_t kVersion = 1;

// A single datagram must fit in one MTU-sized buffer. 1500-byte Ethernet MTU
// minus IP/UDP headers leaves ~1472; we allow a jumbo-ish 2048 so the buffer
// size is a power of two and still one 4 KiB page at most.
inline constexpr std::size_t kMaxDatagramSize = 2048;


// ---------------------------------------------------------------------------
// Packet header: 20 bytes, big-endian.
//   0  u16 magic
//   2  u8  version
//   3  u8  channel
//   4  u32 session
//   8  u64 packet_seq        (first sequence number covered by this packet)
//  16  u16 message_count
//  18  u16 payload_length    (bytes after this header)
// ---------------------------------------------------------------------------
inline constexpr std::size_t kPacketHeaderSize = 20;

namespace packet_offset {
inline constexpr std::size_t kMagic = 0;
inline constexpr std::size_t kVersion = 2;
inline constexpr std::size_t kChannel = 3;
inline constexpr std::size_t kSession = 4;
inline constexpr std::size_t kSequence = 8;
inline constexpr std::size_t kMessageCount = 16;
inline constexpr std::size_t kPayloadLength = 18;
}  // namespace packet_offset

// ---------------------------------------------------------------------------
// Message header: 4 bytes, big-endian.
//   0  u16 length  (total message length, including these 4 bytes)
//   2  u8  type
//   3  u8  flags   (reserved; must be ignored by readers, never validated)
// ---------------------------------------------------------------------------
inline constexpr std::size_t kMessageHeaderSize = 4;

// Upper bound on messages in one packet, derived from the smallest possible message
// (a bare header) fitting in the largest payload. It exists so that a corrupt count or
// a pathological payload cannot make a validation walk run longer than the datagram
// itself justifies.
inline constexpr std::uint32_t kMaxMessagesPerPacket =
    static_cast<std::uint32_t>(kMaxDatagramSize / kMessageHeaderSize);


namespace message_offset {
inline constexpr std::size_t kLength = 0;
inline constexpr std::size_t kType = 2;
inline constexpr std::size_t kFlags = 3;
}  // namespace message_offset

// Fixed underlying type because the value is on the wire. Character codes are
// used so that a hex dump is human-readable during debugging — a real
// operational convenience when a feed goes wrong at 09:00.
enum class MessageType : std::uint8_t {
    InstrumentDefinition = 'D',
    AddOrder = 'A',
    AddOrderWithParticipant = 'P',
    ExecuteOrder = 'E',
    ExecuteOrderWithPrice = 'X',
    CancelOrder = 'C',   // partial cancel: reduce resting quantity
    DeleteOrder = 'F',   // full removal
    ReplaceOrder = 'R',
    Trade = 'T',         // off-book / non-displayable print; does not touch book
    SystemStatus = 'S',
    SnapshotComplete = 'Z',
};

[[nodiscard]] constexpr const char* to_string(MessageType t) noexcept {
    switch (t) {
        case MessageType::InstrumentDefinition: return "InstrumentDefinition";
        case MessageType::AddOrder: return "AddOrder";
        case MessageType::AddOrderWithParticipant: return "AddOrderWithParticipant";
        case MessageType::ExecuteOrder: return "ExecuteOrder";
        case MessageType::ExecuteOrderWithPrice: return "ExecuteOrderWithPrice";
        case MessageType::CancelOrder: return "CancelOrder";
        case MessageType::DeleteOrder: return "DeleteOrder";
        case MessageType::ReplaceOrder: return "ReplaceOrder";
        case MessageType::Trade: return "Trade";
        case MessageType::SystemStatus: return "SystemStatus";
        case MessageType::SnapshotComplete: return "SnapshotComplete";
    }
    return "Unknown";
}

// Exact total message sizes (header + body) for every known type.
namespace message_size {
inline constexpr std::uint16_t kInstrumentDefinition = 32;
inline constexpr std::uint16_t kAddOrder = 40;
inline constexpr std::uint16_t kAddOrderWithParticipant = 44;
inline constexpr std::uint16_t kExecuteOrder = 24;
inline constexpr std::uint16_t kExecuteOrderWithPrice = 36;
inline constexpr std::uint16_t kCancelOrder = 24;
inline constexpr std::uint16_t kDeleteOrder = 20;
inline constexpr std::uint16_t kReplaceOrder = 40;
inline constexpr std::uint16_t kTrade = 32;
inline constexpr std::uint16_t kSystemStatus = 17;
inline constexpr std::uint16_t kSnapshotComplete = 28;
}  // namespace message_size

enum class TradingState : std::uint8_t {
    PreOpen = 0,
    Open = 1,
    Halted = 2,
    Closed = 3,
};

inline constexpr std::size_t kSymbolLength = 8;
inline constexpr std::size_t kParticipantLength = 4;

// Decoded, owning, trivially copyable representation of one feed message.
// Fields not relevant to a given type are left at their default value; the
// `type` discriminant tells the applier which fields are meaningful.
struct FeedMessage {
    MessageType type{};
    Side side{};
    TradingState state{};
    bool has_execution_price{false};
    bool has_participant{false};

    Timestamp exchange_timestamp{0};
    InstrumentId instrument{kInvalidInstrumentId};

    OrderId order_id{kInvalidOrderId};
    OrderId new_order_id{kInvalidOrderId};

    Price price{0};
    Quantity quantity{0};
    Quantity executed_quantity{0};
    Quantity cancelled_quantity{0};

    // Instrument definition payload.
    std::array<char, kSymbolLength> symbol{};
    std::uint32_t price_scale{0};  // ticks per whole unit, e.g. 10000
    std::uint32_t lot_size{0};

    std::array<char, kParticipantLength> participant{};

    // SnapshotComplete payload: the last incremental packet sequence number that
    // is already reflected in this snapshot. Stitching point for recovery.
    SeqNum snapshot_last_sequence{0};
};

// Header fields after validation. Small and trivially copyable, so it is
// returned by value / filled through an out-parameter, never heap-allocated.
struct PacketHeader {
    std::uint16_t magic{0};
    std::uint8_t version{0};
    ChannelId channel{0};
    SessionId session{0};
    SeqNum sequence{0};
    std::uint16_t message_count{0};
    std::uint16_t payload_length{0};
};

}  // namespace mdfeed::protocol
