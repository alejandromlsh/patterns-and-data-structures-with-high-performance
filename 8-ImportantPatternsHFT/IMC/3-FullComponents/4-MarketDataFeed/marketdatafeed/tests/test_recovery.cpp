// =============================================================================
// tests/test_recovery.cpp
//
// PURPOSE
//   Cover the recovery state machine in isolation: gap detection, the halted book,
//   requesting a snapshot, the stitch point, success, retry, exhaustion and timeout.
//
// THE RULE THIS SUITE DEFENDS
//   An incremental L3 book MUST NOT silently continue after an unreconciled sequence
//   gap. The missing packets may have contained the add for an order that a later
//   execute references, or a delete for an order still resting locally. Applying
//   subsequent increments to that book produces state that is wrong in an unbounded,
//   unbounded-in-time way — and, worse, plausible-looking. A visibly stale book is
//   recoverable; a quietly wrong book is not.
//
//   So on a gap the controller leaves Synchronised, and everything that asks
//   "may I apply this increment?" gets `false` until the book has been rebuilt from an
//   authoritative snapshot and stitched back to the live stream.
//
// DETERMINISM
//   A ManualClock makes the timeout path a normal assertion instead of a sleep. No
//   sockets, no real recovery server: FakeRecoverySource plays back prepared packets.
// =============================================================================
#include "mdfeed/core/clock.hpp"
#include "mdfeed/protocol/packet_builder.hpp"
#include "mdfeed/sequence/recovery_controller.hpp"
#include "mdfeed/sequence/sequence_tracker.hpp"
#include "test_framework.hpp"

namespace sq = mdfeed::sequence;

namespace {

constexpr mdfeed::ChannelId kChannel = 1;

std::vector<std::byte> snapshot_packet(mdfeed::SeqNum seq, mdfeed::SeqNum last_sequence) {
    mdfeed::protocol::PacketBuilder builder(kChannel, 1);
    builder.reset(seq);
    (void)builder.add_order(0, 1001, 1, mdfeed::Side::Buy, 100, 10);
    (void)builder.add_snapshot_complete(0, 1, last_sequence);
    builder.finalize();
    return builder.to_vector();
}

}  // namespace

MDFEED_TEST(initial_state_does_not_trust_the_book) {
    // Before the first packet we have no idea what the book looks like. Starting in
    // "synchronised" would mean publishing an empty book as if it were real.
    const mdfeed::ManualClock clock;
    const sq::RecoveryController controller(clock);
    CHECK_EQ(controller.state(), sq::FeedState::Initialising);
    CHECK(!controller.should_apply_incremental());
    CHECK(!controller.needs_recovery());
}

MDFEED_TEST(first_packet_synchronises) {
    const mdfeed::ManualClock clock;
    sq::RecoveryController controller(clock);
    controller.on_first_packet();
    CHECK_EQ(controller.state(), sq::FeedState::Synchronised);
    CHECK(controller.should_apply_incremental());

    // Idempotent: a second call must not disturb a healthy or recovering feed.
    controller.on_first_packet();
    CHECK_EQ(controller.state(), sq::FeedState::Synchronised);
}

MDFEED_TEST(gap_halts_incremental_application) {
    const mdfeed::ManualClock clock;
    sq::RecoveryController controller(clock);
    controller.on_first_packet();
    controller.on_gap(/*expected=*/10, /*received=*/13, /*missing=*/3);

    CHECK_EQ(controller.state(), sq::FeedState::GapDetected);
    CHECK(!controller.should_apply_incremental());  // THE rule
    CHECK(controller.needs_recovery());
    CHECK_EQ(controller.gap_from(), mdfeed::SeqNum{10});
    CHECK_EQ(controller.stats().gaps_detected, std::uint64_t{1});
}

