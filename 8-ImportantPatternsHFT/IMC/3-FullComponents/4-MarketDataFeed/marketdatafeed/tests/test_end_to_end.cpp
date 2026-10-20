// =============================================================================
// tests/test_end_to_end.cpp
//
// PURPOSE
//   Drive the whole inbound segment through the FeedHandler, from a fake datagram
//   source to a recording publisher:
//
//     fake UDP source -> packet decode -> sequence check -> message decode
//       -> instrument mapping -> L3 book mutation -> publication
//
//   Every subject the design covers appears here at least once: valid and malformed
//   packets, an instrument definition, add/cancel/delete/replace/partial and full
//   execution, top-of-book and aggregated depth, duplicates, gap detection, halting
//   during recovery, a simulated snapshot + replay recovery, resumed incremental
//   processing after the stitch, and packet accounting.
//
// WHY NO SOCKETS
//   Correctness must not depend on the network. Fake sources, a manual clock and a
//   recording publisher make every case reproducible, fast, and debuggable under a
//   single-step debugger. The Linux UDP/TCP adapters implement the same interfaces and
//   are exercised by the demo, not by these tests: a test that binds a multicast group
//   is a test that fails in CI for reasons unrelated to the code.
//
// SCOPE REMINDER
//   Every mutation below originates in a message the venue published about its own
//   book. Nothing in this pipeline decides that two orders trade.
// =============================================================================
#include <vector>

#include "mdfeed/core/clock.hpp"
#include "mdfeed/book/book_invariants.hpp"
#include "mdfeed/pipeline/feed_handler.hpp"
#include "mdfeed/protocol/packet_builder.hpp"
#include "mdfeed/publish/recording_publisher.hpp"
#include "mdfeed/transport/fake_datagram_source.hpp"
#include "test_framework.hpp"

namespace pl = mdfeed::pipeline;
namespace pb = mdfeed::publish;
namespace tp = mdfeed::transport;

namespace {

constexpr mdfeed::ChannelId kChannel = 1;
constexpr mdfeed::SessionId kSession = 42;
constexpr mdfeed::InstrumentId kInstrument = 1;

// A tiny harness: one handler, one recording publisher, one manual clock.
struct Harness {
    mdfeed::ManualClock clock{};
    pb::RecordingPublisher publisher{};
    pl::FeedHandler handler;

    explicit Harness(pl::FeedHandlerConfig config = {})
        : handler(config, publisher, clock) {}
};

pl::FeedHandlerConfig default_config() {
    pl::FeedHandlerConfig config{};
    config.channel = kChannel;
    config.depth_levels = 5;
    return config;
}

// Builds a single-message packet at a given sequence number. The builder callback
// keeps each test's intent on one line at the call site.
template <typename Fn>
std::vector<std::byte> packet(mdfeed::SeqNum seq, Fn&& add) {
    mdfeed::protocol::PacketBuilder builder(kChannel, kSession);
    builder.reset(seq);
    add(builder);
    builder.finalize();
    return builder.to_vector();
}

std::vector<std::byte> definition_packet(mdfeed::SeqNum seq) {
    return packet(seq, [](mdfeed::protocol::PacketBuilder& b) {
        (void)b.add_instrument_definition(0, kInstrument, "ACME", 100, 1);
    });
}

std::vector<std::byte> add_packet(mdfeed::SeqNum seq, mdfeed::OrderId id, mdfeed::Side side,
                                  mdfeed::Price price, mdfeed::Quantity qty) {
    return packet(seq, [&](mdfeed::protocol::PacketBuilder& b) {
        (void)b.add_order(0, id, kInstrument, side, price, qty);
    });
}

// last_top() returns a pointer (null when nothing has been published yet). Tests that
// reach for it have already asserted the publisher is non-empty, so dereferencing here
// keeps the assertions readable.
const pb::TopOfBook& last_top(const pb::RecordingPublisher& publisher) {
    return *publisher.last_top();
}

mdfeed::Status feed(pl::FeedHandler& handler, const std::vector<std::byte>& bytes) {
    const tp::DatagramMetadata meta{};
    return handler.on_datagram(std::span<const std::byte>(bytes), meta);
}

}  // namespace

MDFEED_TEST(single_add_flows_from_datagram_to_published_top_of_book) {
    Harness h(default_config());
    CHECK_EQ(feed(h.handler, definition_packet(1)), mdfeed::Status::Ok);
    CHECK_EQ(feed(h.handler, add_packet(2, 1001, mdfeed::Side::Buy, 10000, 100)),
             mdfeed::Status::Ok);

    CHECK_EQ(h.handler.metrics().instruments_defined, std::uint64_t{1});
    CHECK_EQ(h.handler.metrics().packets_applied, std::uint64_t{2});
    REQUIRE(!h.publisher.tops.empty());
    const auto& top = last_top(h.publisher);
    CHECK(top.has_bid);
    CHECK(!top.has_ask);
    CHECK_EQ(top.bid_price, mdfeed::Price{10000});
    CHECK_EQ(top.bid_quantity, mdfeed::Quantity{100});
    CHECK_EQ(top.instrument, kInstrument);
}

