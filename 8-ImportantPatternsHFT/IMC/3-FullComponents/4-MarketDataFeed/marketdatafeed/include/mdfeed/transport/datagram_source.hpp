// =============================================================================
// mdfeed/transport/datagram_source.hpp
//
// PURPOSE
//   The seam between "where datagrams come from" and "what we do with them".
//   Exactly one abstract method: hand the caller the next received datagram.
//
// RESPONSIBILITY BOUNDARY
//   Delivery of complete, boundary-preserved byte buffers plus receive metadata.
//   It does not validate, sequence, decode or dispatch. Because this interface is
//   the only thing the pipeline knows about the network, the entire correctness
//   test suite runs with zero sockets.
//
// OWNERSHIP
//   The *source* owns the bytes. `next()` yields a `std::span<const std::byte>`
//   that points into the source's own receive buffer and is valid only until the
//   next call to `next()` on that source. This mirrors reality: a real receiver
//   hands you a slice of a preallocated ring of MTU-sized buffers, and copying
//   every datagram just to own it would be a pure latency tax.
//   Consequence, and the single most common bug in this layer: a packet view must
//   never be stored beyond the current iteration. Anything that needs to outlive
//   the datagram must be copied into an owning value (see FeedMessage and the
//   published snapshots).
//
// CONCURRENCY MODEL
//   Single consumer thread per source. A source is *not* thread-safe; the design
//   gives each feed channel one owning thread instead of sharing one source.
//
// HOT-PATH STATUS
//   Hot, and this is the one place the reference design accepts a virtual call.
//   Justification: one indirect call per datagram (not per message) is a few
//   nanoseconds against a receive path measured in microseconds, and the
//   testability is worth it. The production evolution is to template the pipeline
//   on the source type, or to have the receiver own the pipeline and call into it
//   directly, so the call is inlined; both are described in DESIGN_GUIDE.md.
//
// ALLOCATION BEHAVIOUR
//   Implementations must not allocate per datagram. Buffers are preallocated at
//   construction.
//
// KEY INVARIANTS
//   * A returned span is a complete datagram: no partial datagrams, no
//     concatenation of two datagrams. This is UDP's contract and the reason the
//     UDP path needs no framing logic at all, unlike TCP.
//   * `next()` returning false means "nothing available right now", not "closed".
//
// DESIGN ALTERNATIVES
//   * Batched API (`poll(std::span<DatagramView> out)`) mapping onto recvmmsg:
//     what a production receiver exposes, because one syscall per datagram is the
//     dominant cost at high message rates. The Linux adapter in adapters/linux
//     does batch internally and then serves the batch one datagram at a time
//     through this interface, which keeps the core loop simple while still
//     amortising the syscall.
//   * A callback (`source.run(handler)`) inverts control and removes the virtual
//     call from the per-datagram path but makes shutdown and testing awkward.
// =============================================================================
#pragma once

#include <cstddef>
#include <span>

#include "mdfeed/core/types.hpp"

namespace mdfeed::transport {

struct DatagramMetadata {
    // Software or hardware receive timestamp, nanoseconds. Used for latency
    // measurement; the pipeline never uses it for ordering decisions, because
    // ordering comes from the application-level sequence number.
    Timestamp receive_timestamp{0};
    ChannelId channel{0};
    // True when the timestamp came from the NIC (SO_TIMESTAMPING / hardware),
    // false when it was taken in user space after the read.
    bool hardware_timestamp{false};
};

class DatagramSource {
public:
    DatagramSource() = default;
    DatagramSource(const DatagramSource&) = delete;
    DatagramSource& operator=(const DatagramSource&) = delete;
    virtual ~DatagramSource() = default;

    // Non-blocking. Returns true and fills `out`/`meta` when a datagram is
    // available. `out` points into source-owned memory; see OWNERSHIP above.
    [[nodiscard]] virtual bool next(std::span<const std::byte>& out,
                                    DatagramMetadata& meta) noexcept = 0;

    // Diagnostic counter: datagrams the transport itself knows it lost, e.g.
    // kernel socket-buffer overflow reported via SO_RXQ_OVFL. Distinct from a
    // sequence gap, which is what the application observes.
    [[nodiscard]] virtual std::uint64_t transport_drops() const noexcept { return 0; }
};

}  // namespace mdfeed::transport