MDFEED_TEST(suppressed_packets_are_counted_not_hidden) {
    // Suppression is a visible, measurable condition: if this counter climbs, the
    // book on screen is stale and someone must know.
    const mdfeed::ManualClock clock;
    sq::RecoveryController controller(clock);
    controller.on_first_packet();
    controller.on_gap(10, 13, 3);
    for (int i = 0; i < 5; ++i) {
        controller.on_incremental_suppressed();
    }
    CHECK_EQ(controller.stats().packets_suppressed, std::uint64_t{5});
}

MDFEED_TEST(happy_path_recovery_restores_trust) {
    mdfeed::ManualClock clock;
    sq::RecoveryController controller(clock);
    sq::FakeRecoverySource source;
    source.push(snapshot_packet(/*seq=*/20, /*last_sequence=*/12));

    controller.on_first_packet();
    controller.on_gap(10, 13, 3);
    CHECK_EQ(controller.begin_recovery(source, kChannel), mdfeed::Status::Ok);
    CHECK_EQ(controller.state(), sq::FeedState::Recovering);
    CHECK(!controller.should_apply_incremental());  // still not trusted mid-recovery
    CHECK_EQ(source.requests(), std::uint32_t{1});
    // The request starts from the FIRST missing sequence, not from the packet that
    // exposed the gap: everything from `expected` onwards is unknown to us.
    CHECK_EQ(source.last_requested_from(), mdfeed::SeqNum{10});

    controller.on_snapshot_complete(/*last_sequence=*/12);
    CHECK(controller.has_stitch_point());
    CHECK_EQ(controller.stitch_sequence(), mdfeed::SeqNum{12});

    controller.on_recovery_complete();
    CHECK_EQ(controller.state(), sq::FeedState::Synchronised);
    CHECK(controller.should_apply_incremental());
    CHECK_EQ(controller.attempts(), std::uint32_t{0});  // budget reset on success
    CHECK_EQ(controller.stats().recoveries_succeeded, std::uint64_t{1});
    CHECK_EQ(controller.stats().recoveries_failed, std::uint64_t{0});
}

MDFEED_TEST(recovery_cannot_start_without_a_gap) {
    // Guarding this prevents a stray retry timer from tearing down a healthy feed.
    const mdfeed::ManualClock clock;
    sq::RecoveryController controller(clock);
    sq::FakeRecoverySource source;
    controller.on_first_packet();
    CHECK_EQ(controller.begin_recovery(source, kChannel), mdfeed::Status::RecoveryInProgress);
    CHECK_EQ(source.requests(), std::uint32_t{0});
    CHECK_EQ(controller.state(), sq::FeedState::Synchronised);
}

MDFEED_TEST(unavailable_recovery_source_keeps_the_gap_state_for_retry) {
    // If the recovery server refuses the connection we must NOT fall into a state
    // where increments resume. Staying in GapDetected keeps the book halted and the
    // retry path open.
    const mdfeed::ManualClock clock;
    sq::RecoveryController controller(clock);
    sq::FakeRecoverySource source;
    source.set_available(false);

    controller.on_first_packet();
    controller.on_gap(10, 13, 3);
    CHECK_EQ(controller.begin_recovery(source, kChannel), mdfeed::Status::RecoveryUnavailable);
    CHECK_EQ(controller.state(), sq::FeedState::GapDetected);
    CHECK(!controller.should_apply_incremental());
    CHECK_EQ(controller.attempts(), std::uint32_t{1});  // the attempt was spent

    // Once the server comes back, the retry succeeds.
    source.set_available(true);
    CHECK_EQ(controller.begin_recovery(source, kChannel), mdfeed::Status::Ok);
    CHECK_EQ(controller.state(), sq::FeedState::Recovering);
}

