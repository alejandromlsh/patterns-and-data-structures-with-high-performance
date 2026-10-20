// =============================================================================
// tests/test_sequence_tracker.cpp
//
// PURPOSE
//   Pin down the four outcomes a packet can have on a UDP feed — first, in order,
//   duplicate, gap — and the arithmetic that produces them. UDP guarantees nothing
//   about delivery, ordering or duplication, so this component is what turns an
//   unreliable datagram stream into a decision the book can act on.
//
// WHY THESE TESTS EXIST
//   Every off-by-one here is a production incident. A packet covers a RANGE of
//   sequence numbers ([sequence, sequence + message_count - 1]), so the next expected
//   value is sequence + message_count, not sequence + 1. Getting that wrong turns a
//   healthy feed into a permanent false gap, or worse, hides real loss.
// =============================================================================
#include "mdfeed/sequence/sequence_tracker.hpp"
#include "test_framework.hpp"

namespace seq = mdfeed::sequence;

namespace {

constexpr mdfeed::ChannelId kChannel = 1;

seq::SequenceObservation observe(seq::SequenceTracker& tracker, mdfeed::SeqNum sequence,
                                 std::uint16_t count) {
    seq::SequenceObservation obs{};
    const mdfeed::Status s = tracker.observe(kChannel, sequence, count, obs);
    CHECK_EQ(s, mdfeed::Status::Ok);
    return obs;
}

}  // namespace

MDFEED_TEST(first_packet_defines_the_baseline) {
    // Joining a live multicast feed mid-session is normal: the first sequence we see
    // is whatever the venue is up to. It is not a gap.
    seq::SequenceTracker tracker;
    const auto obs = observe(tracker, 5000, 1);
    CHECK_EQ(obs.outcome, seq::SequenceOutcome::FirstPacket);
    CHECK_EQ(obs.received, mdfeed::SeqNum{5000});
    REQUIRE(tracker.stats(kChannel) != nullptr);
    CHECK_EQ(tracker.stats(kChannel)->next_expected, mdfeed::SeqNum{5001});
    CHECK(tracker.stats(kChannel)->initialised);
}

MDFEED_TEST(multi_message_packet_advances_by_message_count) {
    seq::SequenceTracker tracker;
    CHECK_EQ(observe(tracker, 100, 4).outcome, seq::SequenceOutcome::FirstPacket);
    CHECK_EQ(tracker.stats(kChannel)->next_expected, mdfeed::SeqNum{104});
    CHECK_EQ(observe(tracker, 104, 3).outcome, seq::SequenceOutcome::InOrder);
    CHECK_EQ(tracker.stats(kChannel)->next_expected, mdfeed::SeqNum{107});
}

MDFEED_TEST(empty_heartbeat_packet_consumes_no_sequence_number) {
    // VENUE-SPECIFIC CONVENTION, and a question worth asking in the interview: here a
    // packet with message_count == 0 is a heartbeat that carries the *next* sequence
    // number it will use and therefore consumes none itself. Some venues instead give
    // heartbeats their own sequence number. Both are defensible; silently guessing is
    // not, because the wrong choice produces a permanent one-off false gap.
    seq::SequenceTracker tracker;
    CHECK_EQ(observe(tracker, 10, 0).outcome, seq::SequenceOutcome::FirstPacket);
    CHECK_EQ(tracker.stats(kChannel)->next_expected, mdfeed::SeqNum{10});
    CHECK_EQ(observe(tracker, 10, 2).outcome, seq::SequenceOutcome::InOrder);
    CHECK_EQ(tracker.stats(kChannel)->next_expected, mdfeed::SeqNum{12});
}

MDFEED_TEST(duplicate_is_detected_and_does_not_move_expectation) {
    // Redundant A/B feeds mean duplicates are the NORMAL case, not an error.
    seq::SequenceTracker tracker;
    (void)observe(tracker, 1, 1);
    (void)observe(tracker, 2, 1);
    const auto dup = observe(tracker, 2, 1);
    CHECK_EQ(dup.outcome, seq::SequenceOutcome::Duplicate);
    CHECK_EQ(tracker.stats(kChannel)->next_expected, mdfeed::SeqNum{3});
    CHECK_EQ(tracker.stats(kChannel)->duplicates, std::uint64_t{1});

    // An older packet is also a duplicate, not a gap.
    CHECK_EQ(observe(tracker, 1, 1).outcome, seq::SequenceOutcome::Duplicate);
    CHECK_EQ(tracker.stats(kChannel)->duplicates, std::uint64_t{2});
}

