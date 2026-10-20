// =============================================================================
// mdfeed/src/protocol/packet_builder.cpp
//
// PURPOSE
//   Implementation of the cold-path MDF/1 encoder used by tests and the demo.
//   See include/mdfeed/protocol/packet_builder.hpp for the contract.
//
// KEY INVARIANTS
//   * Nothing is written unless the whole message fits.
//   * Field offsets mirror src/protocol/decoder.cpp exactly; the round-trip
//     tests are what keep the two in agreement.
// =============================================================================
#include "mdfeed/protocol/packet_builder.hpp"

#include <cstring>

#include "mdfeed/core/byte_order.hpp"

namespace mdfeed::protocol {
namespace {
constexpr std::size_t kB = kMessageHeaderSize;

void write_chars(std::span<std::byte> buf, std::size_t offset, const char* text,
                 std::size_t width) noexcept {
    const std::size_t n = text != nullptr ? std::strlen(text) : 0;
    for (std::size_t i = 0; i < width; ++i) {
        buf[offset + i] = static_cast<std::byte>(i < n ? text[i] : ' ');
    }
}
}  // namespace

void PacketBuilder::reset(SeqNum sequence) noexcept {
    buffer_.fill(std::byte{0});
    size_ = kPacketHeaderSize;
    message_count_ = 0;
    sequence_ = sequence;

    const std::span<std::byte> b(buffer_);
    (void)byte_order::store_be16(b, packet_offset::kMagic, kMagic);
    (void)byte_order::store_u8(b, packet_offset::kVersion, kVersion);
    (void)byte_order::store_u8(b, packet_offset::kChannel, channel_);
    (void)byte_order::store_be32(b, packet_offset::kSession, session_);
    (void)byte_order::store_be64(b, packet_offset::kSequence, sequence_);
}

bool PacketBuilder::begin_message(MessageType type, std::uint16_t total_length,
                                  std::size_t& body_offset) noexcept {
    if (size_ + total_length > buffer_.size()) {
        return false;
    }
    const std::span<std::byte> b(buffer_);
    (void)byte_order::store_be16(b, size_ + message_offset::kLength, total_length);
    (void)byte_order::store_u8(b, size_ + message_offset::kType,
                               static_cast<std::uint8_t>(type));
    (void)byte_order::store_u8(b, size_ + message_offset::kFlags, 0);
    body_offset = size_;
    size_ += total_length;
    ++message_count_;
    return true;
}

bool PacketBuilder::add_instrument_definition(Timestamp ts, InstrumentId instrument,
                                              const char* symbol, std::uint32_t price_scale,
                                              std::uint32_t lot_size) noexcept {
    std::size_t o = 0;
    if (!begin_message(MessageType::InstrumentDefinition,
                       message_size::kInstrumentDefinition, o)) {
        return false;
    }
    const std::span<std::byte> b(buffer_);
    (void)byte_order::store_be_i64(b, o + kB + 0, ts);
    (void)byte_order::store_be32(b, o + kB + 8, instrument);
    write_chars(b, o + kB + 12, symbol, kSymbolLength);
    (void)byte_order::store_be32(b, o + kB + 20, price_scale);
    (void)byte_order::store_be32(b, o + kB + 24, lot_size);
    return true;
}

bool PacketBuilder::add_order(Timestamp ts, OrderId id, InstrumentId instrument, Side side,
                              Price price, Quantity quantity) noexcept {
    std::size_t o = 0;
    if (!begin_message(MessageType::AddOrder, message_size::kAddOrder, o)) {
        return false;
    }
    const std::span<std::byte> b(buffer_);
    (void)byte_order::store_be_i64(b, o + kB + 0, ts);
    (void)byte_order::store_be64(b, o + kB + 8, id);
    (void)byte_order::store_be32(b, o + kB + 16, instrument);
    (void)byte_order::store_u8(b, o + kB + 20, static_cast<std::uint8_t>(side));
    (void)byte_order::store_be_i64(b, o + kB + 24, price);
    (void)byte_order::store_be32(b, o + kB + 32, static_cast<std::uint32_t>(quantity));
    return true;
}

bool PacketBuilder::add_order_with_participant(Timestamp ts, OrderId id, InstrumentId instrument,
                                               Side side, Price price, Quantity quantity,
                                               const char* participant) noexcept {
    std::size_t o = 0;
    if (!begin_message(MessageType::AddOrderWithParticipant,
                       message_size::kAddOrderWithParticipant, o)) {
        return false;
    }
    const std::span<std::byte> b(buffer_);
    (void)byte_order::store_be_i64(b, o + kB + 0, ts);
    (void)byte_order::store_be64(b, o + kB + 8, id);
    (void)byte_order::store_be32(b, o + kB + 16, instrument);
    (void)byte_order::store_u8(b, o + kB + 20, static_cast<std::uint8_t>(side));
    (void)byte_order::store_be_i64(b, o + kB + 24, price);
    (void)byte_order::store_be32(b, o + kB + 32, static_cast<std::uint32_t>(quantity));
    write_chars(b, o + kB + 36, participant, kParticipantLength);
    return true;
}

bool PacketBuilder::add_execute(Timestamp ts, OrderId id, Quantity executed) noexcept {
    std::size_t o = 0;
    if (!begin_message(MessageType::ExecuteOrder, message_size::kExecuteOrder, o)) {
        return false;
    }
    const std::span<std::byte> b(buffer_);
    (void)byte_order::store_be_i64(b, o + kB + 0, ts);
    (void)byte_order::store_be64(b, o + kB + 8, id);
    (void)byte_order::store_be32(b, o + kB + 16, static_cast<std::uint32_t>(executed));
    return true;
}

bool PacketBuilder::add_execute_with_price(Timestamp ts, OrderId id, Quantity executed,
                                           Price price) noexcept {
    std::size_t o = 0;
    if (!begin_message(MessageType::ExecuteOrderWithPrice,
                       message_size::kExecuteOrderWithPrice, o)) {
        return false;
    }
    const std::span<std::byte> b(buffer_);
    (void)byte_order::store_be_i64(b, o + kB + 0, ts);
    (void)byte_order::store_be64(b, o + kB + 8, id);
    (void)byte_order::store_be32(b, o + kB + 16, static_cast<std::uint32_t>(executed));
    (void)byte_order::store_be_i64(b, o + kB + 24, price);
    return true;
}

bool PacketBuilder::add_cancel(Timestamp ts, OrderId id, Quantity cancelled) noexcept {
    std::size_t o = 0;
    if (!begin_message(MessageType::CancelOrder, message_size::kCancelOrder, o)) {
        return false;
    }
    const std::span<std::byte> b(buffer_);
    (void)byte_order::store_be_i64(b, o + kB + 0, ts);
    (void)byte_order::store_be64(b, o + kB + 8, id);
    (void)byte_order::store_be32(b, o + kB + 16, static_cast<std::uint32_t>(cancelled));
    return true;
}

bool PacketBuilder::add_delete(Timestamp ts, OrderId id) noexcept {
    std::size_t o = 0;
    if (!begin_message(MessageType::DeleteOrder, message_size::kDeleteOrder, o)) {
        return false;
    }
    const std::span<std::byte> b(buffer_);
    (void)byte_order::store_be_i64(b, o + kB + 0, ts);
    (void)byte_order::store_be64(b, o + kB + 8, id);
    return true;
}

bool PacketBuilder::add_replace(Timestamp ts, OrderId old_id, OrderId new_id, Price price,
                                Quantity quantity) noexcept {
    std::size_t o = 0;
    if (!begin_message(MessageType::ReplaceOrder, message_size::kReplaceOrder, o)) {
        return false;
    }
    const std::span<std::byte> b(buffer_);
    (void)byte_order::store_be_i64(b, o + kB + 0, ts);
    (void)byte_order::store_be64(b, o + kB + 8, old_id);
    (void)byte_order::store_be64(b, o + kB + 16, new_id);
    (void)byte_order::store_be_i64(b, o + kB + 24, price);
    (void)byte_order::store_be32(b, o + kB + 32, static_cast<std::uint32_t>(quantity));
    return true;
}

bool PacketBuilder::add_trade(Timestamp ts, InstrumentId instrument, Price price,
                              Quantity quantity) noexcept {
    std::size_t o = 0;
    if (!begin_message(MessageType::Trade, message_size::kTrade, o)) {
        return false;
    }
    const std::span<std::byte> b(buffer_);
    (void)byte_order::store_be_i64(b, o + kB + 0, ts);
    (void)byte_order::store_be32(b, o + kB + 8, instrument);
    (void)byte_order::store_be_i64(b, o + kB + 16, price);
    (void)byte_order::store_be32(b, o + kB + 24, static_cast<std::uint32_t>(quantity));
    return true;
}

bool PacketBuilder::add_system_status(Timestamp ts, InstrumentId instrument,
                                      TradingState state) noexcept {
    std::size_t o = 0;
    if (!begin_message(MessageType::SystemStatus, message_size::kSystemStatus, o)) {
        return false;
    }
    const std::span<std::byte> b(buffer_);
    (void)byte_order::store_be_i64(b, o + kB + 0, ts);
    (void)byte_order::store_be32(b, o + kB + 8, instrument);
    (void)byte_order::store_u8(b, o + kB + 12, static_cast<std::uint8_t>(state));
    return true;
}

bool PacketBuilder::add_snapshot_complete(Timestamp ts, InstrumentId instrument,
                                          SeqNum last_sequence) noexcept {
    std::size_t o = 0;
    if (!begin_message(MessageType::SnapshotComplete, message_size::kSnapshotComplete, o)) {
        return false;
    }
    const std::span<std::byte> b(buffer_);
    (void)byte_order::store_be_i64(b, o + kB + 0, ts);
    (void)byte_order::store_be32(b, o + kB + 8, instrument);
    (void)byte_order::store_be64(b, o + kB + 16, last_sequence);
    return true;
}

bool PacketBuilder::add_raw_message(std::uint8_t type, std::uint16_t declared_length,
                                    std::span<const std::byte> body) noexcept {
    const std::size_t actual = kMessageHeaderSize + body.size();
    if (size_ + actual > buffer_.size()) {
        return false;
    }
    const std::span<std::byte> b(buffer_);
    (void)byte_order::store_be16(b, size_ + message_offset::kLength, declared_length);
    (void)byte_order::store_u8(b, size_ + message_offset::kType, type);
    (void)byte_order::store_u8(b, size_ + message_offset::kFlags, 0);
    for (std::size_t i = 0; i < body.size(); ++i) {
        buffer_[size_ + kMessageHeaderSize + i] = body[i];
    }
    size_ += actual;
    ++message_count_;
    return true;
}

void PacketBuilder::finalize() noexcept {
    const std::span<std::byte> b(buffer_);
    (void)byte_order::store_be16(b, packet_offset::kMessageCount, message_count_);
    (void)byte_order::store_be16(
        b, packet_offset::kPayloadLength,
        static_cast<std::uint16_t>(size_ - kPacketHeaderSize));
}

void PacketBuilder::corrupt_magic() noexcept {
    (void)byte_order::store_be16(std::span<std::byte>(buffer_), packet_offset::kMagic, 0xDEAD);
}

void PacketBuilder::corrupt_version() noexcept {
    (void)byte_order::store_u8(std::span<std::byte>(buffer_), packet_offset::kVersion, 99);
}

void PacketBuilder::corrupt_message_count(std::int32_t delta) noexcept {
    const auto patched = static_cast<std::uint16_t>(static_cast<std::int32_t>(message_count_) + delta);
    (void)byte_order::store_be16(std::span<std::byte>(buffer_), packet_offset::kMessageCount,
                                 patched);
}

void PacketBuilder::corrupt_payload_length(std::int32_t delta) noexcept {
    const auto current = static_cast<std::int32_t>(size_ - kPacketHeaderSize);
    (void)byte_order::store_be16(std::span<std::byte>(buffer_), packet_offset::kPayloadLength,
                                 static_cast<std::uint16_t>(current + delta));
}

void PacketBuilder::truncate(std::size_t new_size) noexcept {
    if (new_size < size_) {
        size_ = new_size;
    }
}

}  // namespace mdfeed::protocol
