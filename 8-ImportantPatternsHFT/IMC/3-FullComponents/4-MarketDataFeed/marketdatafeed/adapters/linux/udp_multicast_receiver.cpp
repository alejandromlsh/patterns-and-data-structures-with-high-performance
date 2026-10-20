// =============================================================================
// adapters/linux/udp_multicast_receiver.cpp
//
// See the header for purpose, ownership and the list of production concerns that
// are documented but intentionally not implemented (kernel bypass above all).
//
// The setup order below is the part worth being able to recite in an interview:
//   socket(AF_INET, SOCK_DGRAM)              a UDP socket: datagrams, unreliable,
//                                            unordered, connectionless
//   SO_REUSEADDR                             several processes may join the same
//                                            group/port on the same host
//   SO_RCVBUF                                the kernel queue that absorbs bursts;
//                                            too small => silent kernel drops
//   SO_RXQ_OVFL                              ask the kernel to *tell* us it dropped
//   SO_TIMESTAMPNS                           per-datagram receive timestamp
//   bind(port)                               bind to the port; INADDR_ANY so any
//                                            group delivered to this port arrives
//   IP_ADD_MEMBERSHIP                        join the group on a chosen interface;
//                                            this is what makes the switch forward
//                                            the one-to-many stream to this host
//   O_NONBLOCK                               never block the feed thread
//   recvmmsg(MSG_DONTWAIT)                   one syscall, many datagrams
// =============================================================================
#if defined(__linux__)

#include "adapters/linux/udp_multicast_receiver.hpp"

#include <arpa/inet.h>
#include <fcntl.h>
#include <linux/errqueue.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <unistd.h>

#include <cerrno>
#include <cstring>

namespace mdfeed::adapters {
namespace {

// Extracts the receive timestamp and the kernel drop counter from the control
// message block. Reading cmsgs is fiddly but it is the only way to get a timestamp
// taken before user space was scheduled — which is the whole point of asking for it.
void parse_control(const ::msghdr& hdr, Timestamp& timestamp, bool& have_timestamp,
                   std::uint64_t& drops, bool& have_drops) noexcept {
    for (const ::cmsghdr* cmsg = CMSG_FIRSTHDR(&hdr); cmsg != nullptr;
         cmsg = CMSG_NXTHDR(const_cast<::msghdr*>(&hdr), const_cast<::cmsghdr*>(cmsg))) {
        if (cmsg->cmsg_level == SOL_SOCKET && cmsg->cmsg_type == SO_TIMESTAMPNS) {
            ::timespec ts{};
            std::memcpy(&ts, CMSG_DATA(cmsg), sizeof(ts));
            timestamp = static_cast<Timestamp>(ts.tv_sec) * 1'000'000'000 +
                        static_cast<Timestamp>(ts.tv_nsec);
            have_timestamp = true;
        } else if (cmsg->cmsg_level == SOL_SOCKET && cmsg->cmsg_type == SO_RXQ_OVFL) {
            std::uint32_t counter = 0;
            std::memcpy(&counter, CMSG_DATA(cmsg), sizeof(counter));
            drops = counter;
            have_drops = true;
        }
    }
}

}  // namespace

UdpMulticastReceiver::~UdpMulticastReceiver() { close(); }

Status UdpMulticastReceiver::open(const UdpMulticastConfig& config) noexcept {
    close();
    config_ = config;

    fd_ = ::socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if (fd_ < 0) {
        return Status::RecoveryUnavailable;  // reused as "transport unavailable"
    }

    const int one = 1;
    (void)::setsockopt(fd_, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));

    // Bursts are the norm on a market-data feed: the venue sends at line rate for a
    // few microseconds and the application must not be the bottleneck for that
    // window. A large SO_RCVBUF buys time; it does not fix a slow consumer.
    if (config_.receive_buffer_bytes > 0) {
        (void)::setsockopt(fd_, SOL_SOCKET, SO_RCVBUF, &config_.receive_buffer_bytes,
                           sizeof(config_.receive_buffer_bytes));
    }
    if (config_.enable_overflow_reporting) {
        (void)::setsockopt(fd_, SOL_SOCKET, SO_RXQ_OVFL, &one, sizeof(one));
    }
    if (config_.enable_software_timestamps) {
        (void)::setsockopt(fd_, SOL_SOCKET, SO_TIMESTAMPNS, &one, sizeof(one));
    }