MDFEED_TEST(unknown_instrument_is_rejected_without_creating_a_book) {
    // Reference data must arrive before book events. Auto-creating a book for an
    // unknown id would let a corrupt field allocate memory and publish nonsense.
    Harness h(default_config());
    // The PACKET is well formed, so on_datagram succeeds: one rejected message does
    // not invalidate the datagram. The rejection shows up as a book error and, more
    // importantly, as the absence of any book or publication.
    CHECK_EQ(feed(h.handler, add_packet(1, 1001, mdfeed::Side::Buy, 10000, 100)),
             mdfeed::Status::Ok);
    CHECK(h.handler.book(kInstrument) == nullptr);
    CHECK(h.publisher.tops.empty());
    CHECK_EQ(h.handler.metrics().messages_applied, std::uint64_t{0});
    CHECK(h.handler.metrics().book_errors > 0);
}

MDFEED_TEST(full_lifecycle_of_every_book_operation) {
    Harness h(default_config());
    CHECK_EQ(feed(h.handler, definition_packet(1)), mdfeed::Status::Ok);
    CHECK_EQ(feed(h.handler, add_packet(2, 1001, mdfeed::Side::Buy, 10000, 100)),
             mdfeed::Status::Ok);
    CHECK_EQ(feed(h.handler, add_packet(3, 1002, mdfeed::Side::Buy, 9990, 200)),
             mdfeed::Status::Ok);
    CHECK_EQ(feed(h.handler, add_packet(4, 1003, mdfeed::Side::Sell, 10010, 150)),
             mdfeed::Status::Ok);

    // Partial execution of the best bid.
    CHECK_EQ(feed(h.handler, packet(5, [](mdfeed::protocol::PacketBuilder& b) {
                 (void)b.add_execute(0, 1001, 40);
             })),
             mdfeed::Status::Ok);
    const auto* book = h.handler.book(kInstrument);
    REQUIRE(book != nullptr);
    CHECK_EQ(book->order_quantity(1001), mdfeed::Quantity{60});

    // Partial cancel.
    CHECK_EQ(feed(h.handler, packet(6, [](mdfeed::protocol::PacketBuilder& b) {
                 (void)b.add_cancel(0, 1001, 10);
             })),
             mdfeed::Status::Ok);
    CHECK_EQ(book->order_quantity(1001), mdfeed::Quantity{50});

    // Replace: new id, new price, new quantity.
    CHECK_EQ(feed(h.handler, packet(7, [](mdfeed::protocol::PacketBuilder& b) {
                 (void)b.add_replace(0, 1001, 1004, 10005, 75);
             })),
             mdfeed::Status::Ok);
    CHECK(!book->has_order(1001));
    CHECK(book->has_order(1004));
    CHECK_EQ(book->order_quantity(1004), mdfeed::Quantity{75});

    // Full execution removes the replaced order.
    CHECK_EQ(feed(h.handler, packet(8, [](mdfeed::protocol::PacketBuilder& b) {
                 (void)b.add_execute(0, 1004, 75);
             })),
             mdfeed::Status::Ok);
    CHECK(!book->has_order(1004));

    // Delete removes the remaining bid.
    CHECK_EQ(feed(h.handler, packet(9, [](mdfeed::protocol::PacketBuilder& b) {
                 (void)b.add_delete(0, 1002);
             })),
             mdfeed::Status::Ok);
    CHECK_EQ(book->live_orders(), std::size_t{1});  // only the ask remains

    const auto& top = last_top(h.publisher);
    CHECK(!top.has_bid);
    CHECK(top.has_ask);
    CHECK_EQ(top.ask_price, mdfeed::Price{10010});
    CHECK(h.handler.book_trusted());
}

MDFEED_TEST(trade_message_is_observed_without_touching_the_book) {
    // A trade print is informational: the execution messages are what change the book.
    // Applying both would double-count the volume leaving the book.
    Harness h(default_config());
    CHECK_EQ(feed(h.handler, definition_packet(1)), mdfeed::Status::Ok);
    CHECK_EQ(feed(h.handler, add_packet(2, 1001, mdfeed::Side::Buy, 10000, 100)),
             mdfeed::Status::Ok);
    CHECK_EQ(feed(h.handler, packet(3, [](mdfeed::protocol::PacketBuilder& b) {
                 (void)b.add_trade(0, kInstrument, 10000, 25);
             })),
             mdfeed::Status::Ok);

    CHECK_EQ(h.handler.metrics().trades_observed, std::uint64_t{1});
    CHECK_EQ(h.handler.book(kInstrument)->order_quantity(1001), mdfeed::Quantity{100});
}

