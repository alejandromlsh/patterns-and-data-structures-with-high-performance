// =============================================================================
// mdfeed/pipeline/feed_handler.hpp
//
// PURPOSE
//   The one place where every other module is wired together, and the only place
//   that holds policy. It implements the inbound market-data segment end to end:
//
//     datagram -> packet validation -> sequence decision -> message decode
//              -> instrument mapping -> L3 book mutation -> publication
//
// RESPONSIBILITY BOUNDARY
//   Orchestration and policy: what to do about a duplicate, a gap, a malformed
//   packet, a book rejection, and when to publish. It contains no parsing logic, no
//   sequence arithmetic and no book algorithms — those live in their own modules and
//   are tested there.
//
//   OUT OF SCOPE, deliberately and permanently: matching, order entry, an OMS,
//   strategy logic, risk checks, and any outbound exchange gateway. This component
//   is a *consumer* of exchange-published state. It has no concept of "our order",
//   it cannot send anything to the venue, and it never decides that two orders
//   trade.
//
// OWNERSHIP
//   Owns: the sequence tracker, the recovery controller, the instrument map, one
//   OrderBook per instrument (as unique_ptr so book addresses stay stable as the
//   vector grows), the cached last-published top-of-book per instrument, and the
//   metrics.
//   Borrows (non-owning, must outlive the handler): the publisher, the clock, and
//   the optional recovery source. Passing them as references/pointers rather than
//   owning them keeps the handler testable and makes the wiring explicit in main().
//   The order-owner index maps an order ID to the dense index of the book that
//   holds it, because execute/cancel/delete messages identify the order but NOT the
//   instrument — a real property of compact incremental feeds and a detail that is
//   easy to miss until the second instrument appears.
//
// CONCURRENCY MODEL
//   Single-threaded: one handler per feed thread, and that thread owns every book
//   it touches. Cross-thread fan-out happens after publication, via copies. Sharding
//   by instrument across threads is the documented scaling path, and it works
//   precisely because a book belongs to exactly one thread.
//
// HOT-PATH STATUS
//   This is the hot path. Per datagram: one decode, one sequence comparison, one
//   virtual publisher call per event, no allocation, no locks, no exceptions.
//
// ALLOCATION BEHAVIOUR
//   Allocates only when a new instrument is defined (a book plus its pool) — i.e.
//   during start-of-day reference data, not during trading. Everything else is
//   preallocated.
//
// KEY INVARIANTS
//   * A packet is applied at most once. Duplicates are dropped before any mutation.
//   * While the feed is not Synchronised, NO incremental packet is applied. The
//     book is explicitly stale, downstream events carry stale=true, and the counter
//     `suppressed_packets` records exactly how much was skipped.
//   * A book mutation that fails leaves the book unchanged; the failure is counted
//     and, for the failures that imply local state is wrong (unknown order ID),
//     escalated to a stale/recovery condition rather than ignored.
//   * Publication happens only after a successful mutation.
//   * Exactly one of {applied, duplicate, gap, malformed, suppressed} is counted for
//     every live packet received. Recovery-path packets are counted separately.
//
// DESIGN ALTERNATIVES
//   * Applying messages through a virtual "book applier" interface so that an L2
//     book could be substituted: useful in production where different venues need
//     different book models; unnecessary indirection here.
//   * Buffering out-of-order packets rather than halting (see recovery_controller.hpp).
//   * Publishing depth on every event versus only on top-of-book change (chosen:
//     configurable, default depth-on-change) versus conflating on a timer, which is
//     what most downstream consumers actually want and which trades freshness for a
//     large reduction in downstream work.
// =============================================================================
#pragma once

#include <cstddef>
#include <memory>
#include <span>
#include <unordered_map>
#include <vector>

#include "mdfeed/book/order_book.hpp"
#include "mdfeed/core/clock.hpp"
#include "mdfeed/core/status.hpp"
#include "mdfeed/instrument/instrument_map.hpp"
#include "mdfeed/metrics/counters.hpp"
#include "mdfeed/protocol/decoder.hpp"
#include "mdfeed/publish/publisher.hpp"
#include "mdfeed/sequence/recovery_controller.hpp"
#include "mdfeed/sequence/sequence_tracker.hpp"
#include "mdfeed/transport/datagram_source.hpp"

