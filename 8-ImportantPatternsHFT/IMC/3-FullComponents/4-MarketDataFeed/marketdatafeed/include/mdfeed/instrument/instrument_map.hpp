// =============================================================================
// mdfeed/instrument/instrument_map.hpp
//
// PURPOSE
//   Maps the venue's numeric instrument identifier to a dense local index, and
//   stores the static reference data that arrives on the feed (symbol, price
//   scale, lot size, trading state).
//
// RESPONSIBILITY BOUNDARY
//   Identifier translation and reference data. It does not own order books; the
//   pipeline owns a parallel array of books addressed by the dense index this
//   class hands out. Keeping the two separate means the book knows nothing about
//   symbology, and the map knows nothing about depth.
//
// OWNERSHIP
//   Owns its entries. Returns `const InstrumentInfo*` (or a dense index), never a
//   mutable handle, so no caller can quietly change reference data behind the
//   pipeline's back. The pointer is stable for the lifetime of the map because
//   capacity is fixed at construction and entries are never erased intraday —
//   a deliberate simplification that removes a whole class of dangling-pointer
//   bugs.
//
// CONCURRENCY MODEL
//   Written only by the feed thread while processing instrument definitions.
//   If a second thread needed read access, the production answer is a
//   copy-on-write pointer swap at start of day rather than a lock on the hot
//   path.
//
// HOT-PATH STATUS
//   Hot for lookup (once per order message), cold for insertion (once per
//   instrument, at start of day).
//
// ALLOCATION BEHAVIOUR
//   One reservation at construction. No per-lookup allocation.
//
// KEY INVARIANTS
//   * Instrument IDs are unique; a second definition for the same ID is reported
//     as Status::DuplicateInstrument rather than silently overwriting, because a
//     silent overwrite would desynchronise the dense index from the book array.
//   * A dense index, once assigned, never changes.
//   * kInvalidInstrumentId is never inserted.
//
// DESIGN ALTERNATIVES
//   * std::unordered_map<InstrumentId, InstrumentInfo> only: simplest, but the
//     hot path then hashes and chases a pointer for every message, and books
//     cannot live in a contiguous array indexed by a small integer.
//   * Direct array indexed by instrument ID: O(1) with no hashing at all, which
//     is what a venue with small dense IDs allows and what a latency-focused
//     build should use. Rejected as the default because IDs are venue-defined and
//     can be sparse 32/64-bit values.
//   * Perfect hash built at start of day from the instrument-definition set: the
//     production sweet spot, since the universe is known before the open.
// =============================================================================
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <unordered_map>
#include <vector>

#include "mdfeed/core/status.hpp"
#include "mdfeed/core/types.hpp"
#include "mdfeed/protocol/wire_format.hpp"

namespace mdfeed::instrument {

struct InstrumentInfo {
    InstrumentId id{kInvalidInstrumentId};
    std::array<char, protocol::kSymbolLength> symbol{};
    std::uint32_t price_scale{0};
    std::uint32_t lot_size{0};
    protocol::TradingState state{protocol::TradingState::PreOpen};
    std::uint32_t dense_index{0};
};

class InstrumentMap {
public:
    explicit InstrumentMap(std::size_t capacity = 64) : capacity_(capacity) {
        entries_.reserve(capacity);
        index_.reserve(capacity * 2);
    }

    // `def` is taken by const-reference: it is ~96 bytes, and this call does not
    // need its own copy — it extracts the fields it stores.
    [[nodiscard]] Status define(const protocol::FeedMessage& def) noexcept;

    // Returns nullptr when unknown. A pointer rather than a reference so the
    // "not found" case is representable without exceptions or sentinels.
    [[nodiscard]] const InstrumentInfo* find(InstrumentId id) const noexcept;

    [[nodiscard]] bool dense_index(InstrumentId id, std::uint32_t& out) const noexcept;

    [[nodiscard]] Status set_state(InstrumentId id, protocol::TradingState state) noexcept;

    [[nodiscard]] std::size_t size() const noexcept { return entries_.size(); }
    [[nodiscard]] std::size_t capacity() const noexcept { return capacity_; }

    [[nodiscard]] const InstrumentInfo& at_dense(std::uint32_t dense) const noexcept {
        return entries_[dense];
    }

private:
    std::size_t capacity_;
    std::vector<InstrumentInfo> entries_;
    std::unordered_map<InstrumentId, std::uint32_t> index_;
};

}  // namespace mdfeed::instrument
