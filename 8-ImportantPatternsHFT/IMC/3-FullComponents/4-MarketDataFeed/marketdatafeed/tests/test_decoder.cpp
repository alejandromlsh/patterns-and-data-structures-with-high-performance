// =============================================================================
// tests/test_decoder.cpp
//
// PURPOSE
//   Prove that the wire decoder is safe on hostile input and correct on valid input.
//   Every negative case here corresponds to a real production incident class:
//   a truncated datagram, a lying length field, a message type shipped by the venue
//   after our release, a packet whose declared message count does not match its body.
//
// WHY THESE TESTS EXIST
//   A market-data decoder reads bytes from the network. If it trusts those bytes it
//   is a remote-code-execution surface, not a parser. The rule the tests enforce:
//   *validate, then read* — never read, then hope.
// =============================================================================
#include <array>
#include <cstddef>
#include <string_view>
#include <vector>

#include "mdfeed/protocol/decoder.hpp"
#include "mdfeed/protocol/packet_builder.hpp"
#include "test_framework.hpp"

namespace {

constexpr mdfeed::ChannelId kChannel = 3;
constexpr mdfeed::SessionId kSession = 77;
constexpr mdfeed::InstrumentId kInstrument = 42;

mdfeed::protocol::PacketBuilder make_builder() {
    return mdfeed::protocol::PacketBuilder(kChannel, kSession);
}

}  // namespace

MDFEED_TEST(valid_packet_header_is_decoded) {
    auto builder = make_builder();
    builder.reset(1000);
    CHECK(builder.add_order(11, 1, kInstrument, mdfeed::Side::Buy, 500, 10));
    CHECK(builder.add_order(12, 2, kInstrument, mdfeed::Side::Sell, 600, 20));
    builder.finalize();

    mdfeed::protocol::PacketView view{};
    CHECK_EQ(mdfeed::protocol::decode_packet(builder.bytes(), view), mdfeed::Status::Ok);
    CHECK_EQ(view.header.channel, kChannel);
    CHECK_EQ(view.header.session, kSession);
    CHECK_EQ(view.header.sequence, mdfeed::SeqNum{1000});
    CHECK_EQ(view.header.message_count, std::uint16_t{2});
    CHECK_EQ(view.payload.size(), std::size_t{view.header.payload_length});
}