namespace mdfeed::pipeline {

struct FeedHandlerConfig {
    ChannelId channel{1};
    std::size_t max_instruments{64};
    std::size_t orders_per_book{4096};
    std::size_t depth_levels{5};
    // Publish an aggregated depth snapshot whenever top-of-book changes. Turning
    // this off halves publication work for consumers that only need TOB.
    bool publish_depth_on_change{true};
    // Publish a BookUpdate notification for every applied message.
    bool publish_book_updates{true};
    // Treat an unknown order ID on execute/cancel/delete as evidence that local
    // state diverged, and mark the feed for recovery. Some venues legitimately send
    // events for orders that were never displayed, in which case this must be off —
    // exactly the kind of venue-specific question to ask before designing.
    bool escalate_unknown_order_to_recovery{true};
};

class FeedHandler {
public:
    // References: the handler does not own the publisher or the clock. They must
    // outlive it. This is stated in the signature rather than hidden behind a
    // shared_ptr, because shared ownership of a hot-path sink buys nothing but
    // atomic refcount traffic.
    FeedHandler(FeedHandlerConfig config, publish::MarketDataPublisher& publisher,
                const Clock& clock, sequence::RecoveryPolicy recovery_policy = {});

    // Optional: without a recovery source, a gap leaves the feed permanently
    // halted, which is the honest default rather than pretending to recover.
    void set_recovery_source(sequence::RecoverySource* source) noexcept {
        recovery_source_ = source;
    }

    // Processes one live datagram. `datagram` is a view into transport-owned memory
    // and must not be retained past this call — nothing in the handler does.
    [[nodiscard]] Status on_datagram(std::span<const std::byte> datagram,
                                     const transport::DatagramMetadata& meta) noexcept;

    // Drains a source until it has nothing more. Returns the number of datagrams
    // processed. Also drives recovery when the feed needs it, so a single call to
    // run() over a scripted source exercises the whole gap/recovery/resume cycle.
    [[nodiscard]] std::size_t run(transport::DatagramSource& source) noexcept;

    // Performs one recovery attempt: request, apply snapshot, stitch, apply replay.
    [[nodiscard]] Status perform_recovery() noexcept;

    // ---- observation --------------------------------------------------------
    [[nodiscard]] sequence::FeedState state() const noexcept { return recovery_.state(); }
    [[nodiscard]] bool book_trusted() const noexcept {
        return recovery_.state() == sequence::FeedState::Synchronised;
    }
    [[nodiscard]] const metrics::FeedMetrics& metrics() const noexcept { return metrics_; }
    [[nodiscard]] const sequence::SequenceTracker& tracker() const noexcept { return tracker_; }
    [[nodiscard]] const sequence::RecoveryController& recovery() const noexcept {
        return recovery_;
    }
    [[nodiscard]] const instrument::InstrumentMap& instruments() const noexcept {
        return instruments_;
    }
    // nullptr when the instrument was never defined. const: callers observe, they
    // do not mutate someone else's book.
    [[nodiscard]] const book::OrderBook* book(InstrumentId id) const noexcept;

    // Fills a caller-owned depth snapshot on demand (pull model), independent of
    // the push publication above.
    [[nodiscard]] Status query_depth(InstrumentId id, std::size_t levels,
                                     publish::DepthSnapshot& out) const noexcept;

private:
    struct BookSlot {
        std::unique_ptr<book::OrderBook> book;
        publish::TopOfBook last_top{};
        bool has_last_top{false};
    };

    [[nodiscard]] Status process_packet(std::span<const std::byte> datagram, bool recovery_phase,
                                        bool snapshot_phase) noexcept;
    [[nodiscard]] Status apply_messages(const protocol::PacketView& view, bool snapshot_phase,
                                        SeqNum packet_sequence) noexcept;
    [[nodiscard]] Status apply_message(const protocol::FeedMessage& msg, SeqNum sequence,
                                       bool snapshot_phase) noexcept;

    [[nodiscard]] Status define_instrument(const protocol::FeedMessage& msg) noexcept;
    [[nodiscard]] BookSlot* slot_for_instrument(InstrumentId id) noexcept;
    [[nodiscard]] BookSlot* slot_for_order(OrderId id) noexcept;

    void publish_after_mutation(BookSlot& slot, const protocol::FeedMessage& msg,
                                const book::MutationResult& result, publish::BookUpdateKind kind,
                                SeqNum sequence) noexcept;
    void note_book_error(Status s) noexcept;
    void mark_stale_and_publish(SeqNum sequence) noexcept;

    FeedHandlerConfig config_;
    publish::MarketDataPublisher& publisher_;
    const Clock& clock_;

    sequence::SequenceTracker tracker_;
    sequence::RecoveryController recovery_;
    instrument::InstrumentMap instruments_;
    sequence::RecoverySource* recovery_source_{nullptr};

    std::vector<BookSlot> books_;                             // indexed by dense index
    std::unordered_map<OrderId, std::uint32_t> order_owner_;  // order -> dense book index

    metrics::FeedMetrics metrics_{};
};

}  // namespace mdfeed::pipeline
