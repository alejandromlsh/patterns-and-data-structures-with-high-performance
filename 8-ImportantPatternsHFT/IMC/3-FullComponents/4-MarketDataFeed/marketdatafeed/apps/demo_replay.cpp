// =============================================================================
// apps/demo_replay.cpp
//
// PURPOSE
//   A deterministic, socket-free end-to-end demonstration of the inbound
//   market-data segment. It builds a scripted binary feed in memory, pushes it
//   through the real FeedHandler, and prints what a downstream consumer would see:
//   top-of-book, aggregated depth, staleness on a sequence gap, recovery via a
//   snapshot + replay, and resumption of incremental processing.
//
//   Everything printed here is reproducible byte for byte on every run: the clock is
//   a ManualClock, the transport is a fake, and there is no networking. That is a
//   deliberate property — a feed you cannot replay deterministically is a feed you
//   cannot debug.
//
// RESPONSIBILITY BOUNDARY
//   Wiring and printing only. No feed logic lives here; if something in this file
//   looks like business logic, it belongs in a module instead.
//
// SCOPE REMINDER
//   This is a market-data CONSUMER. It applies exchange-reported adds, cancels,
//   deletes, replaces and execution effects to reconstruct the venue's book. It never
//   decides that two orders match — that is the exchange's matching engine, a
//   separate component that is explicitly not part of this project.
//
// OWNERSHIP / CONCURRENCY / ALLOCATION
//   Single-threaded. Owns every object it creates. Allocates freely (startup code,
//   not a hot path).
// =============================================================================
#include <cstdio>
#include <string>
#include <vector>

#include "mdfeed/core/clock.hpp"
#include "mdfeed/pipeline/feed_handler.hpp"
#include "mdfeed/protocol/packet_builder.hpp"
#include "mdfeed/publish/publisher.hpp"
#include "mdfeed/sequence/recovery_controller.hpp"
#include "mdfeed/transport/fake_datagram_source.hpp"

namespace {

constexpr mdfeed::InstrumentId kInstrument = 1;
constexpr mdfeed::ChannelId kChannel = 1;
constexpr mdfeed::SessionId kSession = 20260822;

// A publisher that prints. In production this would be the boundary at which
// book state is copied out to consumers; printing is just the simplest possible
// consumer. Note it takes const references and copies nothing back into the book.
class PrintingPublisher final : public mdfeed::publish::MarketDataPublisher {
public:
    void on_top_of_book(const mdfeed::publish::TopOfBook& top) noexcept override {
        ++tops_;
        if (!verbose_) {
            return;
        }
        std::printf("    TOB  seq=%-4llu %s bid=", static_cast<unsigned long long>(top.sequence),
                    top.stale ? "STALE" : "live ");
        if (top.has_bid) {
            std::printf("%lld x %-5llu (%u ord)", static_cast<long long>(top.bid_price),
                        static_cast<unsigned long long>(top.bid_quantity), top.bid_orders);
        } else {
            std::printf("%-22s", "-");
        }
        std::printf("  ask=");
        if (top.has_ask) {
            std::printf("%lld x %-5llu (%u ord)\n", static_cast<long long>(top.ask_price),
                        static_cast<unsigned long long>(top.ask_quantity), top.ask_orders);
        } else {
            std::printf("%s\n", "-");
        }
    }

    void on_depth(const mdfeed::publish::DepthSnapshot& depth) noexcept override {
        ++depths_;
        last_depth_ = depth;
    }

    void on_book_update(const mdfeed::publish::BookUpdate& update) noexcept override {
        ++updates_;
        if (verbose_) {
            std::printf("    UPD  %-14s seq=%-4llu order=%llu qty=%llu%s\n",
                        mdfeed::publish::to_string(update.kind),
                        static_cast<unsigned long long>(update.sequence),
                        static_cast<unsigned long long>(update.order_id),
                        static_cast<unsigned long long>(update.quantity),
                        update.top_of_book_changed ? " [TOB changed]" : "");
        }
    }