MDFEED_TEST(aggregated_depth_can_be_queried_and_published) {
    Harness h(default_config());
    CHECK_EQ(feed(h.handler, definition_packet(1)), mdfeed::Status::Ok);
    mdfeed::SeqNum seq = 2;
    for (int i = 0; i < 4; ++i) {
        CHECK_EQ(feed(h.handler, add_packet(seq++, static_cast<mdfeed::OrderId>(2000 + i),
                                            mdfeed::Side::Buy,
                                            static_cast<mdfeed::Price>(10000 - i * 10), 50)),
                 mdfeed::Status::Ok);
        CHECK_EQ(feed(h.handler, add_packet(seq++, static_cast<mdfeed::OrderId>(3000 + i),
                                            mdfeed::Side::Sell,
                                            static_cast<mdfeed::Price>(10010 + i * 10), 60)),
                 mdfeed::Status::Ok);
    }

    mdfeed::publish::DepthSnapshot depth{};
    CHECK_EQ(h.handler.query_depth(kInstrument, 3, depth), mdfeed::Status::Ok);
    CHECK_EQ(depth.bid_count, std::uint8_t{3});
    CHECK_EQ(depth.bids[0].price, mdfeed::Price{10000});
    CHECK_EQ(depth.asks[0].price, mdfeed::Price{10010});
    CHECK(h.handler.metrics().depth_published > 0);
    CHECK_EQ(h.handler.query_depth(9999, 3, depth), mdfeed::Status::UnknownInstrument);
}

MDFEED_TEST(malformed_packets_are_counted_and_never_reach_the_book) {
    // Each corruption exercises a different validation step. The pipeline must reject
    // all of them without touching book state and without throwing.
    Harness h(default_config());
    CHECK_EQ(feed(h.handler, definition_packet(1)), mdfeed::Status::Ok);
    CHECK_EQ(feed(h.handler, add_packet(2, 1001, mdfeed::Side::Buy, 10000, 100)),
             mdfeed::Status::Ok);
    const auto* book = h.handler.book(kInstrument);
    REQUIRE(book != nullptr);
    const std::size_t applied_before = static_cast<std::size_t>(h.handler.metrics().packets_applied);

    // 1. bad magic
    {
        mdfeed::protocol::PacketBuilder b(kChannel, kSession);
        b.reset(3);
        (void)b.add_order(0, 1002, kInstrument, mdfeed::Side::Buy, 10000, 10);
        b.finalize();
        b.corrupt_magic();
        CHECK(!ok(feed(h.handler, b.to_vector())));
    }
    // 2. unsupported version
    {
        mdfeed::protocol::PacketBuilder b(kChannel, kSession);
        b.reset(3);
        (void)b.add_order(0, 1003, kInstrument, mdfeed::Side::Buy, 10000, 10);
        b.finalize();
        b.corrupt_version();
        CHECK(!ok(feed(h.handler, b.to_vector())));
    }
    // 3. declared payload length disagrees with the datagram
    {
        mdfeed::protocol::PacketBuilder b(kChannel, kSession);
        b.reset(3);
        (void)b.add_order(0, 1004, kInstrument, mdfeed::Side::Buy, 10000, 10);
        b.finalize();
        b.corrupt_payload_length(+8);
        CHECK(!ok(feed(h.handler, b.to_vector())));
    }
    // 4. truncated mid-message (and the header re-derived so length checking passes,
    //    forcing the message-boundary check to catch it instead)
    {
        mdfeed::protocol::PacketBuilder b(kChannel, kSession);
        b.reset(3);
        (void)b.add_order(0, 1005, kInstrument, mdfeed::Side::Buy, 10000, 10);
        b.finalize();
        // Cut the datagram in the middle of the order message, then re-derive the
        // declared payload length so the length check passes and the message-boundary
        // check is the one that must catch it.
        b.truncate(mdfeed::protocol::kPacketHeaderSize + 6);
        b.corrupt_payload_length(0);
        CHECK(!ok(feed(h.handler, b.to_vector())));
    }
    // 5. message count larger than the payload can hold
    {
        mdfeed::protocol::PacketBuilder b(kChannel, kSession);
        b.reset(3);
        (void)b.add_order(0, 1006, kInstrument, mdfeed::Side::Buy, 10000, 10);
        b.finalize();
        b.corrupt_message_count(+5);
        CHECK(!ok(feed(h.handler, b.to_vector())));
    }
    // 6. shorter than a packet header
    {
        const std::vector<std::byte> stub(4, std::byte{0});
        CHECK(!ok(feed(h.handler, stub)));
    }
    // 7. empty datagram
    {
        CHECK(!ok(feed(h.handler, std::vector<std::byte>{})));
    }

    CHECK_EQ(h.handler.metrics().malformed_packets, std::uint64_t{7});
    CHECK_EQ(h.handler.metrics().packets_applied, applied_before);
    CHECK_EQ(book->live_orders(), std::size_t{1});  // untouched
    CHECK(h.handler.book_trusted());  // malformed packets do not halt the feed:
                                      // the sequence check decides whether data is
                                      // MISSING, which is a different question
}