MDFEED_TEST(gap_reports_how_many_are_missing_and_does_not_advance) {
    // Refusing to advance is deliberate: the expectation must stay pinned at the hole
    // so that a replay of the missing packets is recognised as in-order.
    seq::SequenceTracker tracker;
    (void)observe(tracker, 1, 1);  // next_expected = 2
    const auto gap = observe(tracker, 6, 1);
    CHECK_EQ(gap.outcome, seq::SequenceOutcome::Gap);
    CHECK_EQ(gap.expected, mdfeed::SeqNum{2});
    CHECK_EQ(gap.received, mdfeed::SeqNum{6});
    CHECK_EQ(gap.missing, std::uint64_t{4});  // 2,3,4,5
    CHECK_EQ(tracker.stats(kChannel)->next_expected, mdfeed::SeqNum{2});
    CHECK_EQ(tracker.stats(kChannel)->gaps, std::uint64_t{1});
    CHECK_EQ(tracker.stats(kChannel)->missing_total, std::uint64_t{4});

    // The missing packets arriving late (out-of-order UDP delivery) are in order again.
    CHECK_EQ(observe(tracker, 2, 1).outcome, seq::SequenceOutcome::InOrder);
}

MDFEED_TEST(resynchronise_sets_a_new_baseline) {
    // This is the stitch operation: after a snapshot declares "I contain everything
    // through sequence N", the incremental stream must resume at N+1.
    seq::SequenceTracker tracker;
    (void)observe(tracker, 1, 1);
    (void)observe(tracker, 50, 1);  // gap
    CHECK_EQ(tracker.resynchronise(kChannel, 100), mdfeed::Status::Ok);
    CHECK_EQ(tracker.stats(kChannel)->next_expected, mdfeed::SeqNum{100});
    CHECK_EQ(observe(tracker, 100, 1).outcome, seq::SequenceOutcome::InOrder);
    CHECK_EQ(observe(tracker, 99, 1).outcome, seq::SequenceOutcome::Duplicate);
}

MDFEED_TEST(channels_are_independent) {
    // Venues split instruments across multicast channels; each has its own sequence
    // space. Sharing one counter across channels would produce constant false gaps.
    seq::SequenceTracker tracker(4);
    seq::SequenceObservation obs{};
    CHECK_EQ(tracker.observe(1, 10, 1, obs), mdfeed::Status::Ok);
    CHECK_EQ(obs.outcome, seq::SequenceOutcome::FirstPacket);
    CHECK_EQ(tracker.observe(2, 900, 1, obs), mdfeed::Status::Ok);
    CHECK_EQ(obs.outcome, seq::SequenceOutcome::FirstPacket);
    CHECK_EQ(tracker.observe(1, 11, 1, obs), mdfeed::Status::Ok);
    CHECK_EQ(obs.outcome, seq::SequenceOutcome::InOrder);
    CHECK_EQ(tracker.stats(1)->next_expected, mdfeed::SeqNum{12});
    CHECK_EQ(tracker.stats(2)->next_expected, mdfeed::SeqNum{901});
}

MDFEED_TEST(out_of_range_channel_is_rejected_not_undefined) {
    seq::SequenceTracker tracker(2);
    seq::SequenceObservation obs{};
    CHECK_EQ(tracker.observe(9, 1, 1, obs), mdfeed::Status::ChannelOutOfRange);
    CHECK(tracker.stats(9) == nullptr);
    CHECK_EQ(tracker.resynchronise(9, 1), mdfeed::Status::ChannelOutOfRange);
}

MDFEED_TEST(counters_account_for_every_packet) {
    seq::SequenceTracker tracker;
    (void)observe(tracker, 1, 1);
    (void)observe(tracker, 2, 1);
    (void)observe(tracker, 2, 1);   // duplicate
    (void)observe(tracker, 10, 1);  // gap
    const auto* stats = tracker.stats(kChannel);
    REQUIRE(stats != nullptr);
    CHECK_EQ(stats->packets, std::uint64_t{4});
    CHECK_EQ(stats->in_order + stats->duplicates + stats->gaps, stats->packets);
}

MDFEED_TEST_MAIN("sequence_tracker")
