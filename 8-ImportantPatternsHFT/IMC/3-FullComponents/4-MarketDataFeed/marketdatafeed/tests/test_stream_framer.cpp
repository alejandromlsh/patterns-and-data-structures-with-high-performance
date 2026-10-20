// =============================================================================
// tests/test_stream_framer.cpp
//
// PURPOSE
//   Prove that the TCP-side framer reassembles messages correctly regardless of how
//   the byte stream is chopped up. TCP delivers a reliable, ordered BYTE STREAM — it
//   does not preserve message boundaries. One read may return half a message, or five
//   and a half messages, or one byte.
//
// WHY THESE TESTS EXIST
//   "One read == one message" is the single most common TCP bug in trading systems.
//   It usually works in testing (small messages, idle links) and fails in production
//   the first time the venue coalesces or the network segments differently.
//   The `max_chunk` knob on the fake source lets us reproduce every segmentation,
//   including one byte at a time, deterministically and with no sockets.
// =============================================================================
#include <cstddef>
#include <vector>

#include "mdfeed/protocol/packet_builder.hpp"
#include "mdfeed/transport/fake_byte_stream_source.hpp"
#include "mdfeed/transport/stream_framer.hpp"
#include "test_framework.hpp"

namespace tp = mdfeed::transport;

namespace {

// Builds a bare message stream (no packet headers): this is the recovery/replay
// framing, where TCP already guarantees order and completeness.
std::vector<std::byte> message_stream(std::size_t order_count) {
    mdfeed::protocol::PacketBuilder builder(1, 1);
    builder.reset(1);
    for (std::size_t i = 0; i < order_count; ++i) {
        const auto id = static_cast<mdfeed::OrderId>(1000 + i);
        (void)builder.add_order(static_cast<mdfeed::Timestamp>(i), id, 1,
                                (i % 2 == 0) ? mdfeed::Side::Buy : mdfeed::Side::Sell,
                                static_cast<mdfeed::Price>(100 + i),
                                static_cast<mdfeed::Quantity>(10 + i));
    }
    builder.finalize();
    const auto packet = builder.bytes();
    // Strip the packet header: the framer consumes messages, not packets.
    return std::vector<std::byte>(packet.begin() + mdfeed::protocol::kPacketHeaderSize,
                                  packet.end());
}

std::size_t drain(tp::StreamFramer& framer, std::vector<mdfeed::protocol::FeedMessage>& out) {
    std::size_t errors = 0;
    mdfeed::protocol::FeedMessage msg{};
    mdfeed::Status status = mdfeed::Status::Ok;
    while (true) {
        const tp::FrameResult r = framer.next(msg, status);
        if (r == tp::FrameResult::Message) {
            out.push_back(msg);
            continue;
        }
        if (r == tp::FrameResult::Error) {
            ++errors;
        }
        return errors;
    }
}

}  // namespace

MDFEED_TEST(whole_stream_in_one_read) {
    const auto bytes = message_stream(5);
    tp::FakeByteStreamSource source;
    source.append(bytes);
    tp::StreamFramer framer;

    CHECK(framer.fill(source) > 0);
    std::vector<mdfeed::protocol::FeedMessage> messages;
    CHECK_EQ(drain(framer, messages), std::size_t{0});
    CHECK_EQ(messages.size(), std::size_t{5});
    CHECK_EQ(messages.front().order_id, mdfeed::OrderId{1000});
    CHECK_EQ(messages.back().order_id, mdfeed::OrderId{1004});
    CHECK_EQ(framer.buffered(), std::size_t{0});
}

MDFEED_TEST(one_byte_at_a_time_yields_identical_messages) {
    // The worst-case segmentation. If this passes, no real network can surprise the
    // framer.
    const auto bytes = message_stream(4);
    tp::FakeByteStreamSource source(/*max_chunk=*/1);
    source.append(bytes);
    tp::StreamFramer framer;

    std::vector<mdfeed::protocol::FeedMessage> messages;
    while (source.remaining() > 0) {
        CHECK(framer.fill(source) >= 0);
        CHECK_EQ(drain(framer, messages), std::size_t{0});
    }
    CHECK_EQ(messages.size(), std::size_t{4});
    for (std::size_t i = 0; i < messages.size(); ++i) {
        CHECK_EQ(messages[i].order_id, static_cast<mdfeed::OrderId>(1000 + i));
    }
}