MDFEED_TEST(duplicate_packet_is_detected_and_not_applied_twice) {
    // Dropping duplicates in the sequence layer is what lets A/B feed arbitration
    // work: both lines carry the same sequences, and the second copy is free to ignore.
    Harness h(default_config());
    CHECK_EQ(feed(h.handler, definition_packet(1)), mdfeed::Status::Ok);
    const auto add = add_packet(2, 1001, mdfeed::Side::Buy, 10000, 100);
    CHECK_EQ(feed(h.handler, add), mdfeed::Status::Ok);
    CHECK_EQ(feed(h.handler, add), mdfeed::Status::DuplicatePacket);
    CHECK_EQ(feed(h.handler, add), mdfeed::Status::DuplicatePacket);

    CHECK_EQ(h.handler.metrics().duplicate_packets, std::uint64_t{2});
    const auto* book = h.handler.book(kInstrument);
    REQUIRE(book != nullptr);
    CHECK_EQ(book->live_orders(), std::size_t{1});  // NOT three
    CHECK_EQ(book->order_quantity(1001), mdfeed::Quantity{100});
    CHECK(h.handler.book_trusted());
}

MDFEED_TEST(gap_halts_the_feed_and_suppresses_later_packets) {
    // THE central rule: after an unreconciled gap the incremental book must stop.
    // Note what is asserted here — the book keeps its last known state (it is stale,
    // not wrong) and the packets that arrive meanwhile are counted, not applied.
    Harness h(default_config());
    CHECK_EQ(feed(h.handler, definition_packet(1)), mdfeed::Status::Ok);
    CHECK_EQ(feed(h.handler, add_packet(2, 1001, mdfeed::Side::Buy, 10000, 100)),
             mdfeed::Status::Ok);

    // Sequences 3 and 4 are lost; 5 arrives.
    CHECK_EQ(feed(h.handler, add_packet(5, 1004, mdfeed::Side::Buy, 10020, 10)),
             mdfeed::Status::SequenceGap);
    CHECK_EQ(h.handler.state(), mdfeed::sequence::FeedState::GapDetected);
    CHECK(!h.handler.book_trusted());
    CHECK_EQ(h.handler.metrics().gap_events, std::uint64_t{1});
    CHECK_EQ(h.handler.metrics().missing_packets_total, std::uint64_t{2});

    const auto* book = h.handler.book(kInstrument);
    REQUIRE(book != nullptr);
    CHECK_EQ(book->live_orders(), std::size_t{1});
    CHECK(!book->has_order(1004));  // the packet that exposed the gap is NOT applied

    // Subsequent packets are suppressed, and the gap is a single event, not one per
    // packet: an operator watching gap_events must see the number of holes, not the
    // number of packets that arrived while halted.
    CHECK_EQ(feed(h.handler, add_packet(6, 1005, mdfeed::Side::Buy, 10030, 10)),
             mdfeed::Status::NotSynchronised);
    CHECK_EQ(feed(h.handler, add_packet(7, 1006, mdfeed::Side::Buy, 10040, 10)),
             mdfeed::Status::NotSynchronised);
    CHECK_EQ(h.handler.metrics().suppressed_packets, std::uint64_t{2});
    CHECK_EQ(h.handler.metrics().gap_events, std::uint64_t{1});
    CHECK_EQ(book->live_orders(), std::size_t{1});
    CHECK(!book->has_order(1005));
    CHECK(!book->has_order(1006));
}

