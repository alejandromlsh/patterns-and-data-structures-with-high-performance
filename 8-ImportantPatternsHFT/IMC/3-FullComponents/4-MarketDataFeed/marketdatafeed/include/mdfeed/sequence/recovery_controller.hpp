// =============================================================================
// mdfeed/sequence/recovery_controller.hpp
//
// PURPOSE
//   The explicit state machine that answers one question at every instant:
//   "is my local book currently trustworthy?" It also defines the recovery source
//   interface (snapshot + replay) and a deterministic fake implementation of it.
//
// RESPONSIBILITY BOUNDARY
//   State and policy: which transitions are legal, how many attempts are allowed,
//   when a recovery attempt has timed out, and whether incremental packets may be
//   applied right now. It does not decode, does not touch the book, and does not
//   perform I/O — the pipeline drives it and feeds it events.
//
// OWNERSHIP
//   Holds a non-owning reference to a Clock and a non-owning pointer to a
//   RecoverySource. Both must outlive the controller; in practice all three are
//   owned by the same scope (main() or a test body). The fake source owns the
//   datagrams it serves.
//
// CONCURRENCY MODEL
//   Owned by the feed thread. In production the *fetching* of snapshot/replay data
//   belongs on a separate thread (it does blocking TCP I/O); that thread hands
//   completed buffers to the feed thread through a queue, and only the feed thread
//   touches this state machine. Never do recovery I/O inline on the live path.
//
// HOT-PATH STATUS
//   `should_apply_incremental()` is on the hot path and is a single comparison.
//   Everything else runs only when something has already gone wrong.
//
// ALLOCATION BEHAVIOUR
//   None in the controller.
//
// KEY INVARIANTS
//   * THE CENTRAL RULE OF THIS PROJECT: after an unreconciled sequence gap, an
//     incremental L3 book must not continue to be updated. A book that keeps
//     applying deltas across a hole silently reports prices that never existed,
//     and nothing downstream can detect it. Halt, mark the book stale, recover,
//     and only then resume.
//   * Legal transitions:
//       Initialising    -> Synchronised            (first acceptable packet)
//       Synchronised    -> GapDetected             (tracker reported a gap)
//       GapDetected     -> Recovering              (recovery requested)
//       Recovering      -> Synchronised            (snapshot stitched + replayed)
//       Recovering      -> GapDetected             (attempt failed, retry left)
//       Recovering      -> Failed                  (attempts exhausted/timeout)
//       any             -> GapDetected             (new gap while synchronised)
//   * In GapDetected, Recovering and Failed, should_apply_incremental() is false.
//   * Snapshot stitching: a snapshot declares the last incremental sequence it
//     already contains. Resume the incremental stream at that value + 1. Any
//     incremental packet at or below it is a duplicate with respect to the
//     snapshot and must be discarded, or quantities are double-counted.
//
// DESIGN ALTERNATIVES
//   * Reorder-buffer recovery (hold packets after the hole, apply once filled):
//     avoids a full snapshot for a single-packet loss, which is by far the common
//     case, so a production handler usually does this first and falls back to
//     snapshot recovery. Not implemented here: it needs a bounded buffer, a timer
//     and careful duplicate handling, none of which is interview-sized.
//   * Retransmission request over UDP to a dedicated port: venue-specific, needs
//     its own request/response/timeout protocol.
//   * Switching to the B feed instead of recovering: often the cheapest fix, and
//     it costs nothing here because duplicate suppression already handles the
//     merge; the limitation is correlated loss (both feeds cross the same switch).
//   * Restarting the process to recover: what a surprising number of systems
//     actually do. Fine for a slow feed, unacceptable when the book must be back
//     within microseconds.
//
//   The exact mechanism is venue-specific: some venues publish periodic snapshots
//   on a separate multicast group, some expose a TCP replay service with a
//   sequence range, some require a full re-login. This project models the shape
//   (request -> snapshot -> stitch -> replay -> resume) rather than any real one.
// =============================================================================
#pragma once

#include <cstddef>
#include <span>
#include <vector>

#include "mdfeed/core/clock.hpp"
#include "mdfeed/core/status.hpp"
#include "mdfeed/core/types.hpp"

namespace mdfeed::sequence {

enum class FeedState : std::uint8_t {
    Initialising,
    Synchronised,
    GapDetected,
    Recovering,
    Failed,
};

[[nodiscard]] constexpr const char* to_string(FeedState s) noexcept {
    switch (s) {
        case FeedState::Initialising: return "Initialising";
        case FeedState::Synchronised: return "Synchronised";
        case FeedState::GapDetected: return "GapDetected";
        case FeedState::Recovering: return "Recovering";
        case FeedState::Failed: return "Failed";
    }
    return "Unknown";
}

// Supplies recovery data as complete MDF/1 packets. A real implementation would
// sit on a TCP connection and use transport::StreamFramer; the fake below serves
// pre-built packets so recovery is testable without a network.
class RecoverySource {
public:
    RecoverySource() = default;
    RecoverySource(const RecoverySource&) = delete;
    RecoverySource& operator=(const RecoverySource&) = delete;
    virtual ~RecoverySource() = default;

