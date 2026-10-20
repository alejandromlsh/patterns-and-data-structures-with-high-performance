// =============================================================================
// adapters/linux/udp_multicast_receiver.hpp
//
// PURPOSE
//   An educational Linux implementation of transport::DatagramSource that joins a
//   multicast group and reads datagrams with recvmmsg(). It exists to make the
//   syscall-level story concrete: socket, SO_REUSEADDR, SO_RCVBUF, bind,
//   IP_ADD_MEMBERSHIP, SO_TIMESTAMPING, SO_RXQ_OVFL, non-blocking reads, batching.
//
// RESPONSIBILITY BOUNDARY
//   Bytes in, datagram views out, plus receive timestamps and a drop counter.
//   It performs NO parsing, NO sequencing and NO book work — that is exactly the
//   point of putting a `DatagramSource` interface between the kernel and the
//   pipeline: the whole feed can be tested with zero sockets.
//
//   TIER 2 COMPONENT. This file is optional, is compiled only on Linux, and
//   NOTHING in the test suite depends on it. Correctness tests must never need a
//   live socket.
//
// OWNERSHIP
//   Owns the file descriptor (closed in the destructor; move-only, no copies) and
//   the receive buffers. Spans handed to the caller point into those buffers and are
//   invalidated by the next call to next() — the same lifetime contract as any
//   zero-copy receiver.
//
// CONCURRENCY MODEL
//   Single-threaded, owned by the feed thread. Not thread-safe by design: a shared
//   receiver would need synchronisation on the hot path, which is the opposite of
//   what a market-data receiver wants. Scale with more sockets/threads and
//   RSS/flow steering, not with locks.
//
// HOT-PATH STATUS
//   Hot. One recvmmsg() per batch of up to kBatchSize datagrams; no allocation, no
//   exceptions, no logging in the read path.
//
// ALLOCATION BEHAVIOUR
//   All buffers, iovecs and mmsghdrs are allocated once in the constructor.
//
// KEY INVARIANTS
//   * A datagram is delivered whole or not at all (UDP semantics). A truncated
//     datagram (MSG_TRUNC) is dropped and counted rather than parsed.
//   * transport_drops() reflects kernel-reported loss (SO_RXQ_OVFL), which is
//     categorically different from an application sequence gap.
//
// WHAT A PRODUCTION RECEIVER ADDS (documented, deliberately not implemented here)
//   * Two sockets for redundant A/B feeds with arbitration by sequence number.
//   * NIC hardware timestamps and PTP-disciplined clocks for real latency numbers.
//   * SO_BUSY_POLL or a dedicated poll loop on an isolated, IRQ-cleared core with
//     `isolcpus`/`nohz_full`, thread pinning and NUMA-local buffers.
//   * RSS / flow steering so each channel lands on the core that owns its books.
//   * Kernel bypass — AF_XDP or DPDK — which removes the syscall and the copy
//     entirely. NOT IMPLEMENTED HERE, on purpose: it changes the build, the
//     deployment and the debuggability of the whole system, and it is the wrong
//     thing to reach for before the software path is measured.
//   * Interface selection by source address, IGMP version pinning, and
//     source-specific multicast (IP_ADD_SOURCE_MEMBERSHIP).
// =============================================================================
#pragma once

#if defined(__linux__)

#include <sys/socket.h>

#include <array>
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

#include "mdfeed/core/status.hpp"
#include "mdfeed/transport/datagram_source.hpp"

namespace mdfeed::adapters {

struct UdpMulticastConfig {
    std::string group_address{"239.1.1.1"};  // multicast group to join
    std::string interface_address{"0.0.0.0"};  // local interface for the join
    std::uint16_t port{31337};
    // Kernel receive buffer. The single most common cause of "the feed drops
    // packets under load" is leaving this at the default.
    int receive_buffer_bytes{16 * 1024 * 1024};
    bool enable_software_timestamps{true};
    bool enable_overflow_reporting{true};  // SO_RXQ_OVFL
    ChannelId channel{1};
};

class UdpMulticastReceiver final : public transport::DatagramSource {
public:
    static constexpr std::size_t kBatchSize = 32;
    static constexpr std::size_t kDatagramCapacity = 2048;

    UdpMulticastReceiver() = default;
    ~UdpMulticastReceiver() override;
    UdpMulticastReceiver(const UdpMulticastReceiver&) = delete;
    UdpMulticastReceiver& operator=(const UdpMulticastReceiver&) = delete;

    // Performs the whole setup sequence and returns a status instead of throwing,
    // so the caller can fall back to a replay source without exception handling.
    [[nodiscard]] Status open(const UdpMulticastConfig& config) noexcept;
    void close() noexcept;
    [[nodiscard]] bool is_open() const noexcept { return fd_ >= 0; }

    [[nodiscard]] bool next(std::span<const std::byte>& out,
                            transport::DatagramMetadata& meta) noexcept override;
    [[nodiscard]] std::uint64_t transport_drops() const noexcept override { return drops_; }

    [[nodiscard]] std::uint64_t truncated() const noexcept { return truncated_; }
    [[nodiscard]] std::uint64_t batches() const noexcept { return batches_; }

private:
    [[nodiscard]] bool refill() noexcept;

    int fd_{-1};
    UdpMulticastConfig config_{};

    std::vector<std::byte> storage_{};                    // kBatchSize * kDatagramCapacity
    std::array<::mmsghdr, kBatchSize> headers_{};
    std::array<::iovec, kBatchSize> iovecs_{};
    std::array<std::array<std::byte, 256>, kBatchSize> control_{};  // cmsg space

    std::size_t batch_count_{0};
    std::size_t batch_index_{0};
    std::uint64_t drops_{0};
    std::uint64_t truncated_{0};
    std::uint64_t batches_{0};
};

}  // namespace mdfeed::adapters

#endif  // __linux__