    ::sockaddr_in local{};
    local.sin_family = AF_INET;
    local.sin_port = ::htons(config_.port);
    local.sin_addr.s_addr = ::htonl(INADDR_ANY);
    if (::bind(fd_, reinterpret_cast<const ::sockaddr*>(&local), sizeof(local)) < 0) {
        close();
        return Status::RecoveryUnavailable;
    }

    ::ip_mreq mreq{};
    if (::inet_pton(AF_INET, config_.group_address.c_str(), &mreq.imr_multiaddr) != 1 ||
        ::inet_pton(AF_INET, config_.interface_address.c_str(), &mreq.imr_interface) != 1) {
        close();
        return Status::RecoveryUnavailable;
    }
    if (::setsockopt(fd_, IPPROTO_IP, IP_ADD_MEMBERSHIP, &mreq, sizeof(mreq)) < 0) {
        close();
        return Status::RecoveryUnavailable;
    }

    const int flags = ::fcntl(fd_, F_GETFL, 0);
    if (flags >= 0) {
        (void)::fcntl(fd_, F_SETFL, flags | O_NONBLOCK);
    }

    storage_.assign(kBatchSize * kDatagramCapacity, std::byte{0});
    for (std::size_t i = 0; i < kBatchSize; ++i) {
        iovecs_[i].iov_base = storage_.data() + i * kDatagramCapacity;
        iovecs_[i].iov_len = kDatagramCapacity;
        headers_[i].msg_hdr = ::msghdr{};
        headers_[i].msg_hdr.msg_iov = &iovecs_[i];
        headers_[i].msg_hdr.msg_iovlen = 1;
        headers_[i].msg_hdr.msg_control = control_[i].data();
        headers_[i].msg_hdr.msg_controllen = control_[i].size();
        headers_[i].msg_len = 0;
    }
    batch_count_ = 0;
    batch_index_ = 0;
    return Status::Ok;
}

void UdpMulticastReceiver::close() noexcept {
    if (fd_ >= 0) {
        (void)::close(fd_);
        fd_ = -1;
    }
    batch_count_ = 0;
    batch_index_ = 0;
}

bool UdpMulticastReceiver::refill() noexcept {
    if (fd_ < 0) {
        return false;
    }
    for (std::size_t i = 0; i < kBatchSize; ++i) {
        iovecs_[i].iov_len = kDatagramCapacity;
        headers_[i].msg_hdr.msg_control = control_[i].data();
        headers_[i].msg_hdr.msg_controllen = control_[i].size();
        headers_[i].msg_hdr.msg_flags = 0;
        headers_[i].msg_len = 0;
    }
    // One syscall for up to kBatchSize datagrams. At a few million messages per
    // second the syscall itself dominates, which is why recvmmsg exists and why the
    // next step beyond it is to stop calling the kernel at all (AF_XDP/DPDK).
    const int received = ::recvmmsg(fd_, headers_.data(), static_cast<unsigned>(kBatchSize),
                                    MSG_DONTWAIT, nullptr);
    if (received <= 0) {
        batch_count_ = 0;
        batch_index_ = 0;
        return false;  // EAGAIN is the normal case: nothing to read right now
    }
    batch_count_ = static_cast<std::size_t>(received);
    batch_index_ = 0;
    ++batches_;
    return true;
}

bool UdpMulticastReceiver::next(std::span<const std::byte>& out,
                                transport::DatagramMetadata& meta) noexcept {
    while (true) {
        if (batch_index_ >= batch_count_ && !refill()) {
            return false;
        }
        const std::size_t i = batch_index_++;
        const ::mmsghdr& hdr = headers_[i];

        if ((hdr.msg_hdr.msg_flags & MSG_TRUNC) != 0) {
            // A datagram larger than our buffer. It cannot be parsed safely and
            // there is no "rest of it" to read: count it and move on.
            ++truncated_;
            continue;
        }

        Timestamp ts = 0;
        bool have_ts = false;
        std::uint64_t reported_drops = 0;
        bool have_drops = false;
        parse_control(hdr.msg_hdr, ts, have_ts, reported_drops, have_drops);
        if (have_drops && reported_drops > drops_) {
            drops_ = reported_drops;
        }

        meta.receive_timestamp = ts;
        meta.hardware_timestamp = false;  // SO_TIMESTAMPNS is a software timestamp
        meta.channel = config_.channel;
        (void)have_ts;

        const auto* base = static_cast<const std::byte*>(iovecs_[i].iov_base);
        out = std::span<const std::byte>(base, static_cast<std::size_t>(hdr.msg_len));
        return true;
    }
}

}  // namespace mdfeed::adapters

#endif  // __linux__