MDFEED_TEST(snapshot_recovery_rebuilds_the_book_and_resumes_incrementals) {
    // The full recovery story, all through fakes:
    //   live feed -> gap -> halt -> request snapshot -> apply snapshot -> stitch
    //   -> replay the packets we missed -> resume live increments.
    Harness h(default_config());
    CHECK_EQ(feed(h.handler, definition_packet(1)), mdfeed::Status::Ok);
    CHECK_EQ(feed(h.handler, add_packet(2, 1001, mdfeed::Side::Buy, 10000, 100)),
             mdfeed::Status::Ok);

    // 3 and 4 are lost; 5 exposes the gap.
    CHECK_EQ(feed(h.handler, add_packet(5, 1005, mdfeed::Side::Sell, 10050, 10)),
             mdfeed::Status::SequenceGap);
    CHECK(!h.handler.book_trusted());

    // The recovery source is scripted: a snapshot that declares itself complete as of
    // sequence 4, followed by the replay of packet 5 which the live feed dropped.
    mdfeed::sequence::FakeRecoverySource source;
    {
        mdfeed::protocol::PacketBuilder b(kChannel, kSession);
        b.reset(1000);  // recovery packets carry their own sequencing
        (void)b.add_instrument_definition(0, kInstrument, "ACME", 100, 1);
        (void)b.add_order(0, 1001, kInstrument, mdfeed::Side::Buy, 10000, 100);
        (void)b.add_order(0, 1003, kInstrument, mdfeed::Side::Buy, 10010, 30);  // was missed
        (void)b.add_order(0, 1004, kInstrument, mdfeed::Side::Sell, 10040, 40);  // was missed
        (void)b.add_snapshot_complete(0, kInstrument, /*last_sequence=*/4);
        b.finalize();
        source.push(b.bytes());
    }
    source.push(add_packet(5, 1005, mdfeed::Side::Sell, 10050, 10));  // replayed
    h.handler.set_recovery_source(&source);

    CHECK_EQ(h.handler.perform_recovery(), mdfeed::Status::Ok);
    CHECK_EQ(h.handler.state(), mdfeed::sequence::FeedState::Synchronised);
    CHECK(h.handler.book_trusted());
    CHECK_EQ(source.requests(), std::uint32_t{1});
    CHECK_EQ(source.last_requested_from(), mdfeed::SeqNum{3});  // first missing sequence
    CHECK(h.handler.metrics().snapshot_packets_applied > 0);
    CHECK_EQ(h.handler.metrics().recoveries_succeeded, std::uint64_t{1});

    // The rebuilt book contains what we missed, and the replayed packet 5 as well.
    const auto* book = h.handler.book(kInstrument);
    REQUIRE(book != nullptr);
    CHECK(book->has_order(1001));
    CHECK(book->has_order(1003));
    CHECK(book->has_order(1004));
    CHECK(book->has_order(1005));
    CHECK_EQ(book->live_orders(), std::size_t{4});
    CHECK(mdfeed::book::check_invariants(*book).structurally_sound());

    // Live incrementals resume from the stitch point: 6 is accepted normally.
    CHECK_EQ(feed(h.handler, packet(6, [](mdfeed::protocol::PacketBuilder& b) {
                 (void)b.add_execute(0, 1003, 30);
             })),
             mdfeed::Status::Ok);
    CHECK(!book->has_order(1003));
    CHECK_EQ(book->live_orders(), std::size_t{3});

    // And a stale duplicate of a pre-stitch packet is still rejected.
    CHECK_EQ(feed(h.handler, add_packet(2, 1001, mdfeed::Side::Buy, 10000, 100)),
             mdfeed::Status::DuplicatePacket);
    CHECK_EQ(book->live_orders(), std::size_t{3});
}

MDFEED_TEST(recovery_without_a_source_leaves_the_book_halted) {
    // Failing loudly and staying halted is the correct outcome: resuming increments
    // would be the one unrecoverable mistake.
    Harness h(default_config());
    CHECK_EQ(feed(h.handler, definition_packet(1)), mdfeed::Status::Ok);
    CHECK_EQ(feed(h.handler, add_packet(3, 1001, mdfeed::Side::Buy, 10000, 100)),
             mdfeed::Status::SequenceGap);
    CHECK(!ok(h.handler.perform_recovery()));
    CHECK(!h.handler.book_trusted());
}

MDFEED_TEST(unavailable_recovery_source_can_be_retried) {
    Harness h(default_config());
    CHECK_EQ(feed(h.handler, definition_packet(1)), mdfeed::Status::Ok);
    CHECK_EQ(feed(h.handler, add_packet(4, 1001, mdfeed::Side::Buy, 10000, 100)),
             mdfeed::Status::SequenceGap);

    mdfeed::sequence::FakeRecoverySource source;
    source.set_available(false);
    h.handler.set_recovery_source(&source);
    CHECK(!ok(h.handler.perform_recovery()));
    CHECK(!h.handler.book_trusted());

    // Bring the service back with a snapshot that covers the hole.
    source.set_available(true);
    {
        mdfeed::protocol::PacketBuilder b(kChannel, kSession);
        b.reset(2000);
        (void)b.add_instrument_definition(0, kInstrument, "ACME", 100, 1);
        (void)b.add_order(0, 1001, kInstrument, mdfeed::Side::Buy, 10000, 100);
        (void)b.add_snapshot_complete(0, kInstrument, /*last_sequence=*/4);
        b.finalize();
        source.push(b.bytes());
    }
    CHECK_EQ(h.handler.perform_recovery(), mdfeed::Status::Ok);
    CHECK(h.handler.book_trusted());
    CHECK_EQ(source.requests(), std::uint32_t{2});
    CHECK_EQ(h.handler.book(kInstrument)->live_orders(), std::size_t{1});
}