MDFEED_TEST(partial_message_is_held_until_complete) {
    const auto bytes = message_stream(2);
    tp::StreamFramer framer;

    // Feed all but the last three bytes: the second message must not be emitted yet.
    CHECK(framer.push_bytes(std::span<const std::byte>(bytes.data(), bytes.size() - 3)));
    std::vector<mdfeed::protocol::FeedMessage> messages;
    CHECK_EQ(drain(framer, messages), std::size_t{0});
    CHECK_EQ(messages.size(), std::size_t{1});
    CHECK(framer.buffered() > 0);  // the incomplete tail is retained

    CHECK(framer.push_bytes(
        std::span<const std::byte>(bytes.data() + bytes.size() - 3, std::size_t{3})));
    CHECK_EQ(drain(framer, messages), std::size_t{0});
    CHECK_EQ(messages.size(), std::size_t{2});
    CHECK_EQ(framer.buffered(), std::size_t{0});
}

MDFEED_TEST(several_messages_in_one_read_are_all_framed) {
    const auto bytes = message_stream(9);
    tp::FakeByteStreamSource source(/*max_chunk=*/37);  // deliberately not a message multiple
    source.append(bytes);
    tp::StreamFramer framer;

    std::vector<mdfeed::protocol::FeedMessage> messages;
    while (source.remaining() > 0) {
        CHECK(framer.fill(source) >= 0);
        CHECK_EQ(drain(framer, messages), std::size_t{0});
    }
    CHECK_EQ(messages.size(), std::size_t{9});
}

MDFEED_TEST(closed_stream_is_reported_as_negative_fill) {
    tp::FakeByteStreamSource source;
    source.append(message_stream(1));
    source.close_after_stream(true);
    tp::StreamFramer framer;

    CHECK(framer.fill(source) > 0);
    std::vector<mdfeed::protocol::FeedMessage> messages;
    CHECK_EQ(drain(framer, messages), std::size_t{0});
    CHECK_EQ(messages.size(), std::size_t{1});
    CHECK(framer.fill(source) < 0);  // closed, not "would block"
}

MDFEED_TEST(would_block_is_not_an_error) {
    // An empty, open stream returns 0 bytes. A framer that treated that as failure
    // would tear down a perfectly healthy recovery connection.
    tp::FakeByteStreamSource source;
    tp::StreamFramer framer;
    CHECK_EQ(framer.fill(source), std::ptrdiff_t{0});
    mdfeed::protocol::FeedMessage msg{};
    mdfeed::Status status = mdfeed::Status::Ok;
    CHECK_EQ(framer.next(msg, status), tp::FrameResult::NeedMoreData);
}

MDFEED_TEST(malformed_length_is_reported_as_error) {
    // A zero-length message header would make a naive framer spin forever.
    tp::StreamFramer framer;
    std::vector<std::byte> bad(mdfeed::protocol::kMessageHeaderSize, std::byte{0});
    CHECK(framer.push_bytes(std::span<const std::byte>(bad)));
    mdfeed::protocol::FeedMessage msg{};
    mdfeed::Status status = mdfeed::Status::Ok;
    CHECK_EQ(framer.next(msg, status), tp::FrameResult::Error);
    CHECK(!ok(status));
}

MDFEED_TEST(buffer_is_bounded_and_compacts) {
    // The reassembly buffer never grows: a peer that sends garbage cannot make us
    // allocate without limit. Repeated fills of a small framer must keep working,
    // which only happens if the buffer compacts as messages are consumed.
    const auto bytes = message_stream(1);
    // 1024 bytes is the floor the framer enforces, so ask for exactly that.
    tp::StreamFramer framer(/*capacity=*/1024);
    CHECK_EQ(framer.capacity(), std::size_t{1024});

    std::vector<mdfeed::protocol::FeedMessage> messages;
    for (int round = 0; round < 50; ++round) {
        CHECK(framer.push_bytes(std::span<const std::byte>(bytes)));
        CHECK_EQ(drain(framer, messages), std::size_t{0});
    }
    CHECK_EQ(messages.size(), std::size_t{50});
    CHECK_EQ(framer.capacity(), std::size_t{1024});
}

MDFEED_TEST(oversized_push_is_refused_rather_than_growing) {
    tp::StreamFramer framer(/*capacity=*/1024);
    const std::vector<std::byte> big(4096, std::byte{1});
    CHECK(!framer.push_bytes(std::span<const std::byte>(big)));
    CHECK_EQ(framer.buffered(), std::size_t{0});
}

MDFEED_TEST_MAIN("stream_framer")
