// =============================================================================
// tests/test_spsc_ring.cpp
//
// PURPOSE
//   Cover the OPTIONAL bounded single-producer/single-consumer ring used to hand
//   published snapshots to a consumer thread without locks.
//
// WHY THESE TESTS EXIST AND WHAT THEY CAN AND CANNOT PROVE
//   A unit test can prove the ring's *functional* contract: FIFO order, bounded
//   capacity, a full queue dropping rather than blocking or growing, and correct
//   accounting. It CANNOT prove memory-ordering correctness — a data race that only
//   manifests on a weakly ordered machine under a specific interleaving will pass a
//   deterministic test every time. That is what ThreadSanitizer, real hardware, and
//   careful reasoning about acquire/release are for, and it is the honest thing to say
//   in an interview instead of claiming the test proves thread safety.
//
//   The ordering argument in one line: the producer publishes the slot's contents with
//   a release store to the write index, and the consumer acquires that index before
//   reading the slot, so everything written before the release is visible after the
//   acquire. Same story mirrored for the read index.
//
// SCOPE NOTE
//   This is a single-purpose 100-line queue, not a Disruptor clone. "Event router" is
//   a RESPONSIBILITY (deciding who receives what); a ring buffer is an IMPLEMENTATION
//   TECHNIQUE for moving items between threads. Conflating them is how projects end
//   up with a generic MPMC framework nobody needed.
// =============================================================================
#include <cstdint>
#include <thread>

#include "mdfeed/publish/spsc_ring.hpp"
#include "test_framework.hpp"

namespace {

struct Payload {
    std::uint64_t sequence{0};
    std::int64_t price{0};
};

}  // namespace

MDFEED_TEST(push_pop_is_fifo) {
    mdfeed::publish::SpscRing<Payload, 8> ring;
    CHECK(ring.empty());
    // One slot is reserved to distinguish "full" from "empty" without a separate
    // count, so a ring of 8 slots holds 7 items. Spending one slot instead of a
    // shared counter is what keeps push/pop free of any read-modify-write.
    CHECK_EQ(ring.capacity(), std::size_t{7});

    for (std::uint64_t i = 1; i <= 5; ++i) {
        CHECK(ring.push(Payload{i, static_cast<std::int64_t>(i) * 10}));
    }
    CHECK(!ring.empty());
    CHECK_EQ(ring.size_approx(), std::size_t{5});

    for (std::uint64_t i = 1; i <= 5; ++i) {
        Payload out{};
        REQUIRE(ring.pop(out));
        CHECK_EQ(out.sequence, i);
        CHECK_EQ(out.price, static_cast<std::int64_t>(i) * 10);
    }
    CHECK(ring.empty());
    Payload none{};
    CHECK(!ring.pop(none));
}

MDFEED_TEST(full_ring_drops_and_counts_instead_of_blocking) {
    // Blocking the feed thread on a slow consumer is the worst available option: the
    // kernel socket buffer overflows and the loss becomes a sequence gap. Dropping
    // with a counter keeps the failure visible and local to the consumer.
    mdfeed::publish::SpscRing<Payload, 4> ring;  // 4 slots => 3 usable
    for (std::uint64_t i = 0; i < ring.capacity(); ++i) {
        CHECK(ring.push(Payload{i, 0}));
    }
    CHECK(!ring.push(Payload{99, 0}));
    CHECK_EQ(ring.drops(), std::uint64_t{1});
    CHECK(!ring.push(Payload{100, 0}));
    CHECK_EQ(ring.drops(), std::uint64_t{2});

    // The oldest items are still intact: dropping the newest keeps the queue's
    // contents contiguous. (Overwriting the oldest instead is a valid alternative for
    // consumers that only care about the latest state — a conflating queue.)
    Payload out{};
    REQUIRE(ring.pop(out));
    CHECK_EQ(out.sequence, std::uint64_t{0});
    CHECK(ring.push(Payload{5, 0}));  // space freed by the pop
}

MDFEED_TEST(indices_wrap_correctly_over_many_cycles) {
    // Power-of-two capacity means the wrap is a mask, not a modulo. This test walks
    // the indices around many times to catch an off-by-one in the mask.
    mdfeed::publish::SpscRing<Payload, 4> ring;
    for (std::uint64_t i = 0; i < 1000; ++i) {
        CHECK(ring.push(Payload{i, 0}));
        Payload out{};
        REQUIRE(ring.pop(out));
        CHECK_EQ(out.sequence, i);
    }
    CHECK(ring.empty());
    CHECK_EQ(ring.drops(), std::uint64_t{0});
}

MDFEED_TEST(single_producer_single_consumer_threads_preserve_order) {
    // Not a proof of correctness (see the header comment), but it does exercise the
    // real two-thread path and would catch a gross error such as a missing mask or an
    // index updated before the payload is written.
    constexpr std::uint64_t kCount = 20'000;
    mdfeed::publish::SpscRing<Payload, 1024> ring;

    std::uint64_t received = 0;
    bool order_violation = false;

    std::thread consumer([&] {
        std::uint64_t expected = 0;
        while (received < kCount) {
            Payload out{};
            if (!ring.pop(out)) {
                std::this_thread::yield();
                continue;
            }
            if (out.sequence != expected) {
                order_violation = true;
            }
            ++expected;
            ++received;
        }
    });

    for (std::uint64_t i = 0; i < kCount;) {
        if (ring.push(Payload{i, static_cast<std::int64_t>(i)})) {
            ++i;
        } else {
            std::this_thread::yield();  // ring full: retry, do not drop, for this test
        }
    }
    consumer.join();

    CHECK_EQ(received, kCount);
    CHECK(!order_violation);
}

MDFEED_TEST_MAIN("spsc_ring")
