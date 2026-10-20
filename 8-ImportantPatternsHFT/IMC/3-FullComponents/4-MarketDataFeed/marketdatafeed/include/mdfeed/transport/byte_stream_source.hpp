// =============================================================================
// mdfeed/transport/byte_stream_source.hpp
//
// PURPOSE
//   The seam for the *recovery* transport: a reliable, ordered byte stream, i.e.
//   TCP. Used for snapshots and gap replay, never for the live low-latency path.
//
// RESPONSIBILITY BOUNDARY
//   Moves opaque bytes. It knows nothing about message boundaries — and that is
//   precisely the point of this file existing separately from DatagramSource.
//
// OWNERSHIP
//   Inverted relative to DatagramSource: here the *caller* owns the destination
//   buffer and passes a mutable `std::span<std::byte>` to fill. That matches
//   `recv(fd, buf, len, 0)` and lets the caller own a single long-lived reassembly
//   buffer, which is mandatory because a TCP read can stop in the middle of a
//   message and the remainder must survive until the next read.
//
// CONCURRENCY MODEL
//   One owning thread per stream. In production the recovery stream is handled by
//   a *separate* thread from the live UDP path so that a slow or blocking
//   recovery server cannot add latency to the live feed.
//
// HOT-PATH STATUS
//   Cold. Recovery is an exceptional path; clarity and robustness beat
//   nanoseconds. It must nevertheless be bounded, because an unbounded recovery
//   loop can stall a feed handler for an entire trading session.
//
// ALLOCATION BEHAVIOUR
//   None in the interface.
//
// KEY INVARIANTS
//   * read() returns:
//       > 0  bytes written into `dest`
//       = 0  no data available right now (would block); NOT end of stream
//       < 0  stream closed or failed; caller must reconnect
//   * Bytes are delivered in order with no gaps and no duplicates — TCP's
//     guarantee. Consequently the recovery path needs no sequence tracking of its
//     own, only framing.
//   * A single read may return a partial message, several messages, or several
//     messages plus a partial one. Any framer that assumes "one read == one
//     message" is broken; that assumption is the classic TCP bug.
//
// DESIGN ALTERNATIVES
//   * Exposing a message-oriented recovery interface instead: hides the framing
//     problem, which is exactly the thing worth demonstrating in an interview.
//   * Using UDP for recovery too (some venues do offer UDP-based retransmission
//     request/response): then the recovery path needs its own request/timeout/
//     retry logic. TCP buys that for free at the cost of head-of-line blocking.
// =============================================================================
#pragma once

#include <cstddef>
#include <span>

namespace mdfeed::transport {

class ByteStreamSource {
public:
    ByteStreamSource() = default;
    ByteStreamSource(const ByteStreamSource&) = delete;
    ByteStreamSource& operator=(const ByteStreamSource&) = delete;
    virtual ~ByteStreamSource() = default;

    [[nodiscard]] virtual std::ptrdiff_t read(std::span<std::byte> dest) noexcept = 0;

    [[nodiscard]] virtual bool is_open() const noexcept = 0;
};

}  // namespace mdfeed::transport
