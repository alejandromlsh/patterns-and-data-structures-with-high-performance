// =============================================================================
// adapters/linux/tcp_recovery_client.hpp
//
// PURPOSE
//   An educational Linux implementation of transport::ByteStreamSource over a TCP
//   connection, for the recovery / snapshot / replay channel. It exists to make one
//   idea concrete: TCP gives a reliable, ordered BYTE STREAM and nothing more. A
//   read() may return half a message, three and a half messages, or one byte.
//   Message boundaries are the application's job — StreamFramer does that, and it is
//   tested with a fake stream, not with this file.
//
// RESPONSIBILITY BOUNDARY
//   connect / read / close, plus TCP_NODELAY and non-blocking semantics. It does no
//   framing, no decoding, no sequencing. Framing lives in transport::StreamFramer so
//   that partial-read behaviour can be tested deterministically.
//
//   TIER 2 COMPONENT: Linux-only, optional, and no test depends on it.
//
// OWNERSHIP
//   Owns the file descriptor. The caller owns the destination buffer passed to
//   read() — the adapter never retains it.
//
// CONCURRENCY MODEL
//   In production this belongs on a separate thread from the live UDP path: a
//   recovery fetch can take milliseconds, and blocking the live thread for that long
//   guarantees kernel-buffer overflow on the multicast socket. This project keeps
//   recovery on the same thread in the demo/tests only because determinism matters
//   more there than realism.
//
// HOT-PATH STATUS
//   Cold. Recovery is an exceptional path; clarity beats micro-optimisation.
//
// ALLOCATION BEHAVIOUR
//   None per read.
//
// KEY INVARIANTS
//   * read() returns >0 bytes read, 0 for "would block", <0 for closed/error —
//     exactly the ByteStreamSource contract, so the framer cannot tell a socket from
//     a fake.
//   * A short read is normal and is never treated as an error.
//
// WHAT PRODUCTION ADDS (documented, not implemented)
//   * A real venue recovery protocol: login/authentication, sequence-range requests,
//     rate limits, per-channel snapshot endpoints, and the retry/backoff rules the
//     venue mandates.
//   * Heartbeats and idle timeouts in both directions, so a silently dead
//     connection is detected rather than waited on forever.
//   * Head-of-line blocking awareness: one lost segment stalls the whole stream, so
//     a recovery fetch has a deadline and a fallback (secondary feed, later
//     snapshot, or restart from a fresh snapshot).
//   * Backpressure: if the consumer cannot keep up, TCP's window makes the sender
//     slow down — which is desirable on a recovery channel and unacceptable on a
//     live feed, and is precisely why the live feed is UDP.
//   * TLS where the venue requires it, and connection reuse across recovery attempts.
// =============================================================================
#pragma once

#if defined(__linux__)

#include <cstddef>
#include <cstdint>
#include <span>
#include <string>

#include "mdfeed/core/status.hpp"
#include "mdfeed/transport/byte_stream_source.hpp"

namespace mdfeed::adapters {

struct TcpRecoveryConfig {
    std::string host{"127.0.0.1"};
    std::uint16_t port{31338};
    bool no_delay{true};        // never wait to coalesce: latency beats efficiency
    bool non_blocking{true};
    int receive_buffer_bytes{1 * 1024 * 1024};
};

class TcpRecoveryClient final : public transport::ByteStreamSource {
public:
    TcpRecoveryClient() = default;
    ~TcpRecoveryClient() override;
    TcpRecoveryClient(const TcpRecoveryClient&) = delete;
    TcpRecoveryClient& operator=(const TcpRecoveryClient&) = delete;

    [[nodiscard]] Status connect(const TcpRecoveryConfig& config) noexcept;
    void close() noexcept;

    // Sends a request payload (a venue-specific snapshot/replay request). Handles
    // partial writes, which are just as real as partial reads.
    [[nodiscard]] Status send_all(std::span<const std::byte> payload) noexcept;

    [[nodiscard]] std::ptrdiff_t read(std::span<std::byte> dest) noexcept override;
    [[nodiscard]] bool is_open() const noexcept override { return fd_ >= 0; }

    [[nodiscard]] std::uint64_t bytes_read() const noexcept { return bytes_read_; }
    [[nodiscard]] std::uint64_t short_reads() const noexcept { return short_reads_; }

private:
    int fd_{-1};
    TcpRecoveryConfig config_{};
    std::uint64_t bytes_read_{0};
    std::uint64_t short_reads_{0};
};

}  // namespace mdfeed::adapters

#endif  // __linux__