    void set_verbose(bool v) noexcept { verbose_ = v; }
    [[nodiscard]] const mdfeed::publish::DepthSnapshot& last_depth() const noexcept {
        return last_depth_;
    }
    [[nodiscard]] std::uint64_t tops() const noexcept { return tops_; }
    [[nodiscard]] std::uint64_t depths() const noexcept { return depths_; }
    [[nodiscard]] std::uint64_t updates() const noexcept { return updates_; }

private:
    bool verbose_{true};
    std::uint64_t tops_{0};
    std::uint64_t depths_{0};
    std::uint64_t updates_{0};
    mdfeed::publish::DepthSnapshot last_depth_{};
};

void print_depth(const mdfeed::publish::DepthSnapshot& d) {
    std::printf("    depth (seq=%llu%s)\n", static_cast<unsigned long long>(d.sequence),
                d.stale ? ", STALE" : "");
    std::printf("        %-28s | %s\n", "bids (price x qty / orders)", "asks (price x qty / orders)");
    const std::size_t rows = static_cast<std::size_t>(d.bid_count > d.ask_count ? d.bid_count
                                                                               : d.ask_count);
    for (std::size_t i = 0; i < rows; ++i) {
        char left[32] = "-";
        char right[32] = "-";
        if (i < d.bid_count) {
            std::snprintf(left, sizeof(left), "%lld x %llu / %u",
                          static_cast<long long>(d.bids[i].price),
                          static_cast<unsigned long long>(d.bids[i].quantity),
                          d.bids[i].order_count);
        }
        if (i < d.ask_count) {
            std::snprintf(right, sizeof(right), "%lld x %llu / %u",
                          static_cast<long long>(d.asks[i].price),
                          static_cast<unsigned long long>(d.asks[i].quantity),
                          d.asks[i].order_count);
        }
        std::printf("        %-28s | %s\n", left, right);
    }
}

void banner(const std::string& text) {
    const std::size_t width = 78;
    const std::size_t used = text.size() + 5;
    const std::string tail(width > used ? width - used : 3, '=');
    std::printf("\n=== %s %s\n", text.c_str(), tail.c_str());
}

}  // namespace

