#pragma once
// ---------------------------------------------------------------------------
// order_command.hpp
//
// OrderCommand is the *internal intent* object that flows from strategy/OMS
// threads into the ExchangeSession. It is immutable once constructed and
// carries no protocol/wire knowledge -- that is MessageEncoder's job.
// ---------------------------------------------------------------------------
#include "types.hpp"
#include <variant>

namespace gw {

struct NewOrderRequest {
    ClientOrderId client_order_id;
    InstrumentId  instrument_id;
    Side          side;
    PriceTicks    price;
    Quantity      quantity;
    TimeInForce   tif;
};

struct CancelRequest {
    ClientOrderId   client_order_id;
    ExchangeOrderId exchange_order_id{0}; // 0 if not yet known / protocol allows cid-only cancel
};

struct ReplaceRequest {
    ClientOrderId   client_order_id;
    ExchangeOrderId exchange_order_id{0};
    PriceTicks      new_price;
    Quantity        new_quantity;
};

struct MassCancelRequest {
    InstrumentId instrument_id{0}; // 0 == "all instruments on this session"
};

// A single immutable command. `priority` is assigned by the producer or a
// policy at admission time; the scheduler never mutates it.
struct OrderCommand {
    CommandKind kind{CommandKind::NewOrder};
    Priority    priority{Priority::NewOrder};
    TimePoint   enqueue_time{};
    RequestId   request_id{0};

    std::variant<NewOrderRequest, CancelRequest, ReplaceRequest, MassCancelRequest> payload{};

    [[nodiscard]] ClientOrderId clientOrderId() const noexcept {
        switch (kind) {
            case CommandKind::NewOrder: return std::get<NewOrderRequest>(payload).client_order_id;
            case CommandKind::Cancel:   return std::get<CancelRequest>(payload).client_order_id;
            case CommandKind::Replace:  return std::get<ReplaceRequest>(payload).client_order_id;
            default: return 0;
        }
    }
};

} // namespace gw
