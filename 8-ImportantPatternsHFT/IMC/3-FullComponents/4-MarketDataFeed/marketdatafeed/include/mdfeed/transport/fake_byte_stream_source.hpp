// =============================================================================
// mdfeed/transport/fake_byte_stream_source.hpp
//
// PURPOSE
//   Deterministic ByteStreamSource whose *chunk boundaries are scripted*, so the
//   framer can be tested against the pathological cases that a real TCP stack
//   produces only occasionally: a header split across two reads, several messages
//   in one read, one byte at a time, and a mid-message disconnect.
//
// RESPONSIBILITY BOUNDARY
//   Byte delivery with controlled segmentation. No framing, no protocol.
//
// OWNERSHIP
//   Owns the scripted byte stream. Copies into the caller's destination buffer,
//   as the interface requires.
//
// CONCURRENCY MODEL
//   Single-threaded.
//
// HOT-PATH STATUS
//   Test only.
//
// ALLOCATION BEHAVIOUR
//   Allocates during setup.
//
// KEY INVARIANTS
//   * The concatenation of all reads equals the appended byte stream exactly.
//   * `max_chunk` caps how much a single read may return, emulating an arbitrary
//     TCP segmentation without randomness.
//
// DESIGN ALTERNATIVES
//   * A loopback socket pair: exercises the real kernel path but reintroduces
//     nondeterminism and OS dependency into a correctness test.
// =============================================================================
#pragma once

#include <algorithm>
#include <cstddef>
#include <span>
#include <vector>

#include "mdfeed/transport/byte_stream_source.hpp"

namespace mdfeed::transport {

class FakeByteStreamSource final : public ByteStreamSource {
public:
    // max_chunk == 0 means "no artificial cap": return as much as fits.
    explicit FakeByteStreamSource(std::size_t max_chunk = 0) noexcept : max_chunk_(max_chunk) {}

    void append(std::span<const std::byte> bytes) {
        stream_.insert(stream_.end(), bytes.begin(), bytes.end());
    }

    void set_max_chunk(std::size_t n) noexcept { max_chunk_ = n; }

    // Emulates the peer closing the connection once the scripted bytes run out.
    void close_after_stream(bool enabled) noexcept { close_at_end_ = enabled; }

    [[nodiscard]] std::ptrdiff_t read(std::span<std::byte> dest) noexcept override {
        if (cursor_ >= stream_.size()) {
            if (close_at_end_) {
                open_ = false;
                return -1;
            }
            return 0;  // would block, not closed
        }
        std::size_t n = std::min(dest.size(), stream_.size() - cursor_);
        if (max_chunk_ != 0) {
            n = std::min(n, max_chunk_);
        }
        for (std::size_t i = 0; i < n; ++i) {
            dest[i] = stream_[cursor_ + i];
        }
        cursor_ += n;
        return static_cast<std::ptrdiff_t>(n);
    }

    [[nodiscard]] bool is_open() const noexcept override { return open_; }

    [[nodiscard]] std::size_t remaining() const noexcept { return stream_.size() - cursor_; }

private:
    std::vector<std::byte> stream_;
    std::size_t cursor_{0};
    std::size_t max_chunk_;
    bool close_at_end_{false};
    bool open_{true};
};

}  // namespace mdfeed::transport