MDFEED_TEST(all_message_types_round_trip) {
    auto builder = make_builder();
    builder.reset(1);
    CHECK(builder.add_instrument_definition(5, kInstrument, "ABCD", 100, 10));
    CHECK(builder.add_order(6, 100, kInstrument, mdfeed::Side::Buy, -250, 7));
    CHECK(builder.add_order_with_participant(7, 101, kInstrument, mdfeed::Side::Sell, 250, 8, "MMK"));
    CHECK(builder.add_execute(8, 100, 3));
    CHECK(builder.add_execute_with_price(9, 100, 2, 251));
    CHECK(builder.add_cancel(10, 101, 4));
    CHECK(builder.add_delete(11, 101));
    CHECK(builder.add_replace(12, 100, 102, 260, 9));
    CHECK(builder.add_trade(13, kInstrument, 255, 5));
    CHECK(builder.add_system_status(14, kInstrument, mdfeed::protocol::TradingState::Halted));
    CHECK(builder.add_snapshot_complete(15, kInstrument, 999));
    builder.finalize();

    mdfeed::protocol::PacketView view{};
    REQUIRE(mdfeed::protocol::decode_packet(builder.bytes(), view) == mdfeed::Status::Ok);

    mdfeed::protocol::MessageCursor cursor(view.payload, view.header.message_count);
    std::vector<mdfeed::protocol::FeedMessage> messages;
    mdfeed::protocol::FeedMessage msg{};
    while (cursor.has_next()) {
        REQUIRE(cursor.next(msg) == mdfeed::Status::Ok);
        messages.push_back(msg);
    }
    CHECK_EQ(cursor.finish(), mdfeed::Status::Ok);
    REQUIRE(messages.size() == 11);

    using MT = mdfeed::protocol::MessageType;
    CHECK_EQ(messages[0].type, MT::InstrumentDefinition);
    CHECK_EQ(messages[0].instrument, kInstrument);
    CHECK_EQ(messages[0].price_scale, std::uint32_t{100});
    CHECK_EQ(messages[0].lot_size, std::uint32_t{10});
    CHECK(std::string_view(messages[0].symbol.data(), 4) == "ABCD");

    CHECK_EQ(messages[1].type, MT::AddOrder);
    CHECK_EQ(messages[1].order_id, mdfeed::OrderId{100});
    CHECK_EQ(messages[1].side, mdfeed::Side::Buy);
    CHECK_EQ(messages[1].price, mdfeed::Price{-250});  // negative prices are legal
    CHECK_EQ(messages[1].quantity, mdfeed::Quantity{7});

    CHECK_EQ(messages[2].type, MT::AddOrderWithParticipant);
    CHECK(messages[2].has_participant);
    CHECK(std::string_view(messages[2].participant.data(), 3) == "MMK");

    CHECK_EQ(messages[3].type, MT::ExecuteOrder);
    CHECK_EQ(messages[3].executed_quantity, mdfeed::Quantity{3});
    CHECK(!messages[3].has_execution_price);

    CHECK_EQ(messages[4].type, MT::ExecuteOrderWithPrice);
    CHECK(messages[4].has_execution_price);
    CHECK_EQ(messages[4].price, mdfeed::Price{251});

    CHECK_EQ(messages[5].type, MT::CancelOrder);
    CHECK_EQ(messages[5].cancelled_quantity, mdfeed::Quantity{4});

    CHECK_EQ(messages[6].type, MT::DeleteOrder);
    CHECK_EQ(messages[6].order_id, mdfeed::OrderId{101});

    CHECK_EQ(messages[7].type, MT::ReplaceOrder);
    CHECK_EQ(messages[7].order_id, mdfeed::OrderId{100});
    CHECK_EQ(messages[7].new_order_id, mdfeed::OrderId{102});

    CHECK_EQ(messages[8].type, MT::Trade);
    CHECK_EQ(messages[9].type, MT::SystemStatus);
    CHECK_EQ(messages[9].state, mdfeed::protocol::TradingState::Halted);
    CHECK_EQ(messages[10].type, MT::SnapshotComplete);
    CHECK_EQ(messages[10].snapshot_last_sequence, mdfeed::SeqNum{999});
}

MDFEED_TEST(empty_and_short_datagrams_are_rejected) {
    mdfeed::protocol::PacketView view{};
    const std::array<std::byte, 0> empty{};
    CHECK_EQ(mdfeed::protocol::decode_packet(std::span<const std::byte>(empty), view),
             mdfeed::Status::TruncatedPacketHeader);

    std::array<std::byte, mdfeed::protocol::kPacketHeaderSize - 1> almost{};
    CHECK_EQ(mdfeed::protocol::decode_packet(std::span<const std::byte>(almost), view),
             mdfeed::Status::TruncatedPacketHeader);
}

MDFEED_TEST(bad_magic_and_version_are_rejected) {
    auto builder = make_builder();
    builder.reset(1);
    CHECK(builder.add_delete(1, 5));
    builder.finalize();
    builder.corrupt_magic();

    mdfeed::protocol::PacketView view{};
    CHECK_EQ(mdfeed::protocol::decode_packet(builder.bytes(), view), mdfeed::Status::BadMagic);

    auto builder2 = make_builder();
    builder2.reset(1);
    CHECK(builder2.add_delete(1, 5));
    builder2.finalize();
    builder2.corrupt_version();
    CHECK_EQ(mdfeed::protocol::decode_packet(builder2.bytes(), view),
             mdfeed::Status::UnsupportedVersion);
}

