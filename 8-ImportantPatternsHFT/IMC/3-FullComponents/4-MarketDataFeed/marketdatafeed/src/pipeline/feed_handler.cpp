// =============================================================================
// mdfeed/src/pipeline/feed_handler.cpp
//
// PURPOSE
//   Implementation of the inbound market-data pipeline. See
//   include/mdfeed/pipeline/feed_handler.hpp for the contract and the scope
//   boundaries (in particular: this is not a matching engine).
//
// CONTROL-FLOW SUMMARY (the thing to be able to draw on a whiteboard)
//   on_datagram
//     -> decode_packet                (reject malformed, count, return)
//     -> tracker.observe              (FirstPacket | InOrder | Duplicate | Gap)
//          Duplicate -> drop, count
//          Gap       -> halt: mark books stale, hand control to recovery
//     -> gate on recovery state       (suppress everything while untrusted)
//     -> apply_messages               (per message: map instrument, mutate book)
//     -> publish                      (top-of-book on change, depth, notification)
// =============================================================================
#include "mdfeed/pipeline/feed_handler.hpp"

#include <algorithm>

namespace mdfeed::pipeline {
namespace {

[[nodiscard]] bool top_differs(const publish::TopOfBook& a, const publish::TopOfBook& b) noexcept {
    return a.has_bid != b.has_bid || a.has_ask != b.has_ask || a.bid_price != b.bid_price ||
           a.bid_quantity != b.bid_quantity || a.bid_orders != b.bid_orders ||
           a.ask_price != b.ask_price || a.ask_quantity != b.ask_quantity ||
           a.ask_orders != b.ask_orders || a.stale != b.stale;
}

}  // namespace

FeedHandler::FeedHandler(FeedHandlerConfig config, publish::MarketDataPublisher& publisher,
                         const Clock& clock, sequence::RecoveryPolicy recovery_policy)
    : config_(config),
      publisher_(publisher),
      clock_(clock),
      tracker_(8),
      recovery_(clock, recovery_policy),
      instruments_(config.max_instruments) {
    books_.reserve(config_.max_instruments);
    order_owner_.reserve(config_.orders_per_book * 2);
}

Status FeedHandler::on_datagram(std::span<const std::byte> datagram,
                                const transport::DatagramMetadata& meta) noexcept {
    (void)meta;  // receive timestamp is used for latency in the adapter/demo layer
    const Timestamp t0 = clock_.now_nanos();
    ++metrics_.packets_received;

    const Status s = process_packet(datagram, /*recovery_phase=*/false, /*snapshot_phase=*/false);

    const Timestamp elapsed = clock_.now_nanos() - t0;
    if (elapsed >= 0) {
        const auto ns = static_cast<std::uint64_t>(elapsed);
        metrics_.process_latency_ns_sum += ns;
        ++metrics_.process_latency_samples;
        metrics_.process_latency_ns_max = std::max(metrics_.process_latency_ns_max, ns);
    }
    return s;
}

std::size_t FeedHandler::run(transport::DatagramSource& source) noexcept {
    std::size_t processed = 0;
    std::span<const std::byte> datagram{};
    transport::DatagramMetadata meta{};
    while (source.next(datagram, meta)) {
        (void)on_datagram(datagram, meta);
        ++processed;
        // Recovery is driven from the same loop for determinism. In production the
        // TCP fetch belongs on its own thread; the *decision* still belongs here.
        if (recovery_.needs_recovery() && recovery_source_ != nullptr) {
            (void)perform_recovery();
        }
    }
    return processed;
}

Status FeedHandler::process_packet(std::span<const std::byte> datagram, bool recovery_phase,
                                  bool snapshot_phase) noexcept {
    protocol::PacketView view{};
    Status s = protocol::decode_packet(datagram, view);
    if (!ok(s)) {
        if (!recovery_phase) {
            ++metrics_.malformed_packets;
        }
        return s;
    }

    // Prescan the message headers BEFORE anything mutates the book. Two things depend
    // on it: packet application is all-or-nothing (a bad count can no longer leave a
    // half-applied packet behind), and the sequence arithmetic below trusts
    // message_count, which the prescan has now verified against the payload.
    s = protocol::validate_payload(view.payload, view.header.message_count);
    if (!ok(s)) {
        if (!recovery_phase) {
            ++metrics_.malformed_packets;
        }
        return s;
    }

    if (snapshot_phase) {
        // Snapshot content is authoritative state, not part of the incremental
        // sequence space, so it bypasses the tracker entirely. The stitch point
        // arrives inside it as a SnapshotComplete message.
        ++metrics_.snapshot_packets_applied;
        return apply_messages(view, /*snapshot_phase=*/true, view.header.sequence);
    }

    // While the feed is halted (gap detected, recovering, or failed) live packets are
    // dropped *before* the tracker sees them. Two reasons: (1) the tracker's
    // expectation is about to be rewritten by resynchronise() at the stitch point, so
    // updating it now is pointless; (2) it keeps the accounting honest — one gap event
    // for the hole, and a suppression count for everything skipped while halted,
    // instead of a new "gap" for every packet that arrives during the outage.
    if (!recovery_phase && !recovery_.should_apply_incremental() &&
        recovery_.state() != sequence::FeedState::Initialising) {
        ++metrics_.suppressed_packets;
        recovery_.on_incremental_suppressed();
        return Status::NotSynchronised;
    }

    sequence::SequenceObservation obs{};
    s = tracker_.observe(view.header.channel, view.header.sequence, view.header.message_count, obs);
    if (!ok(s)) {
        if (!recovery_phase) {
            ++metrics_.malformed_packets;
        }
        return s;
    }

    switch (obs.outcome) {
        case sequence::SequenceOutcome::FirstPacket:
            recovery_.on_first_packet();
            break;
        case sequence::SequenceOutcome::InOrder:
            break;
        case sequence::SequenceOutcome::Duplicate:
            // Dropping duplicates is a CORRECTNESS requirement, not an
            // optimisation: applying an add twice inflates a price level, and
            // applying an execute twice underflows an order.
            ++metrics_.duplicate_packets;
            return Status::DuplicatePacket;
        case sequence::SequenceOutcome::Gap:
            ++metrics_.gap_events;
            metrics_.missing_packets_total += obs.missing;
            recovery_.on_gap(obs.expected, obs.received, obs.missing);
            // THE central rule: stop applying increments. A book that keeps
            // applying deltas across a hole publishes fiction.
            mark_stale_and_publish(obs.expected);
            return Status::SequenceGap;
    }

    if (recovery_phase) {
        ++metrics_.replay_packets_applied;
    } else {
        ++metrics_.packets_applied;
    }
    return apply_messages(view, /*snapshot_phase=*/false, view.header.sequence);
}

Status FeedHandler::apply_messages(const protocol::PacketView& view, bool snapshot_phase,
                                   SeqNum packet_sequence) noexcept {
    protocol::MessageCursor cursor(view.payload, view.header.message_count);
    protocol::FeedMessage msg{};

    while (cursor.has_next()) {
        const Status s = cursor.next(msg);
        if (s == Status::UnknownMessageType) {
            ++metrics_.unknown_messages;  // skipped by declared length; keep going
            continue;
        }
        if (!ok(s)) {
            // Framing is broken: byte positions after this point are meaningless,
            // so abandon the rest of the packet rather than guess.
            ++metrics_.malformed_messages;
            return s;
        }
        ++metrics_.messages_decoded;
        if (ok(apply_message(msg, packet_sequence, snapshot_phase))) {
            ++metrics_.messages_applied;
        }
    }

    const Status f = cursor.finish();
    if (!ok(f)) {
        ++metrics_.malformed_messages;
    }
    return f;
}

Status FeedHandler::apply_message(const protocol::FeedMessage& msg, SeqNum sequence,
                                  bool snapshot_phase) noexcept {
    using protocol::MessageType;

    switch (msg.type) {
        case MessageType::InstrumentDefinition:
            return define_instrument(msg);

        case MessageType::AddOrder:
        case MessageType::AddOrderWithParticipant: {
            BookSlot* slot = slot_for_instrument(msg.instrument);
            if (slot == nullptr) {
                // An order for an instrument we were never told about. Counting it
                // matters: it usually means we joined the feed after the definitions
                // and need a snapshot, not that the venue is wrong.
                ++metrics_.book_errors;
                return Status::UnknownInstrument;
            }
            book::MutationResult r{};
            const Status s = slot->book->add_order(msg.order_id, msg.side, msg.price,
                                                   msg.quantity, r);
            if (!ok(s)) {
                note_book_error(s);
                return s;
            }
            std::uint32_t dense = 0;
            (void)instruments_.dense_index(msg.instrument, dense);
            order_owner_[msg.order_id] = dense;
            publish_after_mutation(*slot, msg, r, publish::BookUpdateKind::OrderAdded, sequence);
            return Status::Ok;
        }

        case MessageType::ExecuteOrder:
        case MessageType::ExecuteOrderWithPrice: {
            // Execution messages identify the ORDER, not the instrument. The
            // order-owner index is what makes them applicable at all once more than
            // one instrument is in play.
            BookSlot* slot = slot_for_order(msg.order_id);
            if (slot == nullptr) {
                note_book_error(Status::UnknownOrderId);
                return Status::UnknownOrderId;
            }
            book::MutationResult r{};
            const Status s = slot->book->execute_order(msg.order_id, msg.executed_quantity, r);
            if (!ok(s)) {
                note_book_error(s);
                return s;
            }
            if (r.order_removed) {
                order_owner_.erase(msg.order_id);
            }
            publish_after_mutation(*slot, msg, r, publish::BookUpdateKind::OrderExecuted, sequence);
            return Status::Ok;
        }

        case MessageType::CancelOrder: {
            BookSlot* slot = slot_for_order(msg.order_id);
            if (slot == nullptr) {
                note_book_error(Status::UnknownOrderId);
                return Status::UnknownOrderId;
            }
            book::MutationResult r{};
            const Status s = slot->book->cancel_order(msg.order_id, msg.cancelled_quantity, r);
            if (!ok(s)) {
                note_book_error(s);
                return s;
            }
            if (r.order_removed) {
                order_owner_.erase(msg.order_id);
            }
            publish_after_mutation(*slot, msg, r, publish::BookUpdateKind::OrderCancelled,
                                   sequence);
            return Status::Ok;
        }

        case MessageType::DeleteOrder: {
            BookSlot* slot = slot_for_order(msg.order_id);
            if (slot == nullptr) {
                note_book_error(Status::UnknownOrderId);
                return Status::UnknownOrderId;
            }
            book::MutationResult r{};
            const Status s = slot->book->delete_order(msg.order_id, r);
            if (!ok(s)) {
                note_book_error(s);
                return s;
            }
            order_owner_.erase(msg.order_id);
            publish_after_mutation(*slot, msg, r, publish::BookUpdateKind::OrderDeleted, sequence);
            return Status::Ok;
        }

        case MessageType::ReplaceOrder: {
            BookSlot* slot = slot_for_order(msg.order_id);
            if (slot == nullptr) {
                note_book_error(Status::UnknownOrderId);
                return Status::UnknownOrderId;
            }
            book::MutationResult r{};
            const Status s = slot->book->replace_order(msg.order_id, msg.new_order_id, msg.price,
                                                        msg.quantity, r);
            if (!ok(s)) {
                note_book_error(s);
                return s;
            }
            std::uint32_t dense = 0;
            (void)instruments_.dense_index(slot->book->instrument(), dense);
            order_owner_.erase(msg.order_id);
            order_owner_[msg.new_order_id] = dense;
            publish_after_mutation(*slot, msg, r, publish::BookUpdateKind::OrderReplaced, sequence);
            return Status::Ok;
        }

        case MessageType::Trade: {
            // A trade print does not modify the book: the corresponding book effect
            // arrives as execute/delete messages. Double-applying it is a classic
            // way to make displayed depth disappear twice.
            ++metrics_.trades_observed;
            if (config_.publish_book_updates) {
                publish::BookUpdate u{};
                u.kind = publish::BookUpdateKind::Trade;
                u.instrument = msg.instrument;
                u.sequence = sequence;
                u.exchange_timestamp = msg.exchange_timestamp;
                u.price = msg.price;
                u.quantity = msg.quantity;
                publisher_.on_book_update(u);
                ++metrics_.book_updates_published;
            }
            return Status::Ok;
        }

        case MessageType::SystemStatus:
            return instruments_.set_state(msg.instrument, msg.state);

        case MessageType::SnapshotComplete:
            // Only meaningful inside a recovery snapshot. Seeing it on the live feed
            // is harmless and ignored.
            if (snapshot_phase) {
                recovery_.on_snapshot_complete(msg.snapshot_last_sequence);
            }
            return Status::Ok;
    }
    return Status::UnknownMessageType;
}

Status FeedHandler::define_instrument(const protocol::FeedMessage& msg) noexcept {
    const Status s = instruments_.define(msg);
    if (!ok(s)) {
        // A duplicate definition is expected when a snapshot repeats reference data;
        // it is not an error worth escalating.
        return s;
    }
    std::uint32_t dense = 0;
    if (!instruments_.dense_index(msg.instrument, dense)) {
        return Status::UnknownInstrument;
    }
    if (dense >= books_.size()) {
        books_.resize(dense + 1);
    }
    // unique_ptr so that the book's address is stable even if `books_` reallocates:
    // the order-owner index stores dense indices, but tests and consumers hold
    // `const OrderBook*` handles.
    books_[dense].book = std::make_unique<book::OrderBook>(msg.instrument, config_.orders_per_book);
    books_[dense].has_last_top = false;
    ++metrics_.instruments_defined;
    return Status::Ok;
}

FeedHandler::BookSlot* FeedHandler::slot_for_instrument(InstrumentId id) noexcept {
    std::uint32_t dense = 0;
    if (!instruments_.dense_index(id, dense)) {
        return nullptr;
    }
    if (dense >= books_.size() || books_[dense].book == nullptr) {
        return nullptr;
    }
    return &books_[dense];
}

FeedHandler::BookSlot* FeedHandler::slot_for_order(OrderId id) noexcept {
    const auto it = order_owner_.find(id);
    if (it == order_owner_.end()) {
        return nullptr;
    }
    const std::uint32_t dense = it->second;
    if (dense >= books_.size() || books_[dense].book == nullptr) {
        return nullptr;
    }
    return &books_[dense];
}

void FeedHandler::publish_after_mutation(BookSlot& slot, const protocol::FeedMessage& msg,
                                         const book::MutationResult& result,
                                         publish::BookUpdateKind kind, SeqNum sequence) noexcept {
    publish::TopOfBook tob{};
    slot.book->top_of_book(tob);
    tob.sequence = sequence;
    tob.exchange_timestamp = msg.exchange_timestamp;
    tob.stale = !book_trusted();

    const bool changed = !slot.has_last_top || top_differs(slot.last_top, tob);

    if (config_.publish_book_updates) {
        publish::BookUpdate u{};
        u.kind = kind;
        u.instrument = slot.book->instrument();
        u.sequence = sequence;
        u.exchange_timestamp = msg.exchange_timestamp;
        u.order_id = msg.order_id;
        u.side = result.side;
        u.price = result.price;
        u.quantity = result.event_quantity;
        u.top_of_book_changed = changed;
        publisher_.on_book_update(u);
        ++metrics_.book_updates_published;
    }

    if (!changed) {
        return;  // nothing downstream needs to know about a deep-book-only change
    }
    slot.last_top = tob;
    slot.has_last_top = true;
    publisher_.on_top_of_book(tob);
    ++metrics_.top_of_book_published;

    if (config_.publish_depth_on_change) {
        publish::DepthSnapshot depth{};
        slot.book->depth(config_.depth_levels, depth);
        depth.sequence = sequence;
        depth.exchange_timestamp = msg.exchange_timestamp;
        depth.stale = tob.stale;
        publisher_.on_depth(depth);
        ++metrics_.depth_published;
    }
}

void FeedHandler::note_book_error(Status s) noexcept {
    ++metrics_.book_errors;
    switch (s) {
        case Status::DuplicateOrderId:
            ++metrics_.duplicate_order_ids;
            break;
        case Status::UnknownOrderId:
            ++metrics_.unknown_order_ids;
            break;
        case Status::PoolExhausted:
            ++metrics_.pool_exhaustions;
            break;
        default:
            break;
    }

    // An unknown order ID or an exhausted pool means local state no longer matches
    // the venue's. Continuing to apply increments on top of a book we know is wrong
    // is worse than stopping, so escalate to the same halt-and-recover path a
    // sequence gap uses. `gap_from_` is set to the next expected sequence so a
    // recovery request asks for everything from now on.
    const bool escalate = (s == Status::UnknownOrderId && config_.escalate_unknown_order_to_recovery) ||
                          s == Status::PoolExhausted;
    if (!escalate || recovery_.state() != sequence::FeedState::Synchronised) {
        return;
    }
    SeqNum next_expected = 0;
    if (const auto* st = tracker_.stats(config_.channel); st != nullptr) {
        next_expected = st->next_expected;
    }
    recovery_.on_gap(next_expected, next_expected, 0);
    mark_stale_and_publish(next_expected);
}

void FeedHandler::mark_stale_and_publish(SeqNum sequence) noexcept {
    for (BookSlot& slot : books_) {
        if (slot.book == nullptr) {
            continue;
        }
        publish::BookUpdate u{};
        u.kind = publish::BookUpdateKind::BookStale;
        u.instrument = slot.book->instrument();
        u.sequence = sequence;
        publisher_.on_book_update(u);
        ++metrics_.book_updates_published;

        publish::TopOfBook tob{};
        slot.book->top_of_book(tob);
        tob.sequence = sequence;
        tob.stale = true;
        slot.last_top = tob;
        slot.has_last_top = true;
        publisher_.on_top_of_book(tob);
        ++metrics_.top_of_book_published;
    }
}

Status FeedHandler::perform_recovery() noexcept {
    if (!recovery_.needs_recovery()) {
        return Status::Ok;
    }
    if (recovery_source_ == nullptr) {
        // Honest failure: without a recovery source the feed stays halted. Silently
        // resuming would be the worst possible behaviour.
        return Status::RecoveryUnavailable;
    }

    const Status begun = recovery_.begin_recovery(*recovery_source_, config_.channel);
    if (!ok(begun)) {
        recovery_.on_recovery_failed();
        ++metrics_.recoveries_failed;
        return begun;
    }
    ++metrics_.recoveries_started;

    // The snapshot is authoritative, so local state must go first. Keeping stale
    // orders and merging a snapshot on top of them is how phantom liquidity is born.
    for (BookSlot& slot : books_) {
        if (slot.book != nullptr) {
            slot.book->clear();
            slot.has_last_top = false;
        }
    }
    order_owner_.clear();

    bool snapshot_phase = true;
    bool replay_gap = false;
    std::span<const std::byte> packet{};
    while (recovery_source_->next(packet)) {
        const Status s = process_packet(packet, /*recovery_phase=*/true, snapshot_phase);
        if (snapshot_phase && recovery_.has_stitch_point()) {
            // Stitching: the snapshot declared the last incremental sequence it
            // already contains, so the incremental stream resumes at +1 and any
            // replayed packet at or below it is a duplicate to be discarded.
            (void)tracker_.resynchronise(config_.channel, recovery_.stitch_sequence() + 1);
            snapshot_phase = false;
            continue;
        }
        if (!snapshot_phase && s == Status::SequenceGap) {
            replay_gap = true;  // the replay itself has a hole: this attempt failed
            break;
        }
    }

    if (!recovery_.has_stitch_point() || replay_gap) {
        recovery_.on_recovery_failed();
        ++metrics_.recoveries_failed;
        return Status::RecoveryFailed;
    }

    recovery_.on_recovery_complete();
    ++metrics_.recoveries_succeeded;
    recovery_source_->close();

    // Tell consumers the book is trustworthy again and give them a fresh picture.
    for (BookSlot& slot : books_) {
        if (slot.book == nullptr) {
            continue;
        }
        publish::BookUpdate u{};
        u.kind = publish::BookUpdateKind::BookRecovered;
        u.instrument = slot.book->instrument();
        u.sequence = recovery_.stitch_sequence();
        publisher_.on_book_update(u);
        ++metrics_.book_updates_published;

        publish::TopOfBook tob{};
        slot.book->top_of_book(tob);
        tob.sequence = recovery_.stitch_sequence();
        tob.stale = false;
        slot.last_top = tob;
        slot.has_last_top = true;
        publisher_.on_top_of_book(tob);
        ++metrics_.top_of_book_published;

        if (config_.publish_depth_on_change) {
            publish::DepthSnapshot depth{};
            slot.book->depth(config_.depth_levels, depth);
            depth.sequence = recovery_.stitch_sequence();
            depth.stale = false;
            publisher_.on_depth(depth);
            ++metrics_.depth_published;
        }
    }
    return Status::Ok;
}

const book::OrderBook* FeedHandler::book(InstrumentId id) const noexcept {
    std::uint32_t dense = 0;
    if (!instruments_.dense_index(id, dense)) {
        return nullptr;
    }
    if (dense >= books_.size()) {
        return nullptr;
    }
    return books_[dense].book.get();
}

Status FeedHandler::query_depth(InstrumentId id, std::size_t levels,
                                publish::DepthSnapshot& out) const noexcept {
    const book::OrderBook* b = book(id);
    if (b == nullptr) {
        return Status::UnknownInstrument;
    }
    b->depth(levels, out);
    out.stale = !book_trusted();
    return Status::Ok;
}

}  // namespace mdfeed::pipeline
