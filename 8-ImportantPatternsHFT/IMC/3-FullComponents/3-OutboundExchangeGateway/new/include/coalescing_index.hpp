#pragma once
// ---------------------------------------------------------------------------
// coalescing_index.hpp
//
// Coalescing means: if a newer command supersedes an older *unsent* pending
// command for the same order, keep only the newer one. Example: two replaces
// queued for the same order while throttled -> only the latest should ever
// reach the wire.
//
// Implementation note: do not physically erase from the middle of a
// FixedFifo (that requires shifting elements). Instead the scheduler marks
// the old PendingCommand as a tombstone (`cancelled = true`) and the index
// simply points at the newest live entry. Tombstones are skipped when
// draining and cost only a cheap boolean check.
// ---------------------------------------------------------------------------
#include "order_command.hpp"
#include "types.hpp"
#include <cstdint>
#include <optional>
#include <unordered_map>

namespace gw {

class CoalescingIndex {
public:
    struct Handle {
        Priority    priority;
        std::uint32_t slot;        // index within that priority's FixedFifo storage
        std::uint64_t generation;  // disambiguates slot reuse after wraparound
    };

    [[nodiscard]] std::optional<Handle> find(ClientOrderId client_order_id) const {
        auto it = latest_pending_.find(client_order_id);
        if (it == latest_pending_.end()) return std::nullopt;
        return it->second;
    }

    void insert(ClientOrderId client_order_id, Handle handle) {
        latest_pending_[client_order_id] = handle;
    }

    void erase(ClientOrderId client_order_id) {
        latest_pending_.erase(client_order_id);
    }

    void erase(const OrderCommand& command) {
        erase(command.clientOrderId());
    }

    [[nodiscard]] std::size_t size() const noexcept { return latest_pending_.size(); }

private:
    std::unordered_map<ClientOrderId, Handle> latest_pending_;
};

// Conservative default coalescing rules, expressed as a lookup so interview
// discussion can point at one place instead of scattered `if`s:
//
//   existing pending      | new command            | action
//   ---------------------------------------------------------------
//   Replace (unsent)      | Replace, same order     | replace with newest
//   Replace (unsent)      | Cancel,  same order     | tombstone replace, keep cancel
//   NewOrder (unsent)      | Cancel,  same order     | drop both locally (never touched the wire)
//   NewOrder (already sent)| Cancel,  same order     | never coalesce; send the cancel
//   Cancel (unsent)        | Replace, same order     | reject/defer the replace; order is being cancelled
//   anything               | MassCancel              | keep mass cancel; invalidate lower-priority pending per policy
//
// The line that must never be crossed: once a command has been handed to
// the transport (i.e. is "on the wire"), it can no longer be coalesced away
// locally, because the exchange may already be processing it.

} // namespace gw