MDFEED_TEST(replay_from_a_fake_datagram_source_covers_the_whole_pipeline) {
    // The `run()` loop with a scripted source: the closest thing to a captured-session
    // replay, which is how a real feed handler is regression-tested against the venue.
    Harness h(default_config());
    tp::FakeDatagramSource source;

    std::vector<std::vector<std::byte>> script;
    script.push_back(definition_packet(1));
    script.push_back(add_packet(2, 1001, mdfeed::Side::Buy, 10000, 100));
    script.push_back(add_packet(3, 1002, mdfeed::Side::Sell, 10010, 200));
    script.push_back(packet(4, [](mdfeed::protocol::PacketBuilder& b) {
        (void)b.add_execute(0, 1001, 40);
    }));
    script.push_back(packet(5, [](mdfeed::protocol::PacketBuilder& b) {
        (void)b.add_cancel(0, 1002, 50);
    }));
    for (const auto& p : script) {
        source.push(std::span<const std::byte>(p));
    }
    source.push_duplicate_of_last();  // one duplicate for good measure

    const std::size_t processed = h.handler.run(source);
    CHECK_EQ(processed, std::size_t{6});
    CHECK_EQ(h.handler.metrics().packets_received, std::uint64_t{6});
    CHECK_EQ(h.handler.metrics().packets_applied, std::uint64_t{5});
    CHECK_EQ(h.handler.metrics().duplicate_packets, std::uint64_t{1});
    CHECK_EQ(h.handler.metrics().malformed_packets, std::uint64_t{0});
    CHECK_EQ(h.handler.metrics().suppressed_packets, std::uint64_t{0});

    const auto* book = h.handler.book(kInstrument);
    REQUIRE(book != nullptr);
    CHECK_EQ(book->order_quantity(1001), mdfeed::Quantity{60});
    CHECK_EQ(book->order_quantity(1002), mdfeed::Quantity{150});
    const auto& top = last_top(h.publisher);
    CHECK_EQ(top.bid_price, mdfeed::Price{10000});
    CHECK_EQ(top.bid_quantity, mdfeed::Quantity{60});
    CHECK_EQ(top.ask_price, mdfeed::Price{10010});
    CHECK_EQ(top.ask_quantity, mdfeed::Quantity{150});
    CHECK(mdfeed::book::check_invariants(*book).structurally_sound());

    // Rewinding the source and replaying yields only duplicates: replay is idempotent
    // once the tracker has seen the sequences. This is the property that makes an
    // overlapping snapshot/replay window safe.
    source.rewind();
    const auto orders_before = book->live_orders();
    const std::size_t again = h.handler.run(source);
    CHECK_EQ(again, std::size_t{6});
    CHECK_EQ(h.handler.metrics().duplicate_packets, std::uint64_t{7});
    CHECK_EQ(book->live_orders(), orders_before);
}

MDFEED_TEST(packet_accounting_identity_holds) {
    // received == applied + duplicates + gap-exposing + malformed + suppressed.
    // If this identity ever breaks, a packet was silently swallowed somewhere, which
    // is precisely the class of bug that makes a feed drift without any alarm.
    Harness h(default_config());
    CHECK_EQ(feed(h.handler, definition_packet(1)), mdfeed::Status::Ok);
    CHECK_EQ(feed(h.handler, add_packet(2, 1001, mdfeed::Side::Buy, 10000, 100)),
             mdfeed::Status::Ok);
    CHECK_EQ(feed(h.handler, add_packet(2, 1001, mdfeed::Side::Buy, 10000, 100)),
             mdfeed::Status::DuplicatePacket);
    {
        mdfeed::protocol::PacketBuilder b(kChannel, kSession);
        b.reset(3);
        (void)b.add_order(0, 1002, kInstrument, mdfeed::Side::Buy, 10000, 10);
        b.finalize();
        b.corrupt_magic();
        CHECK(!ok(feed(h.handler, b.to_vector())));
    }
    CHECK_EQ(feed(h.handler, add_packet(9, 1009, mdfeed::Side::Buy, 10000, 10)),
             mdfeed::Status::SequenceGap);
    CHECK_EQ(feed(h.handler, add_packet(10, 1010, mdfeed::Side::Buy, 10000, 10)),
             mdfeed::Status::NotSynchronised);

    const auto& m = h.handler.metrics();
    CHECK_EQ(m.packets_received, std::uint64_t{6});
    CHECK_EQ(m.packets_applied + m.duplicate_packets + m.gap_events + m.malformed_packets +
                 m.suppressed_packets,
             m.packets_received);
}

