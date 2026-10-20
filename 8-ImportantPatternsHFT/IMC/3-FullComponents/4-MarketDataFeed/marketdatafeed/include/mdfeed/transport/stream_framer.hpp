// =============================================================================
// mdfeed/transport/stream_framer.hpp
//
// PURPOSE
//   Turns a TCP *byte stream* back into discrete MDF/1 messages. This is the
//   component whose absence causes the single most common bug in exchange
//   connectivity code: treating one read() as one message.
//
// RESPONSIBILITY BOUNDARY
//   Reassembly and framing only. It calls the protocol decoder for each complete
//   message it isolates, but it makes no sequencing or book decisions.
//
// OWNERSHIP
//   Owns one fixed-capacity reassembly buffer, allocated once at construction.
//   Bytes live in that buffer until a complete message has been framed and
//   decoded. The decoded `FeedMessage` is an owning copy, so compaction of the
//   buffer can never invalidate an already-returned message.
//
// CONCURRENCY MODEL
//   Single-threaded, owned by the recovery thread.
//
// HOT-PATH STATUS
//   Cold (recovery path). Still bounded: a message larger than the buffer, or a
//   peer that never sends a complete message, must be an error rather than an
//   unbounded wait or an unbounded allocation.
//
// ALLOCATION BEHAVIOUR
//   One allocation in the constructor. None per message, none per read.
//
// KEY INVARIANTS
//   * Bytes are consumed strictly in order; nothing is skipped.
//   * A partial message at the end of the buffer is retained verbatim for the
//     next fill().
//   * Compaction (memmove of the unconsumed tail to offset 0) happens only when
//     free space at the end is insufficient; it never reorders or drops bytes.
//   * If the buffer is full and still contains no complete message, the framer
//     reports an error instead of growing. An unbounded buffer here is a memory
//     exhaustion vector driven by a remote peer.
//
// DESIGN ALTERNATIVES
//   * A ring buffer instead of compaction: avoids the memmove, at the cost of
//     handling messages that straddle the wrap point (either a scatter-gather
//     decode or a bounce buffer). Worth it on a hot path; not worth it here.
//   * Growing the buffer on demand: simpler, but unbounded and therefore unsafe.
//   * Delimiter-based framing (newline/SOH): only viable for text protocols and
//     it makes framing cost proportional to payload size rather than O(1).
// =============================================================================
#pragma once

#include <cstddef>
#include <vector>

#include "mdfeed/core/status.hpp"
#include "mdfeed/protocol/wire_format.hpp"
#include "mdfeed/transport/byte_stream_source.hpp"

namespace mdfeed::transport {

enum class FrameResult : std::uint8_t {
    Message,       // `out` holds a decoded message
    NeedMoreData,  // no complete message buffered; call fill() again
    Error,         // framing/decode error; `status` explains, framer must be reset
};

class StreamFramer {
public:
    explicit StreamFramer(std::size_t capacity = 64 * 1024);

    // Pulls whatever the source can give into the reassembly buffer.
    // Returns bytes appended, 0 for "nothing available", -1 for closed/failed.
    [[nodiscard]] std::ptrdiff_t fill(ByteStreamSource& source) noexcept;

    // Injects bytes directly, for tests that want to control segmentation without
    // a source object. Returns false if the bytes do not fit.
    [[nodiscard]] bool push_bytes(std::span<const std::byte> bytes) noexcept;

    [[nodiscard]] FrameResult next(protocol::FeedMessage& out, Status& status) noexcept;

    [[nodiscard]] std::size_t buffered() const noexcept { return write_ - read_; }
    [[nodiscard]] std::size_t capacity() const noexcept { return buffer_.size(); }

    void reset() noexcept {
        read_ = 0;
        write_ = 0;
    }

private:
    void compact() noexcept;

    std::vector<std::byte> buffer_;
    std::size_t read_{0};
    std::size_t write_{0};
};

}  // namespace mdfeed::transport
