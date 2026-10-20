// =============================================================================
// mdfeed/publish/spsc_ring.hpp
//
// PURPOSE
//   A bounded, wait-free single-producer/single-consumer ring buffer for handing
//   published events to a consumer thread without locks or allocation.
//
// RESPONSIBILITY BOUNDARY
//   A MECHANISM for cross-thread handover of trivially copyable values. It is not
//   an event router (it does not decide who receives what), it is not a Disruptor
//   (no multi-consumer sequence barriers, no batch claim), and it is not a general
//   MPMC queue. Building any of those here would be scope creep; see the
//   discussion in publisher.hpp.
//
// OWNERSHIP
//   Owns a fixed array of slots. `push` COPIES the value into a slot and `pop`
//   copies it out. Ownership is transferred by the release/acquire pair, not by
//   pointers: at no point do the two threads share a pointer to mutable state.
//   This is why the payload must own its data — pushing a span or a pointer into a
//   producer-owned buffer would reintroduce exactly the race the queue is meant to
//   remove.
//
// CONCURRENCY MODEL
//   Exactly one producer thread calls push(); exactly one consumer thread calls
//   pop(). Any other usage is undefined — enforce it by wiring, not by hope.
//
//   Memory ordering, which is the part worth being precise about:
//     * The producer writes the slot, then publishes `write_index_` with
//       `memory_order_release`. Release ensures the slot's bytes are visible to any
//       thread that observes the new index; it forbids the compiler and CPU from
//       moving the slot store after the index store.
//     * The consumer reads `write_index_` with `memory_order_acquire`. Acquire
//       ensures that everything the producer wrote before its release store is
//       visible afterwards. Release/acquire on the *same* variable is what creates
//       the synchronises-with edge; a relaxed load here would be a real bug on a
//       weakly ordered CPU (aarch64) even though it happens to work on x86.
//     * Each side loads *its own* index with `memory_order_relaxed`: it is the only
//       writer of that index, so no ordering with respect to other threads is
//       needed and relaxed avoids a pointless fence.
//     * seq_cst everywhere would also be correct and is the safe default when
//       unsure; on x86 it costs a locked instruction / full fence on stores, which
//       is measurable at millions of events per second.
//
//   False sharing: the two indices are separated by `alignas(kCacheLine)` padding.
//   Without it, producer and consumer write into the same 64-byte line, and every
//   push invalidates the consumer's copy of the line (and vice versa) — the classic
//   two-thread ping-pong that can cost an order of magnitude in throughput. The
//   `capacity`-sized slot array is likewise kept away from the indices.
//
// HOT-PATH STATUS
//   Hot when enabled. push() is: one relaxed load, one relaxed load of the peer
//   index (cached), one store to the slot, one release store.
//
// ALLOCATION BEHAVIOUR
//   None: storage is an inline std::array sized at compile time.
//
// KEY INVARIANTS
//   * Capacity must be a power of two: the modulo becomes a mask, which removes a
//     division from the hot path.
//   * The queue holds at most Capacity - 1 elements. Sacrificing one slot lets
//     "empty" and "full" be distinguished by index comparison alone, with no extra
//     size counter to keep coherent between threads.
//   * FULL-QUEUE POLICY: push() returns false and DROPS NOTHING silently. The
//     caller decides. For market data the honest choices are (a) drop and mark the
//     consumer's view stale, (b) overwrite the oldest (only valid when the consumer
//     wants "latest state", e.g. top-of-book conflation), or (c) block — which is
//     never acceptable on a feed thread, because it converts a slow consumer into
//     feed-handler latency and eventually into kernel socket-buffer overflow and
//     real packet loss. This class implements (a) and exposes a drop counter; (b)
//     is a natural variant for a conflating top-of-book channel.
//
// DESIGN ALTERNATIVES
//   * Disruptor-style multi-consumer ring with per-consumer cursors: right answer
//     when many consumers need every event with no copies. Much more machinery.
//   * A lock-free MPMC queue: needed only if there are genuinely multiple
//     producers; a market-data feed has one thread per channel, so SPSC is the
//     natural fit and is dramatically simpler to reason about.
//   * Cached peer index (read the other side's index only when the fast path says
//     the queue looks full/empty): a standard optimisation that removes most
//     cross-core loads. Left out to keep the code readable; called out here because
//     it is the first thing to add if this ever showed up in a profile.
// =============================================================================
#pragma once

#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <new>
#include <type_traits>

namespace mdfeed::publish {

// std::hardware_destructive_interference_size is the standard spelling but is not
// guaranteed to exist on every toolchain; 64 is correct for x86-64 and aarch64.
inline constexpr std::size_t kCacheLine = 64;

template <typename T, std::size_t Capacity>
class SpscRing {
    static_assert(Capacity >= 2, "capacity must be at least 2");
    static_assert((Capacity & (Capacity - 1)) == 0, "capacity must be a power of two");
    static_assert(std::is_trivially_copyable_v<T>,
                  "payload must be trivially copyable: it crosses a thread boundary as bytes "
                  "and must own all of its data");

public:
    // `value` is taken by const-reference and copied into the slot. Moving would
    // buy nothing: T is trivially copyable, so a move IS a copy.
    [[nodiscard]] bool push(const T& value) noexcept {
        const std::size_t w = write_index_.load(std::memory_order_relaxed);
        const std::size_t next = (w + 1) & kMask;
        if (next == read_index_.load(std::memory_order_acquire)) {
            ++drops_;  // producer-private counter, no synchronisation needed
            return false;
        }
        slots_[w] = value;
        write_index_.store(next, std::memory_order_release);
        return true;
    }

    [[nodiscard]] bool pop(T& out) noexcept {
        const std::size_t r = read_index_.load(std::memory_order_relaxed);
        if (r == write_index_.load(std::memory_order_acquire)) {
            return false;  // empty
        }
        out = slots_[r];
        read_index_.store((r + 1) & kMask, std::memory_order_release);
        return true;
    }

    [[nodiscard]] bool empty() const noexcept {
        return read_index_.load(std::memory_order_acquire) ==
               write_index_.load(std::memory_order_acquire);
    }

    // Approximate by nature: both indices may move while we read them. Fine for
    // metrics, never use it to make a correctness decision.
    [[nodiscard]] std::size_t size_approx() const noexcept {
        const std::size_t w = write_index_.load(std::memory_order_acquire);
        const std::size_t r = read_index_.load(std::memory_order_acquire);
        return (w - r) & kMask;
    }

    [[nodiscard]] std::uint64_t drops() const noexcept { return drops_; }
    [[nodiscard]] static constexpr std::size_t capacity() noexcept { return Capacity - 1; }

private:
    static constexpr std::size_t kMask = Capacity - 1;

    // Each index on its own cache line: see the false-sharing note above.
    alignas(kCacheLine) std::atomic<std::size_t> write_index_{0};
    alignas(kCacheLine) std::atomic<std::size_t> read_index_{0};
    alignas(kCacheLine) std::uint64_t drops_{0};
    alignas(kCacheLine) std::array<T, Capacity> slots_{};
};

}  // namespace mdfeed::publish
