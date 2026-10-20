// =============================================================================
// mdfeed/metrics/counters.hpp
//
// PURPOSE
//   Plain counters describing what the feed handler did. In a market-data system
//   these are not decoration: they are the only way to know whether the book you
//   are trading on is trustworthy.
//
// RESPONSIBILITY BOUNDARY
//   Accumulation only. No export, no formatting, no thresholds/alerting.
//
// OWNERSHIP
//   Owned by the feed handler; exposed as `const&` for reading.
//
// CONCURRENCY MODEL
//   Written only by the feed thread with plain non-atomic increments — deliberate,
//   because atomics on a per-message counter cost more than the work being counted.
//   A monitoring thread reading these may observe a torn 64-bit value on a 32-bit
//   platform, which is acceptable for counters; the production pattern is to publish
//   a periodic snapshot of the whole struct through a seqlock or a ring.
//
// HOT-PATH STATUS
//   Hot: one increment per packet/message. Grouped in one struct so the whole set
//   stays in one or two cache lines.
//
// ALLOCATION BEHAVIOUR
//   None.
//
// KEY INVARIANTS
//   * packets_received == packets_applied + duplicates + gaps + malformed +
//     suppressed (in the reference pipeline, where each packet takes exactly one
//     of those outcomes). Tests assert this identity, which turns the counter set
//     into a real audit of the control flow.
//
// DESIGN ALTERNATIVES
//   * Histograms (HdrHistogram-style) for latency rather than counters: what you
//     actually need in production, since a mean latency is nearly meaningless and
//     the interesting number is the 99.9th percentile. Not implemented; measuring
//     methodology is discussed in DESIGN_GUIDE.md.
//   * A metrics framework with string-keyed lookups: fine off the hot path, far too
//     slow on it.
// =============================================================================
#pragma once

#include <cstdint>

namespace mdfeed::metrics {

struct FeedMetrics {
    // ---- transport / packet level -------------------------------------------
    std::uint64_t packets_received{0};
    std::uint64_t packets_applied{0};
    std::uint64_t duplicate_packets{0};
    std::uint64_t gap_events{0};
    std::uint64_t missing_packets_total{0};
    std::uint64_t malformed_packets{0};
    // In-order packets deliberately NOT applied because the book was untrusted
    // (gap detected or recovery in progress). A non-zero value here with a zero
    // recovery count means the feed is stuck and the book is stale.
    std::uint64_t suppressed_packets{0};

    // ---- message level ------------------------------------------------------
    std::uint64_t messages_decoded{0};
    std::uint64_t messages_applied{0};
    std::uint64_t unknown_messages{0};
    std::uint64_t malformed_messages{0};
    std::uint64_t trades_observed{0};
    std::uint64_t instruments_defined{0};

    // ---- book level ---------------------------------------------------------
    std::uint64_t book_errors{0};
    std::uint64_t duplicate_order_ids{0};
    std::uint64_t unknown_order_ids{0};
    std::uint64_t pool_exhaustions{0};

    // ---- recovery -----------------------------------------------------------
    std::uint64_t recoveries_started{0};
    std::uint64_t recoveries_succeeded{0};
    std::uint64_t recoveries_failed{0};
    std::uint64_t snapshot_packets_applied{0};
    std::uint64_t replay_packets_applied{0};

    // ---- publication --------------------------------------------------------
    std::uint64_t top_of_book_published{0};
    std::uint64_t depth_published{0};
    std::uint64_t book_updates_published{0};

    // ---- latency (coarse, ns) ----------------------------------------------
    // Sum + count gives a mean; kept only as a smoke signal, since the useful
    // statistic is the tail, not the mean.
    std::uint64_t process_latency_ns_sum{0};
    std::uint64_t process_latency_samples{0};
    std::uint64_t process_latency_ns_max{0};
};

}  // namespace mdfeed::metrics
