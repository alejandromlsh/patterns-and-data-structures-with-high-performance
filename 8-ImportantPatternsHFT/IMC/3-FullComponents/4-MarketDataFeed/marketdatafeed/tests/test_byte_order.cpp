// =============================================================================
// tests/test_byte_order.cpp
//
// PURPOSE
//   Prove that the endian helpers are correct AND bounds-checked. These functions
//   are the only place in the project that turns bytes into integers, so every other
//   safety claim rests on them.
//
// WHY THESE TESTS EXIST
//   The tempting alternative to explicit loads is
//       const auto* h = reinterpret_cast<const Header*>(buffer);
//   which is wrong three separate ways: it ignores byte order, it assumes alignment,
//   and it violates strict aliasing (undefined behaviour, not merely unportable).
//   The tests below pin down the behaviour that replaces it.
// =============================================================================
#include <array>
#include <cstddef>
#include <cstdint>

#include "mdfeed/core/byte_order.hpp"
#include "test_framework.hpp"

namespace bo = mdfeed::byte_order;

MDFEED_TEST(round_trip_all_widths) {
    std::array<std::byte, 32> buffer{};
    const std::span<std::byte> out(buffer);

    CHECK(bo::store_u8(out, 0, 0xAB));
    CHECK(bo::store_be16(out, 1, 0x1234));
    CHECK(bo::store_be32(out, 3, 0xDEADBEEFu));
    CHECK(bo::store_be64(out, 7, 0x0123456789ABCDEFull));
    CHECK(bo::store_be_i64(out, 15, -1234567890123LL));

    const std::span<const std::byte> in(buffer);
    std::uint8_t u8 = 0;
    std::uint16_t u16 = 0;
    std::uint32_t u32 = 0;
    std::uint64_t u64 = 0;
    std::int64_t i64 = 0;
    CHECK(bo::load_u8(in, 0, u8));
    CHECK(bo::load_be16(in, 1, u16));
    CHECK(bo::load_be32(in, 3, u32));
    CHECK(bo::load_be64(in, 7, u64));
    CHECK(bo::load_be_i64(in, 15, i64));

    CHECK_EQ(u8, std::uint8_t{0xAB});
    CHECK_EQ(u16, std::uint16_t{0x1234});
    CHECK_EQ(u32, 0xDEADBEEFu);
    CHECK_EQ(u64, 0x0123456789ABCDEFull);
    CHECK_EQ(i64, -1234567890123LL);
}

MDFEED_TEST(network_byte_order_is_big_endian_on_the_wire) {
    // The wire layout must not depend on the host. Byte 0 is the most significant.
    std::array<std::byte, 4> buffer{};
    CHECK(bo::store_be32(std::span<std::byte>(buffer), 0, 0x01020304u));
    CHECK_EQ(std::to_integer<int>(buffer[0]), 0x01);
    CHECK_EQ(std::to_integer<int>(buffer[1]), 0x02);
    CHECK_EQ(std::to_integer<int>(buffer[2]), 0x03);
    CHECK_EQ(std::to_integer<int>(buffer[3]), 0x04);
}

MDFEED_TEST(loads_reject_out_of_bounds) {
    std::array<std::byte, 4> buffer{};
    const std::span<const std::byte> in(buffer);
    std::uint32_t u32 = 0;
    std::uint64_t u64 = 0;
    std::uint16_t u16 = 0;

    CHECK(bo::load_be32(in, 0, u32));       // exactly fits
    CHECK(!bo::load_be32(in, 1, u32));      // one byte past the end
    CHECK(!bo::load_be64(in, 0, u64));      // wider than the buffer
    CHECK(!bo::load_be16(in, 3, u16));      // straddles the end
    CHECK(!bo::load_be16(in, 100, u16));    // offset far beyond the end
}

MDFEED_TEST(stores_reject_out_of_bounds) {
    std::array<std::byte, 4> buffer{};
    const std::span<std::byte> out(buffer);
    CHECK(bo::store_be32(out, 0, 1));
    CHECK(!bo::store_be32(out, 2, 1));
    CHECK(!bo::store_be64(out, 0, 1));
    CHECK(!bo::store_u8(out, 4, 1));
}

MDFEED_TEST(out_of_bounds_load_leaves_destination_untouched) {
    // A failed load must not half-write its output: callers check the bool and would
    // otherwise act on a partially written value.
    std::array<std::byte, 2> buffer{};
    std::uint32_t value = 0xFFFFFFFFu;
    CHECK(!bo::load_be32(std::span<const std::byte>(buffer), 0, value));
    CHECK_EQ(value, 0xFFFFFFFFu);
}

MDFEED_TEST(unaligned_offsets_are_fine) {
    // Every load is byte-wise, so an odd offset is not a problem. A
    // reinterpret_cast-based decoder could fault or silently misread here.
    std::array<std::byte, 16> buffer{};
    CHECK(bo::store_be64(std::span<std::byte>(buffer), 3, 0xAABBCCDD11223344ull));
    std::uint64_t value = 0;
    CHECK(bo::load_be64(std::span<const std::byte>(buffer), 3, value));
    CHECK_EQ(value, 0xAABBCCDD11223344ull);
}

MDFEED_TEST(negative_prices_survive_the_wire) {
    // Prices are signed integer ticks: some products (spreads, some energy
    // contracts) legitimately trade below zero, and floating point is never used.
    std::array<std::byte, 8> buffer{};
    CHECK(bo::store_be_i64(std::span<std::byte>(buffer), 0, -1));
    std::int64_t value = 0;
    CHECK(bo::load_be_i64(std::span<const std::byte>(buffer), 0, value));
    CHECK_EQ(value, -1LL);
}

MDFEED_TEST_MAIN("byte_order")