MDFEED_TEST(attempts_are_bounded_and_exhaustion_is_terminal) {
    // Retrying forever turns one bad afternoon into an infinite request loop against
    // the venue's recovery service. Failed is a deliberate dead end: operational
    // intervention (or a full restart) is the correct response.
    const mdfeed::ManualClock clock;
    sq::RecoveryController controller(clock, sq::RecoveryPolicy{/*max_attempts=*/2,
                                                               /*attempt_timeout_nanos=*/1000});
    sq::FakeRecoverySource source;
    controller.on_first_packet();
    controller.on_gap(10, 13, 3);

    CHECK_EQ(controller.begin_recovery(source, kChannel), mdfeed::Status::Ok);
    controller.on_recovery_failed();
    CHECK_EQ(controller.state(), sq::FeedState::GapDetected);  // retry allowed

    CHECK_EQ(controller.begin_recovery(source, kChannel), mdfeed::Status::Ok);
    controller.on_recovery_failed();  // second failure exhausts the budget
    CHECK_EQ(controller.state(), sq::FeedState::Failed);
    CHECK(!controller.should_apply_incremental());
    CHECK(!controller.needs_recovery());
    CHECK_EQ(controller.stats().recoveries_failed, std::uint64_t{1});

    // A further attempt is refused rather than silently retried.
    CHECK_EQ(controller.begin_recovery(source, kChannel), mdfeed::Status::RecoveryInProgress);
}