int main() {
    mdfeed::ManualClock clock(1'000'000'000);
    PrintingPublisher publisher;

    mdfeed::pipeline::FeedHandlerConfig config{};
    config.channel = kChannel;
    config.depth_levels = 5;
    mdfeed::pipeline::FeedHandler handler(config, publisher, clock);

    mdfeed::transport::FakeDatagramSource live(kChannel);
    mdfeed::protocol::PacketBuilder builder(kChannel, kSession);
    mdfeed::sequence::FakeRecoverySource recovery;
    handler.set_recovery_source(&recovery);

    // -------------------------------------------------------------------------
    // Build the scripted live feed. One message per packet keeps the sequence
    // arithmetic obvious: packet N covers sequence N.
    // -------------------------------------------------------------------------
    std::vector<std::vector<std::byte>> packets;  // index 0 => sequence 1
    const auto emit = [&](auto&& build_one) {
        builder.reset(static_cast<mdfeed::SeqNum>(packets.size() + 1));
        build_one();
        builder.finalize();
        packets.push_back(builder.to_vector());
    };

    emit([&] {
        (void)builder.add_instrument_definition(1'000, kInstrument, "ACME", 100, 1);
    });                                                                              // seq 1
    emit([&] { (void)builder.add_order(1'100, 1001, kInstrument, mdfeed::Side::Buy, 10'000, 200); });
    emit([&] { (void)builder.add_order(1'200, 1002, kInstrument, mdfeed::Side::Buy, 9'990, 300); });
    emit([&] { (void)builder.add_order(1'300, 1003, kInstrument, mdfeed::Side::Sell, 10'010, 150); });
    emit([&] { (void)builder.add_order(1'400, 1004, kInstrument, mdfeed::Side::Sell, 10'020, 400); });
    emit([&] { (void)builder.add_order(1'500, 1005, kInstrument, mdfeed::Side::Buy, 10'000, 100); });
    emit([&] { (void)builder.add_execute(1'600, 1003, 50); });   // seq 7  -- will be LOST
    emit([&] { (void)builder.add_cancel(1'700, 1001, 50); });    // seq 8  -- will be LOST
    emit([&] { (void)builder.add_delete(1'800, 1002); });        // seq 9  -- arrives, gap => dropped
    emit([&] {
        (void)builder.add_replace(1'900, 1004, 1006, 10'015, 300);
    });                                                          // seq 10 -- after recovery
    emit([&] { (void)builder.add_trade(2'000, kInstrument, 10'010, 100); });  // seq 11
    emit([&] { (void)builder.add_execute(2'100, 1003, 100); });               // seq 12

    const auto push_live = [&](std::size_t sequence) {
        live.push(std::span<const std::byte>(packets[sequence - 1]));
    };

    // -------------------------------------------------------------------------
    // Phase 1: clean incremental processing (sequences 1..6)
    // -------------------------------------------------------------------------
    banner("PHASE 1  clean incremental application, sequences 1-6");
    for (std::size_t seq = 1; seq <= 6; ++seq) {
        push_live(seq);
    }
    (void)handler.run(live);
    print_depth(publisher.last_depth());
    std::printf("    state=%s  live orders=%zu  bid levels=%zu  ask levels=%zu\n",
                mdfeed::sequence::to_string(handler.state()),
                handler.book(kInstrument)->live_orders(), handler.book(kInstrument)->bid_levels(),
                handler.book(kInstrument)->ask_levels());

    // -------------------------------------------------------------------------
    // Phase 2: a duplicate packet must change nothing
    // -------------------------------------------------------------------------
    banner("PHASE 2  duplicate packet is dropped before any mutation");
    publisher.set_verbose(false);
    const std::size_t orders_before = handler.book(kInstrument)->live_orders();
    push_live(6);  // re-deliver sequence 6
    (void)handler.run(live);
    std::printf("    duplicates seen=%llu  live orders unchanged: %zu -> %zu\n",
                static_cast<unsigned long long>(handler.metrics().duplicate_packets),
                orders_before, handler.book(kInstrument)->live_orders());
    publisher.set_verbose(true);

    // -------------------------------------------------------------------------
    // Phase 3: sequences 7 and 8 are lost; 9 arrives and exposes the gap
    // -------------------------------------------------------------------------
    banner("PHASE 3  sequences 7-8 lost, 9 arrives: gap detected, book halted");
    handler.set_recovery_source(nullptr);  // observe the halt before recovering
    push_live(9);
    (void)handler.run(live);
    std::printf("    state=%s  gap events=%llu  missing packets=%llu\n",
                mdfeed::sequence::to_string(handler.state()),
                static_cast<unsigned long long>(handler.metrics().gap_events),
                static_cast<unsigned long long>(handler.metrics().missing_packets_total));
    std::printf("    the delete for order 1002 was NOT applied: has_order(1002)=%s\n",
                handler.book(kInstrument)->has_order(1002) ? "true" : "false");

    // A further incremental packet must be suppressed, not applied.
    push_live(10);
    (void)handler.run(live);
    std::printf("    suppressed packets while unsynchronised=%llu\n",
                static_cast<unsigned long long>(handler.metrics().suppressed_packets));

    // -------------------------------------------------------------------------
    // Phase 4: recovery. A snapshot describes the book as of sequence 8, then the
    // replay channel supplies sequence 9. Incremental processing resumes at 10.
    // -------------------------------------------------------------------------
    banner("PHASE 4  snapshot + replay recovery, then resume");
    mdfeed::protocol::PacketBuilder snap(kChannel, kSession);
    snap.reset(8);
    (void)snap.add_instrument_definition(2'200, kInstrument, "ACME", 100, 1);
    (void)snap.add_order(2'200, 1001, kInstrument, mdfeed::Side::Buy, 10'000, 150);  // after cancel
    (void)snap.add_order(2'200, 1005, kInstrument, mdfeed::Side::Buy, 10'000, 100);
    (void)snap.add_order(2'200, 1002, kInstrument, mdfeed::Side::Buy, 9'990, 300);
    (void)snap.add_order(2'200, 1003, kInstrument, mdfeed::Side::Sell, 10'010, 100);  // after exec
    (void)snap.add_order(2'200, 1004, kInstrument, mdfeed::Side::Sell, 10'020, 400);
    (void)snap.add_snapshot_complete(2'200, kInstrument, 8);  // stitch point
    snap.finalize();
    recovery.push(snap.bytes());
    recovery.push(std::span<const std::byte>(packets[8]));  // replay of sequence 9

    handler.set_recovery_source(&recovery);
    const mdfeed::Status rec = handler.perform_recovery();
    std::printf("    perform_recovery -> %s ; state=%s ; stitched at sequence %llu\n",
                mdfeed::to_string(rec), mdfeed::sequence::to_string(handler.state()),
                static_cast<unsigned long long>(handler.recovery().stitch_sequence()));
    std::printf("    replayed delete applied: has_order(1002)=%s\n",
                handler.book(kInstrument)->has_order(1002) ? "true" : "false");
    print_depth(publisher.last_depth());

    // -------------------------------------------------------------------------
    // Phase 5: incremental processing resumes with sequences 10..12
    // -------------------------------------------------------------------------
    banner("PHASE 5  resumed incremental application, sequences 10-12");
    for (std::size_t seq = 10; seq <= 12; ++seq) {
        push_live(seq);
    }
    (void)handler.run(live);
    print_depth(publisher.last_depth());
    std::printf("    order 1004 replaced by 1006: has_order(1004)=%s has_order(1006)=%s\n",
                handler.book(kInstrument)->has_order(1004) ? "true" : "false",
                handler.book(kInstrument)->has_order(1006) ? "true" : "false");
    std::printf("    order 1003 fully executed and removed: has_order(1003)=%s\n",
                handler.book(kInstrument)->has_order(1003) ? "true" : "false");

    // -------------------------------------------------------------------------
    // Metrics: the packet-accounting identity is the cheapest bug detector there is.
    // -------------------------------------------------------------------------
    banner("METRICS");
    const auto& m = handler.metrics();
    std::printf("    packets received      %llu\n", static_cast<unsigned long long>(m.packets_received));
    std::printf("      applied             %llu\n", static_cast<unsigned long long>(m.packets_applied));
    std::printf("      duplicates          %llu\n", static_cast<unsigned long long>(m.duplicate_packets));
    std::printf("      gap events          %llu\n", static_cast<unsigned long long>(m.gap_events));
    std::printf("      malformed           %llu\n", static_cast<unsigned long long>(m.malformed_packets));
    std::printf("      suppressed          %llu\n", static_cast<unsigned long long>(m.suppressed_packets));
    const std::uint64_t accounted = m.packets_applied + m.duplicate_packets + m.gap_events +
                                    m.malformed_packets + m.suppressed_packets;
    std::printf("      accounted total     %llu  (identity holds: %s)\n",
                static_cast<unsigned long long>(accounted),
                accounted == m.packets_received ? "yes" : "NO");
    std::printf("    snapshot packets      %llu\n",
                static_cast<unsigned long long>(m.snapshot_packets_applied));
    std::printf("    replay packets        %llu\n",
                static_cast<unsigned long long>(m.replay_packets_applied));
    std::printf("    messages decoded      %llu (applied %llu, unknown %llu)\n",
                static_cast<unsigned long long>(m.messages_decoded),
                static_cast<unsigned long long>(m.messages_applied),
                static_cast<unsigned long long>(m.unknown_messages));
    std::printf("    recoveries started/ok %llu/%llu\n",
                static_cast<unsigned long long>(m.recoveries_started),
                static_cast<unsigned long long>(m.recoveries_succeeded));
    std::printf("    published TOB/depth   %llu/%llu\n",
                static_cast<unsigned long long>(m.top_of_book_published),
                static_cast<unsigned long long>(m.depth_published));
    std::printf("\nDone. Nothing above touched a socket, a thread, or the wall clock.\n");
    return 0;
}