MDFEED_TEST(publisher_receives_values_not_references_into_the_book) {
    // OWNERSHIP RULE: nothing published is a view into mutable book internals. The
    // recorded snapshots must therefore still be valid — and unchanged — after the
    // book has moved on. A published `const OrderNode&` would be a dangling reference
    // the moment the order was executed and its pool slot reused.
    Harness h(default_config());
    CHECK_EQ(feed(h.handler, definition_packet(1)), mdfeed::Status::Ok);
    CHECK_EQ(feed(h.handler, add_packet(2, 1001, mdfeed::Side::Buy, 10000, 100)),
             mdfeed::Status::Ok);
    REQUIRE(!h.publisher.tops.empty());
    const auto recorded = h.publisher.tops.front();  // a copy of a value type

    CHECK_EQ(feed(h.handler, packet(3, [](mdfeed::protocol::PacketBuilder& b) {
                 (void)b.add_delete(0, 1001);
             })),
             mdfeed::Status::Ok);
    CHECK_EQ(h.handler.book(kInstrument)->live_orders(), std::size_t{0});

    // The earlier snapshot still reads exactly as it did when it was published.
    CHECK(recorded.has_bid);
    CHECK_EQ(recorded.bid_price, mdfeed::Price{10000});
    CHECK_EQ(recorded.bid_quantity, mdfeed::Quantity{100});
    // ...and the latest one reflects the empty book.
    CHECK(!last_top(h.publisher).has_bid);
}

MDFEED_TEST(top_of_book_is_published_only_when_it_changes) {
    // Publishing an unchanged top on every message is how a feed drowns its consumers.
    // Deeper-level activity that does not move the top must not generate a TOB event.
    Harness h(default_config());
    CHECK_EQ(feed(h.handler, definition_packet(1)), mdfeed::Status::Ok);
    CHECK_EQ(feed(h.handler, add_packet(2, 1001, mdfeed::Side::Buy, 10000, 100)),
             mdfeed::Status::Ok);
    const std::size_t after_first = h.publisher.tops.size();

    // An order five ticks behind the best bid leaves the top untouched.
    CHECK_EQ(feed(h.handler, add_packet(3, 1002, mdfeed::Side::Buy, 9950, 10)),
             mdfeed::Status::Ok);
    CHECK_EQ(h.publisher.tops.size(), after_first);

    // Adding at the best price changes the aggregate, so it does publish.
    CHECK_EQ(feed(h.handler, add_packet(4, 1003, mdfeed::Side::Buy, 10000, 25)),
             mdfeed::Status::Ok);
    CHECK_EQ(h.publisher.tops.size(), after_first + 1);
    CHECK_EQ(last_top(h.publisher).bid_quantity, mdfeed::Quantity{125});
}

MDFEED_TEST(book_updates_describe_each_applied_event) {
    // The BookUpdate stream is the L3 detail a consumer needs to track queue position;
    // TOB and depth are aggregates derived from the same events.
    Harness h(default_config());
    CHECK_EQ(feed(h.handler, definition_packet(1)), mdfeed::Status::Ok);
    CHECK_EQ(feed(h.handler, add_packet(2, 1001, mdfeed::Side::Buy, 10000, 100)),
             mdfeed::Status::Ok);
    CHECK_EQ(feed(h.handler, packet(3, [](mdfeed::protocol::PacketBuilder& b) {
                 (void)b.add_execute(0, 1001, 40);
             })),
             mdfeed::Status::Ok);
    CHECK_EQ(feed(h.handler, packet(4, [](mdfeed::protocol::PacketBuilder& b) {
                 (void)b.add_delete(0, 1001);
             })),
             mdfeed::Status::Ok);

    REQUIRE(h.publisher.updates.size() >= 3);
    CHECK_EQ(h.publisher.count_of(mdfeed::publish::BookUpdateKind::OrderAdded), std::size_t{1});
    CHECK_EQ(h.publisher.count_of(mdfeed::publish::BookUpdateKind::OrderExecuted), std::size_t{1});
    CHECK_EQ(h.publisher.count_of(mdfeed::publish::BookUpdateKind::OrderDeleted), std::size_t{1});

    const auto& exec = h.publisher.updates[1];
    CHECK_EQ(exec.kind, mdfeed::publish::BookUpdateKind::OrderExecuted);
    CHECK_EQ(exec.order_id, mdfeed::OrderId{1001});
    CHECK_EQ(exec.quantity, mdfeed::Quantity{40});  // the EVENT quantity
    CHECK_EQ(exec.sequence, mdfeed::SeqNum{3});
    CHECK_EQ(exec.price, mdfeed::Price{10000});
    CHECK_EQ(exec.side, mdfeed::Side::Buy);
}

