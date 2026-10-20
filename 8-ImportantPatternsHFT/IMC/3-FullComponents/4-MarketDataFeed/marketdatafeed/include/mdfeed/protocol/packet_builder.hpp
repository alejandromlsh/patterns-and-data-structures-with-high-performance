// =============================================================================
// mdfeed/protocol/packet_builder.hpp
//
// PURPOSE
//   Builds MDF/1 datagrams for tests, the demo and the fake snapshot/replay
//   sources. It is the *encoder* counterpart of the decoder and exists so that
//   every test can be written in terms of real wire bytes instead of in terms of
//   pre-decoded structs.
//
// RESPONSIBILITY BOUNDARY
//   Encoding only. It has no knowledge of sequencing policy or of the book. It
//   also offers deliberate corruption hooks (`corrupt_*`) so the negative tests
//   can exercise the decoder's validation paths.
//
// OWNERSHIP
//   Owns a fixed-size internal buffer (no heap). `bytes()` hands out a view into
//   that buffer, valid until the next `reset()`/`add_*`. `to_vector()` returns an
//   owning copy for tests that need to keep several packets alive at once — that
//   is exactly the "snapshot copied across a boundary must own its data" rule.
//
// CONCURRENCY MODEL
//   Single-threaded test/demo helper. Not thread-safe and does not need to be.
//
// HOT-PATH STATUS
//   Cold. A market-data *consumer* never encodes feed packets in production, so
//   readability wins over speed here.
//
// ALLOCATION BEHAVIOUR
//   None during building. `to_vector()` allocates, by explicit request.
//
// KEY INVARIANTS
//   * Every `add_*` returns false if the message would exceed kMaxDatagramSize;
//     the buffer is then left unchanged.
//   * `finalize()` must be called before `bytes()`; it patches message_count and
//     payload_length into the header.
//
// DESIGN ALTERNATIVES
//   * Generating packets from a text fixture file: better for very large replay
//     corpora, worse for readable unit tests. The demo builds a scenario in code
//     for exactly this reason.
// =============================================================================
#pragma once

#include <array>
#include <cstddef>
#include <span>
#include <vector>

#include "mdfeed/protocol/wire_format.hpp"

namespace mdfeed::protocol {

class PacketBuilder {
public:
    PacketBuilder(ChannelId channel, SessionId session) noexcept
        : channel_(channel), session_(session) {}

    // Starts a new packet whose first covered sequence number is `sequence`.
    void reset(SeqNum sequence) noexcept;

    [[nodiscard]] bool add_instrument_definition(Timestamp ts, InstrumentId instrument,
                                                 const char* symbol, std::uint32_t price_scale,
                                                 std::uint32_t lot_size) noexcept;

    [[nodiscard]] bool add_order(Timestamp ts, OrderId id, InstrumentId instrument, Side side,
                                 Price price, Quantity quantity) noexcept;

    [[nodiscard]] bool add_order_with_participant(Timestamp ts, OrderId id,
                                                  InstrumentId instrument, Side side, Price price,
                                                  Quantity quantity,
                                                  const char* participant) noexcept;

    [[nodiscard]] bool add_execute(Timestamp ts, OrderId id, Quantity executed) noexcept;

    [[nodiscard]] bool add_execute_with_price(Timestamp ts, OrderId id, Quantity executed,
                                              Price price) noexcept;

    [[nodiscard]] bool add_cancel(Timestamp ts, OrderId id, Quantity cancelled) noexcept;

    [[nodiscard]] bool add_delete(Timestamp ts, OrderId id) noexcept;

    [[nodiscard]] bool add_replace(Timestamp ts, OrderId old_id, OrderId new_id, Price price,
                                   Quantity quantity) noexcept;

    [[nodiscard]] bool add_trade(Timestamp ts, InstrumentId instrument, Price price,
                                 Quantity quantity) noexcept;

    [[nodiscard]] bool add_system_status(Timestamp ts, InstrumentId instrument,
                                         TradingState state) noexcept;

    [[nodiscard]] bool add_snapshot_complete(Timestamp ts, InstrumentId instrument,
                                             SeqNum last_sequence) noexcept;

    // Appends an arbitrary message header + body. Used to inject unknown message
    // types (forward-compatibility test) and malformed lengths.
    [[nodiscard]] bool add_raw_message(std::uint8_t type, std::uint16_t declared_length,
                                       std::span<const std::byte> body) noexcept;

    // Patches message_count and payload_length. Idempotent.
    void finalize() noexcept;

    // ---- corruption hooks, for negative tests only -------------------------
    void corrupt_magic() noexcept;
    void corrupt_version() noexcept;
    void corrupt_message_count(std::int32_t delta) noexcept;
    void corrupt_payload_length(std::int32_t delta) noexcept;
    void truncate(std::size_t new_size) noexcept;

    [[nodiscard]] std::span<const std::byte> bytes() const noexcept {
        return std::span<const std::byte>(buffer_.data(), size_);
    }

    [[nodiscard]] std::vector<std::byte> to_vector() const {
        const auto view = bytes();
        return std::vector<std::byte>(view.begin(), view.end());
    }

    [[nodiscard]] std::uint16_t message_count() const noexcept { return message_count_; }

private:
    [[nodiscard]] bool begin_message(MessageType type, std::uint16_t total_length,
                                     std::size_t& body_offset) noexcept;

    std::array<std::byte, kMaxDatagramSize> buffer_{};
    std::size_t size_{kPacketHeaderSize};
    std::uint16_t message_count_{0};
    ChannelId channel_;
    SessionId session_;
    SeqNum sequence_{0};
};

}  // namespace mdfeed::protocol
