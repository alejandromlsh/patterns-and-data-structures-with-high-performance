// =============================================================================
// mdfeed/src/instrument/instrument_map.cpp — see header for the contract.
// =============================================================================
#include "mdfeed/instrument/instrument_map.hpp"

namespace mdfeed::instrument {

Status InstrumentMap::define(const protocol::FeedMessage& def) noexcept {
    if (def.instrument == kInvalidInstrumentId) {
        return Status::UnknownInstrument;
    }
    if (index_.find(def.instrument) != index_.end()) {
        return Status::DuplicateInstrument;
    }
    if (entries_.size() >= capacity_) {
        // Fixed capacity is a feature: it turns "the venue sent more instruments
        // than we provisioned" into an observable, reportable condition instead of
        // an unbounded allocation in the middle of the trading day.
        return Status::InstrumentTableFull;
    }

    InstrumentInfo info{};
    info.id = def.instrument;
    info.symbol = def.symbol;
    info.price_scale = def.price_scale;
    info.lot_size = def.lot_size;
    info.state = protocol::TradingState::PreOpen;
    info.dense_index = static_cast<std::uint32_t>(entries_.size());

    entries_.push_back(info);
    index_.emplace(def.instrument, info.dense_index);
    return Status::Ok;
}

const InstrumentInfo* InstrumentMap::find(InstrumentId id) const noexcept {
    const auto it = index_.find(id);
    if (it == index_.end()) {
        return nullptr;
    }
    return &entries_[it->second];
}

bool InstrumentMap::dense_index(InstrumentId id, std::uint32_t& out) const noexcept {
    const auto it = index_.find(id);
    if (it == index_.end()) {
        return false;
    }
    out = it->second;
    return true;
}

Status InstrumentMap::set_state(InstrumentId id, protocol::TradingState state) noexcept {
    const auto it = index_.find(id);
    if (it == index_.end()) {
        return Status::UnknownInstrument;
    }
    entries_[it->second].state = state;
    return Status::Ok;
}

}  // namespace mdfeed::instrument
