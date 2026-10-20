// =============================================================================
// mdfeed/core/byte_order.hpp
//
// PURPOSE
//   Bounded, alignment-safe, endian-explicit load/store helpers for reading and
//   writing wire fields out of / into a byte buffer.
//
// RESPONSIBILITY BOUNDARY
//   Byte-level access only. It knows nothing about message layout; the layout
//   lives in protocol/wire_format.hpp.
//
// OWNERSHIP
//   Non-owning. Loads take `std::span<const std::byte>`, stores take
//   `std::span<std::byte>`. The caller owns the backing storage and must keep
//   it alive for the duration of the call. A span is a pointer+size pair: it is
//   passed *by value* because copying it is two registers, and taking it by
//   const-reference would add a pointless indirection.
//
// CONCURRENCY MODEL
//   Pure functions. Safe from any thread; concurrent loads from the same buffer
//   are fine, concurrent store/load on the same bytes is not (and never happens
//   in this design: a receive buffer has a single owning thread).
//
// HOT-PATH STATUS
//   Hottest code in the project: called several times per message.
//
// ALLOCATION BEHAVIOUR
//   None.
//
// KEY INVARIANTS
//   * Every load validates `offset + sizeof(T) <= buffer.size()` and returns
//     false rather than reading out of bounds. Bounds checks are the difference
//     between a robust feed handler and a remote-code-execution bug: the bytes
//     come from the network.
//   * No `reinterpret_cast<const Header*>(ptr)` decoding anywhere. That idiom
//     is undefined behaviour twice over: it creates an object of a type that was
//     never constructed at that address (strict aliasing), and it dereferences a
//     possibly under-aligned address. Byte-wise assembly is portable, has no
//     alignment requirement, and on GCC/Clang with -O2 compiles down to a single
//     `mov` plus `bswap` anyway, so safety here is free.
//
// DESIGN ALTERNATIVES
//   * `std::memcpy` into a local + `std::byteswap` (C++23): equivalent and also
//     legal. The explicit shift-and-or form below is kept because it documents
//     the wire order in the code itself and needs no host-endianness branch.
//   * Little-endian wire format: many venues do use LE. Big-endian ("network
//     byte order") is chosen here so the reference bytes in the tests read the
//     same way as the hex dumps in the design guide.
// =============================================================================
#pragma once

#include <cstddef>
#include <cstdint>
#include <span>

namespace mdfeed::byte_order {

// ---------------------------------------------------------------------------
// Loads. All return false on truncation and leave `out` untouched.
// `out` is an out-parameter rather than an optional<T> so the hot path has no
// engaged/disengaged branch to unpack.
// ---------------------------------------------------------------------------

[[nodiscard]] inline bool load_u8(std::span<const std::byte> buf, std::size_t offset,
                                  std::uint8_t& out) noexcept {
    if (offset + 1 > buf.size()) {
        return false;
    }
    out = static_cast<std::uint8_t>(buf[offset]);
    return true;
}

[[nodiscard]] inline bool load_be16(std::span<const std::byte> buf, std::size_t offset,
                                    std::uint16_t& out) noexcept {
    if (offset + 2 > buf.size()) {
        return false;
    }
    out = static_cast<std::uint16_t>(static_cast<std::uint16_t>(buf[offset]) << 8 |
                                     static_cast<std::uint16_t>(buf[offset + 1]));
    return true;
}

[[nodiscard]] inline bool load_be32(std::span<const std::byte> buf, std::size_t offset,
                                    std::uint32_t& out) noexcept {
    if (offset + 4 > buf.size()) {
        return false;
    }
    std::uint32_t v = 0;
    for (std::size_t i = 0; i < 4; ++i) {
        v = (v << 8) | static_cast<std::uint32_t>(buf[offset + i]);
    }
    out = v;
    return true;
}

[[nodiscard]] inline bool load_be64(std::span<const std::byte> buf, std::size_t offset,
                                    std::uint64_t& out) noexcept {
    if (offset + 8 > buf.size()) {
        return false;
    }
    std::uint64_t v = 0;
    for (std::size_t i = 0; i < 8; ++i) {
        v = (v << 8) | static_cast<std::uint64_t>(buf[offset + i]);
    }
    out = v;
    return true;
}

// Signed loads go through the unsigned load and then convert. Casting an
// unsigned value whose bit pattern exceeds the signed range is well defined
// since C++20 (two's complement is mandated), so this is portable.
[[nodiscard]] inline bool load_be_i64(std::span<const std::byte> buf, std::size_t offset,
                                      std::int64_t& out) noexcept {
    std::uint64_t raw = 0;
    if (!load_be64(buf, offset, raw)) {
        return false;
    }
    out = static_cast<std::int64_t>(raw);
    return true;
}

// ---------------------------------------------------------------------------
// Stores. Used by the test/demo packet builder, which is deliberately NOT on
// the hot path: this process consumes market data, it does not publish it.
// ---------------------------------------------------------------------------

[[nodiscard]] inline bool store_u8(std::span<std::byte> buf, std::size_t offset,
                                   std::uint8_t v) noexcept {
    if (offset + 1 > buf.size()) {
        return false;
    }
    buf[offset] = static_cast<std::byte>(v);
    return true;
}

[[nodiscard]] inline bool store_be16(std::span<std::byte> buf, std::size_t offset,
                                     std::uint16_t v) noexcept {
    if (offset + 2 > buf.size()) {
        return false;
    }
    buf[offset] = static_cast<std::byte>((v >> 8) & 0xFFu);
    buf[offset + 1] = static_cast<std::byte>(v & 0xFFu);
    return true;
}

[[nodiscard]] inline bool store_be32(std::span<std::byte> buf, std::size_t offset,
                                     std::uint32_t v) noexcept {
    if (offset + 4 > buf.size()) {
        return false;
    }
    for (std::size_t i = 0; i < 4; ++i) {
        buf[offset + i] = static_cast<std::byte>((v >> (8 * (3 - i))) & 0xFFu);
    }
    return true;
}

[[nodiscard]] inline bool store_be64(std::span<std::byte> buf, std::size_t offset,
                                     std::uint64_t v) noexcept {
    if (offset + 8 > buf.size()) {
        return false;
    }
    for (std::size_t i = 0; i < 8; ++i) {
        buf[offset + i] = static_cast<std::byte>((v >> (8 * (7 - i))) & 0xFFu);
    }
    return true;
}

[[nodiscard]] inline bool store_be_i64(std::span<std::byte> buf, std::size_t offset,
                                       std::int64_t v) noexcept {
    return store_be64(buf, offset, static_cast<std::uint64_t>(v));
}

}  // namespace mdfeed::byte_order
