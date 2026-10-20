// =============================================================================
// adapters/linux/tcp_recovery_client.cpp
//
// See the header. The two behaviours worth studying here:
//
//   1. read() maps the socket's three outcomes onto the ByteStreamSource contract:
//        n > 0                -> n bytes, possibly fewer than asked for (NORMAL)
//        EAGAIN/EWOULDBLOCK   -> 0, "nothing right now"
//        0 from ::recv        -> peer closed => -1 (closed)
//      A framer written against this contract works identically against a fake.
//
//   2. send_all() loops, because a single ::send may accept only part of the
//      payload. Assuming otherwise is the write-side twin of the classic
//      "one read == one message" bug.
// =============================================================================
#if defined(__linux__)

#include "adapters/linux/tcp_recovery_client.hpp"

#include <arpa/inet.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <sys/socket.h>
#include <unistd.h>

#include <cerrno>

namespace mdfeed::adapters {

TcpRecoveryClient::~TcpRecoveryClient() { close(); }

Status TcpRecoveryClient::connect(const TcpRecoveryConfig& config) noexcept {
    close();
    config_ = config;

    fd_ = ::socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (fd_ < 0) {
        return Status::RecoveryUnavailable;
    }

    if (config_.no_delay) {
        const int one = 1;
        // Disable Nagle: a recovery request is small and must go out immediately
        // rather than wait for more data to coalesce with.
        (void)::setsockopt(fd_, IPPROTO_TCP, TCP_NODELAY, &one, sizeof(one));
    }
    if (config_.receive_buffer_bytes > 0) {
        (void)::setsockopt(fd_, SOL_SOCKET, SO_RCVBUF, &config_.receive_buffer_bytes,
                           sizeof(config_.receive_buffer_bytes));
    }

    ::sockaddr_in peer{};
    peer.sin_family = AF_INET;
    peer.sin_port = ::htons(config_.port);
    if (::inet_pton(AF_INET, config_.host.c_str(), &peer.sin_addr) != 1) {
        close();
        return Status::RecoveryUnavailable;
    }
    // Connect while still blocking, then switch to non-blocking: a non-blocking
    // connect returns EINPROGRESS and needs a poll()/getsockopt(SO_ERROR) dance that
    // adds nothing to the lesson being taught here.
    if (::connect(fd_, reinterpret_cast<const ::sockaddr*>(&peer), sizeof(peer)) < 0) {
        close();
        return Status::RecoveryUnavailable;
    }
    if (config_.non_blocking) {
        const int flags = ::fcntl(fd_, F_GETFL, 0);
        if (flags >= 0) {
            (void)::fcntl(fd_, F_SETFL, flags | O_NONBLOCK);
        }
    }
    return Status::Ok;
}

void TcpRecoveryClient::close() noexcept {
    if (fd_ >= 0) {
        (void)::close(fd_);
        fd_ = -1;
    }
}

Status TcpRecoveryClient::send_all(std::span<const std::byte> payload) noexcept {
    if (fd_ < 0) {
        return Status::RecoveryUnavailable;
    }
    std::size_t sent = 0;
    while (sent < payload.size()) {
        const ::ssize_t n = ::send(fd_, payload.data() + sent, payload.size() - sent, MSG_NOSIGNAL);
        if (n > 0) {
            sent += static_cast<std::size_t>(n);
            continue;
        }
        if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR)) {
            continue;  // production: poll for writability instead of spinning
        }
        return Status::RecoveryFailed;
    }
    return Status::Ok;
}

std::ptrdiff_t TcpRecoveryClient::read(std::span<std::byte> dest) noexcept {
    if (fd_ < 0 || dest.empty()) {
        return -1;
    }
    const ::ssize_t n = ::recv(fd_, dest.data(), dest.size(), 0);
    if (n > 0) {
        bytes_read_ += static_cast<std::uint64_t>(n);
        if (static_cast<std::size_t>(n) < dest.size()) {
            ++short_reads_;  // entirely normal; recorded only to make the point
        }
        return static_cast<std::ptrdiff_t>(n);
    }
    if (n == 0) {
        return -1;  // orderly shutdown by the peer
    }
    if (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR) {
        return 0;  // would block
    }
    return -1;
}

}  // namespace mdfeed::adapters

#endif  // __linux__
