// =============================================================================
// mdfeed/src/transport/stream_framer.cpp
//
// PURPOSE
//   Implementation of TCP message reassembly. See the header for the contract.
//
// KEY INVARIANTS
//   * next() only decodes when at least `length` bytes are buffered.
//   * A declared length below the message header size is a hard error: it would
//     otherwise allow a peer to make the framer loop forever without progress.
// =============================================================================
#include "mdfeed/transport/stream_framer.hpp"

#include <algorithm>
#include <cstring>

#include "mdfeed/core/byte_order.hpp"
#include "mdfeed/protocol/decoder.hpp"

namespace mdfeed::transport {

StreamFramer::StreamFramer(std::size_t capacity) : buffer_(std::max<std::size_t>(capacity, 1024)) {}

void StreamFramer::compact() noexcept {
    if (read_ == 0) {
        return;
    }
    const std::size_t n = write_ - read_;
    if (n > 0) {
        std::memmove(buffer_.data(), buffer_.data() + read_, n);
    }
    read_ = 0;
    write_ = n;
}

std::ptrdiff_t StreamFramer::fill(ByteStreamSource& source) noexcept {
    if (write_ == buffer_.size()) {
        compact();
    }
    if (write_ == buffer_.size()) {
        // Buffer full and no room even after compaction: the peer is sending a
        // message larger than our bound, or we are not draining. Either way it is
        // an error, not something to grow into.
        return -1;
    }
    const std::span<std::byte> dest(buffer_.data() + write_, buffer_.size() - write_);
    const std::ptrdiff_t n = source.read(dest);
    if (n > 0) {
        write_ += static_cast<std::size_t>(n);
    }
    return n;
}

bool StreamFramer::push_bytes(std::span<const std::byte> bytes) noexcept {
    if (bytes.size() > buffer_.size() - write_) {
        compact();
    }
    if (bytes.size() > buffer_.size() - write_) {
        return false;
    }
    for (std::size_t i = 0; i < bytes.size(); ++i) {
        buffer_[write_ + i] = bytes[i];
    }
    write_ += bytes.size();
    return true;
}

FrameResult StreamFramer::next(protocol::FeedMessage& out, Status& status) noexcept {
    status = Status::Ok;
    const std::size_t available = write_ - read_;
    if (available < protocol::kMessageHeaderSize) {
        return FrameResult::NeedMoreData;
    }

    const std::span<const std::byte> view(buffer_.data() + read_, available);
    std::uint16_t length = 0;
    if (!byte_order::load_be16(view, protocol::message_offset::kLength, length)) {
        return FrameResult::NeedMoreData;
    }
    if (length < protocol::kMessageHeaderSize) {
        status = Status::BadMessageLength;
        return FrameResult::Error;
    }
    if (length > buffer_.size()) {
        // Cannot ever be satisfied by this buffer: bounded failure, by design.
        status = Status::PacketTooLarge;
        return FrameResult::Error;
    }
    if (available < length) {
        // Partial message: keep the bytes, ask for more. This is the branch that
        // a naive "one read == one message" implementation is missing.
        return FrameResult::NeedMoreData;
    }

    const Status s = protocol::decode_message(view.first(length), out);
    read_ += length;
    if (read_ == write_) {
        reset();  // cheap opportunistic compaction when fully drained
    }
    if (s == Status::UnknownMessageType) {
        // Skipped by declared length; the stream stays usable.
        status = s;
        return FrameResult::NeedMoreData;
    }
    if (!ok(s)) {
        status = s;
        return FrameResult::Error;
    }
    return FrameResult::Message;
}

}  // namespace mdfeed::transport