MDFEED_TEST(payload_length_mismatch_is_rejected) {
    // A header that claims more payload than the datagram carries is the classic
    // buffer-overread trigger. It must be caught before the payload span is created.
    auto builder = make_builder();
    builder.reset(1);
    CHECK(builder.add_order(1, 7, kInstrument, mdfeed::Side::Buy, 100, 1));
    builder.finalize();
    builder.corrupt_payload_length(+8);

    mdfeed::protocol::PacketView view{};
    CHECK_EQ(mdfeed::protocol::decode_packet(builder.bytes(), view),
             mdfeed::Status::PayloadLengthMismatch);
}

MDFEED_TEST(truncated_message_body_is_rejected) {
    auto builder = make_builder();
    builder.reset(1);
    CHECK(builder.add_order(1, 7, kInstrument, mdfeed::Side::Buy, 100, 1));
    builder.finalize();
    // Cut the datagram in the middle of the message body and fix up the header so the
    // failure has to be caught by message framing, not by the header check.
    const std::size_t full = builder.bytes().size();
    builder.truncate(full - 6);
    builder.corrupt_payload_length(0);  // re-derive payload_length from the new size

    mdfeed::protocol::PacketView view{};
    REQUIRE(mdfeed::protocol::decode_packet(builder.bytes(), view) == mdfeed::Status::Ok);
    mdfeed::protocol::MessageCursor cursor(view.payload, view.header.message_count);
    mdfeed::protocol::FeedMessage msg{};
    const mdfeed::Status s = cursor.next(msg);
    CHECK(s == mdfeed::Status::TruncatedMessageBody || s == mdfeed::Status::BadMessageLength);
    CHECK(!cursor.valid());  // framing is broken: the rest of the packet is unusable
}

MDFEED_TEST(message_count_mismatch_is_reported_by_finish) {
    auto builder = make_builder();
    builder.reset(1);
    CHECK(builder.add_delete(1, 5));
    CHECK(builder.add_delete(2, 6));
    builder.finalize();
    builder.corrupt_message_count(+1);  // claims three, carries two

    mdfeed::protocol::PacketView view{};
    REQUIRE(mdfeed::protocol::decode_packet(builder.bytes(), view) == mdfeed::Status::Ok);
    mdfeed::protocol::MessageCursor cursor(view.payload, view.header.message_count);
    mdfeed::protocol::FeedMessage msg{};
    while (cursor.has_next()) {
        CHECK_EQ(cursor.next(msg), mdfeed::Status::Ok);
    }
    CHECK_EQ(cursor.decoded_count(), std::uint16_t{2});
    CHECK_EQ(cursor.finish(), mdfeed::Status::MessageCountMismatch);
}

MDFEED_TEST(unknown_message_type_is_skipped_not_fatal) {
    // Forward compatibility: a venue adding a message type must not stop the feed.
    // The declared length is what makes skipping possible — this is exactly why the
    // length lives in the message header rather than being implied by the type.
    auto builder = make_builder();
    builder.reset(1);
    CHECK(builder.add_order(1, 7, kInstrument, mdfeed::Side::Buy, 100, 5));
    const std::array<std::byte, 12> filler{};
    CHECK(builder.add_raw_message(static_cast<std::uint8_t>('Q'),
                                  static_cast<std::uint16_t>(mdfeed::protocol::kMessageHeaderSize +
                                                             filler.size()),
                                  std::span<const std::byte>(filler)));
    CHECK(builder.add_delete(2, 7));
    builder.finalize();

    mdfeed::protocol::PacketView view{};
    REQUIRE(mdfeed::protocol::decode_packet(builder.bytes(), view) == mdfeed::Status::Ok);
    mdfeed::protocol::MessageCursor cursor(view.payload, view.header.message_count);
    mdfeed::protocol::FeedMessage msg{};

    CHECK_EQ(cursor.next(msg), mdfeed::Status::Ok);
    CHECK_EQ(msg.type, mdfeed::protocol::MessageType::AddOrder);
    CHECK_EQ(cursor.next(msg), mdfeed::Status::UnknownMessageType);
    CHECK(cursor.valid());  // still usable: we knew how far to jump
    CHECK_EQ(cursor.next(msg), mdfeed::Status::Ok);
    CHECK_EQ(msg.type, mdfeed::protocol::MessageType::DeleteOrder);
    CHECK_EQ(cursor.finish(), mdfeed::Status::Ok);
}