    // Opens a recovery session covering everything from `from_sequence` onwards.
    [[nodiscard]] virtual Status request(ChannelId channel, SeqNum from_sequence) noexcept = 0;

    // Next recovery packet. Returned span is owned by the source and is valid
    // until the following call — same contract as DatagramSource, for the same
    // reason. Returns false when the session has delivered everything it has.
    [[nodiscard]] virtual bool next(std::span<const std::byte>& out) noexcept = 0;

    virtual void close() noexcept {}
};

// Deterministic recovery source: a scripted list of packets per session.
class FakeRecoverySource final : public RecoverySource {
public:
    // Queue a packet that the source will serve during recovery, in order.
    void push(std::span<const std::byte> packet) { packets_.emplace_back(packet.begin(), packet.end()); }

    // Make the next `request()` fail, to exercise the Failed transition.
    void set_available(bool available) noexcept { available_ = available; }

    [[nodiscard]] Status request(ChannelId channel, SeqNum from_sequence) noexcept override {
        (void)channel;
        last_requested_from_ = from_sequence;
        ++requests_;
        if (!available_) {
            return Status::RecoveryUnavailable;
        }
        cursor_ = 0;
        return Status::Ok;
    }

    [[nodiscard]] bool next(std::span<const std::byte>& out) noexcept override {
        if (cursor_ >= packets_.size()) {
            return false;
        }
        const std::vector<std::byte>& p = packets_[cursor_++];
        out = std::span<const std::byte>(p.data(), p.size());
        return true;
    }

    [[nodiscard]] std::uint32_t requests() const noexcept { return requests_; }
    [[nodiscard]] SeqNum last_requested_from() const noexcept { return last_requested_from_; }
    void clear() noexcept {
        packets_.clear();
        cursor_ = 0;
    }

private:
    std::vector<std::vector<std::byte>> packets_;
    std::size_t cursor_{0};
    std::uint32_t requests_{0};
    SeqNum last_requested_from_{0};
    bool available_{true};
};

struct RecoveryPolicy {
    std::uint32_t max_attempts{3};
    // Wall-clock budget for one attempt. Bounded by construction: an unbounded
    // recovery attempt is indistinguishable from a hung feed handler.
    Timestamp attempt_timeout_nanos{50'000'000};  // 50 ms
};

struct RecoveryStats {
    std::uint64_t gaps_detected{0};
    std::uint64_t recoveries_started{0};
    std::uint64_t recoveries_succeeded{0};
    std::uint64_t recoveries_failed{0};
    std::uint64_t timeouts{0};
    std::uint64_t packets_suppressed{0};  // dropped because the book was not trusted
};

class RecoveryController {
public:
    // `clock` is stored by reference: the controller does not own time. It is a
    // const reference because reading the clock does not mutate it.
    RecoveryController(const Clock& clock, RecoveryPolicy policy = {}) noexcept
        : clock_(clock), policy_(policy) {}

    [[nodiscard]] FeedState state() const noexcept { return state_; }

    // The hot-path question. One comparison; no branchy policy logic inline.
    [[nodiscard]] bool should_apply_incremental() const noexcept {
        return state_ == FeedState::Synchronised;
    }

    [[nodiscard]] bool needs_recovery() const noexcept { return state_ == FeedState::GapDetected; }

    void on_first_packet() noexcept;
    void on_gap(SeqNum expected, SeqNum received, std::uint64_t missing) noexcept;
    void on_incremental_suppressed() noexcept { ++stats_.packets_suppressed; }

    // Returns Status::Ok when a recovery session was opened successfully.
    [[nodiscard]] Status begin_recovery(RecoverySource& source, ChannelId channel) noexcept;

    // Called when a snapshot has been applied and declared its stitch point.
    void on_snapshot_complete(SeqNum last_sequence) noexcept;

    // Called when the recovery session has delivered everything and the book is
    // believed consistent again.
    void on_recovery_complete() noexcept;

    void on_recovery_failed() noexcept;

    // True when the current attempt has exceeded its time budget.
    [[nodiscard]] bool attempt_timed_out() noexcept;

    [[nodiscard]] SeqNum stitch_sequence() const noexcept { return stitch_sequence_; }
    [[nodiscard]] bool has_stitch_point() const noexcept { return has_stitch_point_; }
    [[nodiscard]] SeqNum gap_from() const noexcept { return gap_from_; }
    [[nodiscard]] std::uint32_t attempts() const noexcept { return attempts_; }
    [[nodiscard]] const RecoveryStats& stats() const noexcept { return stats_; }

private:
    const Clock& clock_;
    RecoveryPolicy policy_;
    FeedState state_{FeedState::Initialising};
    RecoveryStats stats_{};
    SeqNum gap_from_{0};
    SeqNum gap_to_{0};
    SeqNum stitch_sequence_{0};
    bool has_stitch_point_{false};
    std::uint32_t attempts_{0};
    Timestamp attempt_started_{0};
};

}  // namespace mdfeed::sequence
