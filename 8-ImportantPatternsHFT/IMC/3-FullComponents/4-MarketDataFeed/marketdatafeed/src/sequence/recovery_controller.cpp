// =============================================================================
// mdfeed/src/sequence/recovery_controller.cpp — see header for the contract.
// =============================================================================
#include "mdfeed/sequence/recovery_controller.hpp"

namespace mdfeed::sequence {

void RecoveryController::on_first_packet() noexcept {
    if (state_ == FeedState::Initialising) {
        state_ = FeedState::Synchronised;
    }
}

void RecoveryController::on_gap(SeqNum expected, SeqNum received, std::uint64_t missing) noexcept {
    (void)missing;
    // A gap discovered while already recovering does not reset the attempt: the
    // live feed keeps flowing during recovery and will keep reporting the same
    // hole until the stitch completes.
    if (state_ == FeedState::Recovering) {
        return;
    }
    ++stats_.gaps_detected;
    gap_from_ = expected;
    gap_to_ = received;
    state_ = FeedState::GapDetected;
}

Status RecoveryController::begin_recovery(RecoverySource& source, ChannelId channel) noexcept {
    if (state_ != FeedState::GapDetected) {
        return Status::RecoveryInProgress;
    }
    if (attempts_ >= policy_.max_attempts) {
        state_ = FeedState::Failed;
        ++stats_.recoveries_failed;
        return Status::RecoveryFailed;
    }

    ++attempts_;
    ++stats_.recoveries_started;
    attempt_started_ = clock_.now_nanos();
    has_stitch_point_ = false;

    const Status s = source.request(channel, gap_from_);
    if (!ok(s)) {
        // Stay in GapDetected so a retry is possible; the book remains halted.
        return s;
    }
    state_ = FeedState::Recovering;
    return Status::Ok;
}

void RecoveryController::on_snapshot_complete(SeqNum last_sequence) noexcept {
    stitch_sequence_ = last_sequence;
    has_stitch_point_ = true;
}

void RecoveryController::on_recovery_complete() noexcept {
    state_ = FeedState::Synchronised;
    attempts_ = 0;
    ++stats_.recoveries_succeeded;
}

void RecoveryController::on_recovery_failed() noexcept {
    if (attempts_ >= policy_.max_attempts) {
        state_ = FeedState::Failed;
        ++stats_.recoveries_failed;
        return;
    }
    // Retry is permitted: fall back to the gap state, book still halted.
    state_ = FeedState::GapDetected;
}

bool RecoveryController::attempt_timed_out() noexcept {
    if (state_ != FeedState::Recovering) {
        return false;
    }
    if (clock_.now_nanos() - attempt_started_ < policy_.attempt_timeout_nanos) {
        return false;
    }
    ++stats_.timeouts;
    on_recovery_failed();
    return true;
}

}  // namespace mdfeed::sequence