MDFEED_TEST(zero_and_absurd_message_lengths_are_rejected) {
    // A declared length of zero would make the cursor loop forever; a length larger
    // than the payload would read past the end. Both are refused.
    auto builder = make_builder();
    builder.reset(1);
    const std::array<std::byte, 8> body{};
    CHECK(builder.add_raw_message(static_cast<std::uint8_t>('A'), 0,
                                  std::span<const std::byte>(body)));
    builder.finalize();

    mdfeed::protocol::PacketView view{};
    REQUIRE(mdfeed::protocol::decode_packet(builder.bytes(), view) == mdfeed::Status::Ok);
    mdfeed::protocol::MessageCursor cursor(view.payload, view.header.message_count);
    mdfeed::protocol::FeedMessage msg{};
    CHECK_EQ(cursor.next(msg), mdfeed::Status::BadMessageLength);
    CHECK(!cursor.valid());

    auto builder2 = make_builder();
    builder2.reset(1);
    CHECK(builder2.add_raw_message(static_cast<std::uint8_t>('A'), 4096,
                                   std::span<const std::byte>(body)));
    builder2.finalize();
    REQUIRE(mdfeed::protocol::decode_packet(builder2.bytes(), view) == mdfeed::Status::Ok);
    mdfeed::protocol::MessageCursor cursor2(view.payload, view.header.message_count);
    const mdfeed::Status s = cursor2.next(msg);
    CHECK(s == mdfeed::Status::TruncatedMessageBody || s == mdfeed::Status::BadMessageLength);
}

MDFEED_TEST(declared_length_shorter_than_type_requires_is_rejected) {
    // The length says "8 bytes", the AddOrder layout needs 40. Trusting the type and
    // ignoring the length would read 32 bytes of somebody else's memory.
    auto builder = make_builder();
    builder.reset(1);
    const std::array<std::byte, 4> body{};
    CHECK(builder.add_raw_message(static_cast<std::uint8_t>(mdfeed::protocol::MessageType::AddOrder),
                                  8, std::span<const std::byte>(body)));
    builder.finalize();

    mdfeed::protocol::PacketView view{};
    REQUIRE(mdfeed::protocol::decode_packet(builder.bytes(), view) == mdfeed::Status::Ok);
    mdfeed::protocol::MessageCursor cursor(view.payload, view.header.message_count);
    mdfeed::protocol::FeedMessage msg{};
    const mdfeed::Status s = cursor.next(msg);
    CHECK(s != mdfeed::Status::Ok);
}

MDFEED_TEST(decode_message_standalone_matches_cursor) {
    // decode_message() is used by the TCP framer, where there is no packet header.
    // The two paths must agree, otherwise recovery and live would build different books.
    auto builder = make_builder();
    builder.reset(1);
    CHECK(builder.add_order(99, 555, kInstrument, mdfeed::Side::Sell, 12'345, 67));
    builder.finalize();

    mdfeed::protocol::PacketView view{};
    REQUIRE(mdfeed::protocol::decode_packet(builder.bytes(), view) == mdfeed::Status::Ok);
    mdfeed::protocol::FeedMessage direct{};
    CHECK_EQ(mdfeed::protocol::decode_message(view.payload, direct), mdfeed::Status::Ok);
    CHECK_EQ(direct.order_id, mdfeed::OrderId{555});
    CHECK_EQ(direct.price, mdfeed::Price{12'345});
    CHECK_EQ(direct.quantity, mdfeed::Quantity{67});
    CHECK_EQ(direct.side, mdfeed::Side::Sell);
}

MDFEED_TEST_MAIN("decoder")
