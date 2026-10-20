// =============================================================================
// mdfeed/protocol/decoder.hpp
//
// PURPOSE
//   Safe, bounded, allocation-free decoding of MDF/1 datagrams: validate the
//   packet header, then iterate the framed messages inside the payload.
//
// RESPONSIBILITY BOUNDARY
//   Bytes in, `FeedMessage` values out. The decoder deliberately does NOT:
//     * know that an order book exists;
//     * mutate any state other than its own cursor;
//     * decide what to do about a malformed packet.
//   Separating parsing from book mutation is what makes it possible to fuzz the
//   parser in isolation, to replay a captured pcap through it with no book, and
//   to reason about "the book only ever sees validated messages".
//
// OWNERSHIP
//   `PacketView::payload` and the span held by `MessageCursor` are *views into
//   the caller's receive buffer*. They must not outlive that buffer, and the
//   buffer must not be refilled while a cursor over it is alive. The decoded
//   `FeedMessage` is a copy and has no such restriction — that asymmetry is
//   intentional and is the reason FeedMessage owns its arrays.
//
// CONCURRENCY MODEL
//   Cursors are per-thread stack objects. Two threads may decode two different
//   buffers concurrently; nothing is shared.
//
// HOT-PATH STATUS
//   Hot. No virtual calls, no allocation, no exceptions, no locks.
//
// ALLOCATION BEHAVIOUR
//   Zero heap allocation.
//
// KEY INVARIANTS
//   * Every field read is bounds-checked against the payload span.
//   * A message's declared `length` must be >= kMessageHeaderSize and must not
//     run past the end of the payload.
//   * For known types the declared length must equal the exact expected size.
//   * An unknown type is skipped by its declared length and reported as
//     Status::UnknownMessageType; the cursor stays usable. This is forward
//     compatibility: a venue adding a message must not stall the feed.
//   * A framing error invalidates the cursor: after it, byte positions are
//     untrustworthy, so the remainder of the packet is abandoned.
//
// DESIGN ALTERNATIVES
//   * Callback/visitor decoding (`decode(buffer, handler)`): avoids materialising
//     a FeedMessage and is common in production for that reason. A pull-style
//     cursor is used here because it is far easier to unit-test and to drive from
//     a REPL-like test, and because the copy stays in registers/L1 anyway.
//   * Exceptions on malformed input: rejected (see core/status.hpp).
//   * Table-driven dispatch on the type byte: a good optimisation once the
//     message set grows; a switch is clearer at this size and GCC already turns
//     a dense switch into a jump table.
// =============================================================================
#pragma once

#include <cstddef>
#include <span>

#include "mdfeed/core/status.hpp"
#include "mdfeed/protocol/wire_format.hpp"

namespace mdfeed::protocol {

struct PacketView {
    PacketHeader header{};
    // Non-owning view of the message payload, valid only while the backing
    // datagram buffer is alive and unmodified.
    std::span<const std::byte> payload{};
};

// Validates magic, version and declared payload length against the actual
// datagram size. `datagram` is passed by value: a span is pointer+size.
[[nodiscard]] Status decode_packet(std::span<const std::byte> datagram, PacketView& out) noexcept;

class MessageCursor {
public:
    // `payload` must outlive the cursor. Passed by value (pointer+size).
    MessageCursor(std::span<const std::byte> payload, std::uint16_t expected_count) noexcept
        : payload_(payload), expected_count_(expected_count) {}

    [[nodiscard]] bool has_next() const noexcept {
        return valid_ && offset_ < payload_.size();
    }

    // Decodes the next message.
    //   Status::Ok                  -> `out` is populated, cursor advanced.
    //   Status::UnknownMessageType  -> `out` untouched, cursor advanced (skip).
    //   anything else               -> framing error, cursor invalidated.
    [[nodiscard]] Status next(FeedMessage& out) noexcept;

    // Call after the loop: verifies the packet's declared message_count matched
    // the number of messages actually framed. A mismatch means the packet was
    // built or truncated incorrectly and its effects should be distrusted.
    [[nodiscard]] Status finish() const noexcept;

    [[nodiscard]] std::uint16_t decoded_count() const noexcept { return decoded_count_; }
    [[nodiscard]] bool valid() const noexcept { return valid_; }

private:
    std::span<const std::byte> payload_;
    std::size_t offset_{0};
    std::uint16_t expected_count_{0};
    std::uint16_t decoded_count_{0};
    bool valid_{true};
};

// Walks the message headers of a payload WITHOUT decoding any bodies, verifying that
// every declared length stays inside the payload, that the messages tile the payload
// exactly, and that their number matches the packet header's declared count.
//
// WHY A SEPARATE PRESCAN EXISTS
//   Applying a packet must be all-or-nothing. Without a prescan, a packet whose
//   declared message count is wrong is only detected *after* its earlier messages have
//   already mutated the book, leaving a partially applied packet that cannot be rolled
//   back. The count also drives the sequence arithmetic (next expected = sequence +
//   count), so a wrong count silently shifts the whole sequence space.
//
// COST
//   One extra pass that touches 4 bytes per message in memory that was just brought
//   into L1 by the packet copy, and no decoding. That is a deliberate trade: a few
//   nanoseconds per packet to make packet application atomic and sequence arithmetic
//   trustworthy. A production system with tighter budgets could fold this into the
//   decode loop by staging mutations, which costs complexity instead.
[[nodiscard]] Status validate_payload(std::span<const std::byte> payload,
                                     std::uint16_t expected_count) noexcept;

// Decodes one message body given the *whole* message span (header included).
// Exposed for focused unit tests and for the recovery path, which frames
// messages out of a TCP stream rather than out of a datagram payload.
[[nodiscard]] Status decode_message(std::span<const std::byte> message, FeedMessage& out) noexcept;

}  // namespace mdfeed::protocol
