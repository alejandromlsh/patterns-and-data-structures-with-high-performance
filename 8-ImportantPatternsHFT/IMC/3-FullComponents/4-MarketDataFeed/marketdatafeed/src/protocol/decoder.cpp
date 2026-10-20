// =============================================================================
// mdfeed/src/protocol/decoder.cpp
//
// PURPOSE
//   Implementation of the bounded MDF/1 packet and message decoder.
//
// RESPONSIBILITY BOUNDARY / OWNERSHIP / CONCURRENCY / HOT-PATH / ALLOCATION
//   See include/mdfeed/protocol/decoder.hpp. Nothing here allocates, throws,
//   locks or touches global state.
//
// KEY INVARIANTS
//   * Every read goes through byte_order::load_* which is bounds-checked, so a
//     hostile or truncated datagram can only ever produce an error Status.
//   * Field offsets are written as `kBase + n` literals matching the tables in
//     wire_format.hpp; the exact-length check performed before body decoding
//     means a short read here is impossible, but the bounds checks are kept as
//     defence in depth (they are free after inlining).
// =============================================================================
#include "mdfeed/protocol/decoder.hpp"

#include "mdfeed/core/byte_order.hpp"

namespace mdfeed::protocol {
namespace {

// Body field offsets are expressed relative to the start of the message,
// i.e. they already include the 4-byte message header.
constexpr std::size_t kB = kMessageHeaderSize;

[[nodiscard]] bool is_known_type(std::uint8_t raw, MessageType& out) noexcept {
    switch (static_cast<MessageType>(raw)) {
        case MessageType::InstrumentDefinition:
        case MessageType::AddOrder:
        case MessageType::AddOrderWithParticipant:
        case MessageType::ExecuteOrder:
        case MessageType::ExecuteOrderWithPrice:
        case MessageType::CancelOrder:
        case MessageType::DeleteOrder:
        case MessageType::ReplaceOrder:
        case MessageType::Trade:
        case MessageType::SystemStatus:
        case MessageType::SnapshotComplete:
            out = static_cast<MessageType>(raw);
            return true;
    }
    return false;
}

[[nodiscard]] std::uint16_t expected_size(MessageType t) noexcept {
    switch (t) {
        case MessageType::InstrumentDefinition: return message_size::kInstrumentDefinition;
        case MessageType::AddOrder: return message_size::kAddOrder;
        case MessageType::AddOrderWithParticipant: return message_size::kAddOrderWithParticipant;
        case MessageType::ExecuteOrder: return message_size::kExecuteOrder;
        case MessageType::ExecuteOrderWithPrice: return message_size::kExecuteOrderWithPrice;
        case MessageType::CancelOrder: return message_size::kCancelOrder;
        case MessageType::DeleteOrder: return message_size::kDeleteOrder;
        case MessageType::ReplaceOrder: return message_size::kReplaceOrder;
        case MessageType::Trade: return message_size::kTrade;
        case MessageType::SystemStatus: return message_size::kSystemStatus;
        case MessageType::SnapshotComplete: return message_size::kSnapshotComplete;
    }
    return 0;
}

// Copies a fixed-width character field. Not a string: no allocation, no
// null-termination assumption. Space padding is the wire convention.
template <std::size_t N>
[[nodiscard]] bool load_chars(std::span<const std::byte> m, std::size_t offset,
                              std::array<char, N>& out) noexcept {
    if (offset + N > m.size()) {
        return false;
    }
    for (std::size_t i = 0; i < N; ++i) {
        out[i] = static_cast<char>(m[offset + i]);
    }
    return true;
}

[[nodiscard]] bool load_side(std::span<const std::byte> m, std::size_t offset,
                             Side& out) noexcept {
    std::uint8_t raw = 0;
    if (!byte_order::load_u8(m, offset, raw)) {
        return false;
    }
    if (raw != 0 && raw != 1) {
        return false;  // reject anything that is not a defined side
    }
    out = static_cast<Side>(raw);
    return true;
}

}  // namespace

Status decode_packet(std::span<const std::byte> datagram, PacketView& out) noexcept {
    if (datagram.size() > kMaxDatagramSize) {
        return Status::PacketTooLarge;
    }
    if (datagram.size() < kPacketHeaderSize) {
        return Status::TruncatedPacketHeader;
    }

    PacketHeader h{};
    // Each load is guarded; `ok` accumulates so the happy path is branch-light.
    bool ok_reads = byte_order::load_be16(datagram, packet_offset::kMagic, h.magic);
    ok_reads &= byte_order::load_u8(datagram, packet_offset::kVersion, h.version);
    ok_reads &= byte_order::load_u8(datagram, packet_offset::kChannel, h.channel);
    ok_reads &= byte_order::load_be32(datagram, packet_offset::kSession, h.session);
    ok_reads &= byte_order::load_be64(datagram, packet_offset::kSequence, h.sequence);
    ok_reads &= byte_order::load_be16(datagram, packet_offset::kMessageCount, h.message_count);
    ok_reads &= byte_order::load_be16(datagram, packet_offset::kPayloadLength, h.payload_length);
    if (!ok_reads) {
        return Status::TruncatedPacketHeader;
    }

    if (h.magic != kMagic) {
        return Status::BadMagic;
    }
    if (h.version != kVersion) {
        return Status::UnsupportedVersion;
    }
    // The declared payload length must match the bytes actually delivered.
    // UDP preserves datagram boundaries, so a mismatch means corruption, a
    // truncated capture, or a wrong-feed packet — never "wait for more data".
    if (datagram.size() != kPacketHeaderSize + static_cast<std::size_t>(h.payload_length)) {
        return Status::PayloadLengthMismatch;
    }

    out.header = h;
    out.payload = datagram.subspan(kPacketHeaderSize, h.payload_length);
    return Status::Ok;
}

Status decode_message(std::span<const std::byte> m, FeedMessage& out) noexcept {
    std::uint16_t length = 0;
    std::uint8_t raw_type = 0;
    if (!byte_order::load_be16(m, message_offset::kLength, length) ||
        !byte_order::load_u8(m, message_offset::kType, raw_type)) {
        return Status::TruncatedMessageHeader;
    }
    if (length < kMessageHeaderSize || length > m.size()) {
        return Status::BadMessageLength;
    }

    MessageType type{};
    if (!is_known_type(raw_type, type)) {
        return Status::UnknownMessageType;
    }
    if (length != expected_size(type)) {
        return Status::BadMessageLength;
    }

    const std::span<const std::byte> body = m.first(length);

    FeedMessage msg{};
    msg.type = type;
    bool r = true;
    std::uint64_t u64 = 0;
    std::uint32_t u32 = 0;

    switch (type) {
        case MessageType::InstrumentDefinition:
            r &= byte_order::load_be_i64(body, kB + 0, msg.exchange_timestamp);
            r &= byte_order::load_be32(body, kB + 8, msg.instrument);
            r &= load_chars(body, kB + 12, msg.symbol);
            r &= byte_order::load_be32(body, kB + 20, msg.price_scale);
            r &= byte_order::load_be32(body, kB + 24, msg.lot_size);
            break;

        case MessageType::AddOrder:
        case MessageType::AddOrderWithParticipant:
            r &= byte_order::load_be_i64(body, kB + 0, msg.exchange_timestamp);
            r &= byte_order::load_be64(body, kB + 8, msg.order_id);
            r &= byte_order::load_be32(body, kB + 16, msg.instrument);
            r &= load_side(body, kB + 20, msg.side);
            r &= byte_order::load_be_i64(body, kB + 24, msg.price);
            r &= byte_order::load_be32(body, kB + 32, u32);
            msg.quantity = u32;
            if (type == MessageType::AddOrderWithParticipant) {
                r &= load_chars(body, kB + 36, msg.participant);
                msg.has_participant = true;
            }
            break;

        case MessageType::ExecuteOrder:
            r &= byte_order::load_be_i64(body, kB + 0, msg.exchange_timestamp);
            r &= byte_order::load_be64(body, kB + 8, msg.order_id);
            r &= byte_order::load_be32(body, kB + 16, u32);
            msg.executed_quantity = u32;
            break;

        case MessageType::ExecuteOrderWithPrice:
            r &= byte_order::load_be_i64(body, kB + 0, msg.exchange_timestamp);
            r &= byte_order::load_be64(body, kB + 8, msg.order_id);
            r &= byte_order::load_be32(body, kB + 16, u32);
            msg.executed_quantity = u32;
            r &= byte_order::load_be_i64(body, kB + 24, msg.price);
            msg.has_execution_price = true;
            break;

        case MessageType::CancelOrder:
            r &= byte_order::load_be_i64(body, kB + 0, msg.exchange_timestamp);
            r &= byte_order::load_be64(body, kB + 8, msg.order_id);
            r &= byte_order::load_be32(body, kB + 16, u32);
            msg.cancelled_quantity = u32;
            break;

        case MessageType::DeleteOrder:
            r &= byte_order::load_be_i64(body, kB + 0, msg.exchange_timestamp);
            r &= byte_order::load_be64(body, kB + 8, msg.order_id);
            break;

        case MessageType::ReplaceOrder:
            r &= byte_order::load_be_i64(body, kB + 0, msg.exchange_timestamp);
            r &= byte_order::load_be64(body, kB + 8, msg.order_id);
            r &= byte_order::load_be64(body, kB + 16, msg.new_order_id);
            r &= byte_order::load_be_i64(body, kB + 24, msg.price);
            r &= byte_order::load_be32(body, kB + 32, u32);
            msg.quantity = u32;
            break;

        case MessageType::Trade:
            r &= byte_order::load_be_i64(body, kB + 0, msg.exchange_timestamp);
            r &= byte_order::load_be32(body, kB + 8, msg.instrument);
            r &= byte_order::load_be_i64(body, kB + 16, msg.price);
            r &= byte_order::load_be32(body, kB + 24, u32);
            msg.quantity = u32;
            break;

        case MessageType::SystemStatus: {
            r &= byte_order::load_be_i64(body, kB + 0, msg.exchange_timestamp);
            r &= byte_order::load_be32(body, kB + 8, msg.instrument);
            std::uint8_t state = 0;
            r &= byte_order::load_u8(body, kB + 12, state);
            if (state > static_cast<std::uint8_t>(TradingState::Closed)) {
                r = false;
            } else {
                msg.state = static_cast<TradingState>(state);
            }
            break;
        }

        case MessageType::SnapshotComplete:
            r &= byte_order::load_be_i64(body, kB + 0, msg.exchange_timestamp);
            r &= byte_order::load_be32(body, kB + 8, msg.instrument);
            r &= byte_order::load_be64(body, kB + 16, u64);
            msg.snapshot_last_sequence = u64;
            break;
    }

    if (!r) {
        return Status::TruncatedMessageBody;
    }
    // Assign only after full successful decode: an applier must never observe a
    // half-populated message.
    out = msg;
    return Status::Ok;
}

Status MessageCursor::next(FeedMessage& out) noexcept {
    if (!valid_) {
        return Status::BadMessageLength;
    }
    if (offset_ >= payload_.size()) {
        return Status::TruncatedMessageHeader;
    }

    const std::span<const std::byte> remaining = payload_.subspan(offset_);
    if (remaining.size() < kMessageHeaderSize) {
        valid_ = false;
        return Status::TruncatedMessageHeader;
    }

    std::uint16_t length = 0;
    if (!byte_order::load_be16(remaining, message_offset::kLength, length)) {
        valid_ = false;
        return Status::TruncatedMessageHeader;
    }
    if (length < kMessageHeaderSize || length > remaining.size()) {
        // Cannot trust any subsequent byte position: abandon the packet.
        valid_ = false;
        return Status::BadMessageLength;
    }

    const Status s = decode_message(remaining.first(length), out);
    if (s == Status::UnknownMessageType) {
        // Forward compatibility: skip by declared length and keep going.
        offset_ += length;
        ++decoded_count_;
        return s;
    }
    if (!ok(s)) {
        valid_ = false;
        return s;
    }

    offset_ += length;
    ++decoded_count_;
    return Status::Ok;
}

Status validate_payload(std::span<const std::byte> payload, std::uint16_t expected_count) noexcept {
    std::size_t offset = 0;
    std::uint32_t count = 0;
    while (offset < payload.size()) {
        const std::span<const std::byte> remaining = payload.subspan(offset);
        if (remaining.size() < kMessageHeaderSize) {
            return Status::TruncatedMessageHeader;
        }
        std::uint16_t length = 0;
        if (!byte_order::load_be16(remaining, message_offset::kLength, length)) {
            return Status::TruncatedMessageHeader;
        }
        // A length below the header size would never advance the offset: that is an
        // infinite loop in a naive parser and a denial of service in production.
        if (length < kMessageHeaderSize || length > remaining.size()) {
            return Status::BadMessageLength;
        }
        offset += length;
        ++count;
        if (count > kMaxMessagesPerPacket) {
            return Status::MessageCountMismatch;
        }
    }
    if (offset != payload.size()) {
        return Status::PayloadLengthMismatch;
    }
    if (count != expected_count) {
        return Status::MessageCountMismatch;
    }
    return Status::Ok;
}

Status MessageCursor::finish() const noexcept {
    if (!valid_) {
        return Status::BadMessageLength;
    }
    if (offset_ != payload_.size()) {
        return Status::PayloadLengthMismatch;
    }
    if (decoded_count_ != expected_count_) {
        return Status::MessageCountMismatch;
    }
    return Status::Ok;
}

}  // namespace mdfeed::protocol