MDFEED_TEST(recovery_attempt_times_out_deterministically) {
    // A recovery attempt that never finishes looks exactly like a hung feed handler.
    // A manual clock turns the timeout into an assertion instead of a sleep.
    mdfeed::ManualClock clock;
    sq::RecoveryController controller(clock, sq::RecoveryPolicy{/*max_attempts=*/3,
                                                               /*attempt_timeout_nanos=*/1'000'000});
    sq::FakeRecoverySource source;
    controller.on_first_packet();
    controller.on_gap(10, 13, 3);
    CHECK_EQ(controller.begin_recovery(source, kChannel), mdfeed::Status::Ok);

    clock.advance(999'999);
    CHECK(!controller.attempt_timed_out());  // still inside the budget
    CHECK_EQ(controller.state(), sq::FeedState::Recovering);

    clock.advance(2);
    CHECK(controller.attempt_timed_out());
    CHECK_EQ(controller.stats().timeouts, std::uint64_t{1});
    CHECK_EQ(controller.state(), sq::FeedState::GapDetected);  // attempts remain
    CHECK(!controller.should_apply_incremental());
}

MDFEED_TEST(timeout_only_applies_while_recovering) {
    mdfeed::ManualClock clock;
    sq::RecoveryController controller(clock, sq::RecoveryPolicy{3, 1});
    controller.on_first_packet();
    clock.advance(1'000'000);
    CHECK(!controller.attempt_timed_out());  // Synchronised, nothing to time out
    CHECK_EQ(controller.stats().timeouts, std::uint64_t{0});
}

MDFEED_TEST(a_gap_seen_during_recovery_does_not_restart_the_attempt) {
    // The live multicast keeps flowing while recovery runs, so the same hole is
    // re-reported on every packet. Restarting recovery each time would guarantee it
    // never completes — a livelock that looks like a slow recovery server.
    const mdfeed::ManualClock clock;
    sq::RecoveryController controller(clock);
    sq::FakeRecoverySource source;
    controller.on_first_packet();
    controller.on_gap(10, 13, 3);
    CHECK_EQ(controller.begin_recovery(source, kChannel), mdfeed::Status::Ok);

    controller.on_gap(10, 14, 4);
    controller.on_gap(10, 15, 5);
    CHECK_EQ(controller.state(), sq::FeedState::Recovering);
    CHECK_EQ(controller.stats().gaps_detected, std::uint64_t{1});  // still one event
    CHECK_EQ(controller.attempts(), std::uint32_t{1});
}

MDFEED_TEST(stitching_resynchronises_the_tracker_to_the_snapshot_point) {
    // The stitch is the whole point of snapshot recovery: the snapshot says "I am
    // complete as of sequence N", so the next incremental we may apply is N+1.
    // Everything the recovery channel replayed up to N has already been applied.
    sq::SequenceTracker tracker;
    sq::SequenceObservation obs{};

    // NOTE ON THE CONVENTION: observe() returns Status::Ok whenever it could form a
    // verdict; the verdict itself lives in `obs.outcome`. A gap is not an error in the
    // "the call failed" sense — it is information the caller must act on.
    //
    // Live stream up to 9, then a jump to 13 (10..12 lost).
    for (mdfeed::SeqNum seq = 1; seq <= 9; ++seq) {
        CHECK_EQ(tracker.observe(kChannel, seq, 1, obs), mdfeed::Status::Ok);
        CHECK_EQ(obs.outcome, (seq == 1) ? sq::SequenceOutcome::FirstPacket
                                         : sq::SequenceOutcome::InOrder);
    }
    CHECK_EQ(tracker.observe(kChannel, 13, 1, obs), mdfeed::Status::Ok);
    CHECK_EQ(obs.outcome, sq::SequenceOutcome::Gap);
    CHECK_EQ(obs.expected, mdfeed::SeqNum{10});
    CHECK_EQ(obs.missing, std::uint64_t{3});

    // Snapshot complete as of 12 -> next expected is 13, which is exactly the packet
    // that exposed the gap, so no live data is skipped.
    CHECK_EQ(tracker.resynchronise(kChannel, /*next=*/13), mdfeed::Status::Ok);
    CHECK_EQ(tracker.observe(kChannel, 13, 1, obs), mdfeed::Status::Ok);
    CHECK_EQ(obs.outcome, sq::SequenceOutcome::InOrder);
    CHECK_EQ(tracker.observe(kChannel, 14, 1, obs), mdfeed::Status::Ok);
    CHECK_EQ(obs.outcome, sq::SequenceOutcome::InOrder);
    CHECK_EQ(tracker.stats(kChannel)->gaps, std::uint64_t{1});
}

MDFEED_TEST(replayed_packets_before_the_stitch_point_are_duplicates_not_reapplied) {
    // Snapshot and replay overlap by design: the venue cannot cut the snapshot exactly
    // at a packet boundary for every consumer. The tracker's duplicate detection is
    // what makes the overlap harmless — this is why "no double-apply" is a sequence
    // concern and not something the book has to defend against on its own.
    sq::SequenceTracker tracker;
    sq::SequenceObservation obs{};
    CHECK_EQ(tracker.resynchronise(kChannel, /*next=*/13), mdfeed::Status::Ok);  // rebuilt as of 12

    CHECK_EQ(tracker.observe(kChannel, 11, 1, obs), mdfeed::Status::Ok);
    CHECK_EQ(obs.outcome, sq::SequenceOutcome::Duplicate);
    CHECK_EQ(tracker.observe(kChannel, 12, 1, obs), mdfeed::Status::Ok);
    CHECK_EQ(obs.outcome, sq::SequenceOutcome::Duplicate);
    CHECK_EQ(tracker.observe(kChannel, 13, 1, obs), mdfeed::Status::Ok);
    CHECK_EQ(obs.outcome, sq::SequenceOutcome::InOrder);
}

MDFEED_TEST(fake_recovery_source_plays_back_packets_then_ends) {
    // The fake is the reason none of this needs a socket: it is the same interface a
    // real TCP replay client implements, with a deterministic script behind it.
    sq::FakeRecoverySource source;
    source.push(snapshot_packet(20, 12));
    source.push(snapshot_packet(21, 12));

    CHECK_EQ(source.request(kChannel, 10), mdfeed::Status::Ok);
    std::span<const std::byte> packet{};
    CHECK(source.next(packet));
    CHECK(!packet.empty());
    CHECK(source.next(packet));
    CHECK(!source.next(packet));  // end of the scripted session
    source.close();
}

MDFEED_TEST_MAIN("recovery")