MDFEED_TEST(execution_for_an_unknown_order_escalates_to_recovery) {
    // An execute for an order we never saw means our state is already wrong: either we
    // missed the add or we applied something twice. Continuing would compound the
    // error, so the configured behaviour is to distrust the book and recover.
    auto config = default_config();
    config.escalate_unknown_order_to_recovery = true;
    Harness h(config);
    CHECK_EQ(feed(h.handler, definition_packet(1)), mdfeed::Status::Ok);
    CHECK_EQ(feed(h.handler, add_packet(2, 1001, mdfeed::Side::Buy, 10000, 100)),
             mdfeed::Status::Ok);
    // Again, the packet itself is fine, so on_datagram reports Ok; the escalation is
    // visible in the feed state, which is what a consumer must react to.
    CHECK_EQ(feed(h.handler, packet(3, [](mdfeed::protocol::PacketBuilder& b) {
                 (void)b.add_execute(0, 7777, 10);
             })),
             mdfeed::Status::Ok);

    CHECK_EQ(h.handler.metrics().unknown_order_ids, std::uint64_t{1});
    CHECK(!h.handler.book_trusted());
}

MDFEED_TEST(trading_state_changes_are_tracked_without_clearing_the_book) {
    // A halt is reference-data news, not a book event. Whether a venue wipes the book
    // on a halt is venue-specific and must be confirmed, not assumed.
    Harness h(default_config());
    CHECK_EQ(feed(h.handler, definition_packet(1)), mdfeed::Status::Ok);
    CHECK_EQ(feed(h.handler, add_packet(2, 1001, mdfeed::Side::Buy, 10000, 100)),
             mdfeed::Status::Ok);
    CHECK_EQ(feed(h.handler, packet(3, [](mdfeed::protocol::PacketBuilder& b) {
                 (void)b.add_system_status(0, kInstrument,
                                           mdfeed::protocol::TradingState::Halted);
             })),
             mdfeed::Status::Ok);

    const auto* info = h.handler.instruments().find(kInstrument);
    REQUIRE(info != nullptr);
    CHECK_EQ(info->state, mdfeed::protocol::TradingState::Halted);
    CHECK_EQ(h.handler.book(kInstrument)->live_orders(), std::size_t{1});
}

MDFEED_TEST(unknown_message_type_is_skipped_not_fatal)
{
    // Forward compatibility: a venue adding a message type must not take the feed
    // down. The length field lets an unknown message be skipped exactly.
    Harness h(default_config());
    CHECK_EQ(feed(h.handler, definition_packet(1)), mdfeed::Status::Ok);
    const auto p = packet(2, [](mdfeed::protocol::PacketBuilder& b) {
        (void)b.add_raw_message('?', 12, std::array<std::byte, 8>{});
    });
    const mdfeed::Status s = feed(h.handler, p);
    CHECK(ok(s));
    CHECK_EQ(h.handler.metrics().unknown_messages, std::uint64_t{1});
    CHECK(h.handler.book_trusted());
}

MDFEED_TEST(multi_message_packet_is_applied_in_order) {
    // Real feeds coalesce many messages into one datagram. Order matters: a delete
    // that arrives before its add in the same packet is a different book.
    Harness h(default_config());
    CHECK_EQ(feed(h.handler, definition_packet(1)), mdfeed::Status::Ok);
    const auto p = packet(2, [](mdfeed::protocol::PacketBuilder& b) {
        (void)b.add_order(0, 2001, kInstrument, mdfeed::Side::Buy, 10000, 100);
        (void)b.add_order(0, 2002, kInstrument, mdfeed::Side::Buy, 10000, 50);
        (void)b.add_execute(0, 2001, 100);   // 2001 leaves
        (void)b.add_order(0, 2003, kInstrument, mdfeed::Side::Sell, 10020, 70);
    });
    CHECK_EQ(feed(h.handler, p), mdfeed::Status::Ok);

    CHECK_EQ(h.handler.metrics().messages_applied, std::uint64_t{5});  // incl. definition
    const auto* book = h.handler.book(kInstrument);
    REQUIRE(book != nullptr);
    CHECK(!book->has_order(2001));
    CHECK_EQ(book->order_quantity(2002), mdfeed::Quantity{50});
    CHECK_EQ(book->order_quantity(2003), mdfeed::Quantity{70});
    const auto& top = last_top(h.publisher);
    CHECK_EQ(top.bid_quantity, mdfeed::Quantity{50});
    CHECK_EQ(top.ask_quantity, mdfeed::Quantity{70});

    // Sequence accounting for a multi-message packet advances by the message count,
    // so the next packet's sequence is 2 + 4 = 6.
    CHECK_EQ(feed(h.handler, add_packet(6, 2004, mdfeed::Side::Buy, 9990, 10)),
             mdfeed::Status::Ok);
}

MDFEED_TEST_MAIN("end_to_end")
