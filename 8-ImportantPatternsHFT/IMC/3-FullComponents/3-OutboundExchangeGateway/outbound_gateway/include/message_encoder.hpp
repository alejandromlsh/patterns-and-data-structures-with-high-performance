#pragma once
// ---------------------------------------------------------------------------
// message_encoder.hpp
//
// SPECIAL EXPLANATION:
//
// The encoder's ONLY job is: internal domain object + sequence number +
// timestamp -> exchange-specific wire bytes. It must not:
//   - decide priority (OutboundScheduler's job)
//   - perform rate limiting (HierarchicalRatePolicy's job)
//   - own or allocate sequence numbers (SequenceNumberManager's job; the
//     encoder only *stamps* a sequence it is given)
//   - mutate order lifecycle state (OrderStateStore's job)
//   - write to the socket (ITransportWriter's job)
//
// This keeps it a pure, trivially-testable function of its inputs, and lets
// you swap FIX <-> OUCH <-> a proprietary binary protocol without touching
// anything else in the pipeline.
//
// The encoding below is a deliberately simple fixed-layout binary format
// (NOT real FIX/OUCH) so the whole pipeline compiles and is unit-testable
// end-to-end. In the interview, say explicitly that a real implementation
// would build the FIX standard header (BeginString/BodyLength/MsgType/
// MsgSeqNum/SendingTime...), serialize tag=value pairs with SOH delimiters,
// and compute the trailing checksum -- or, for a binary protocol, write
// fixed fields at documented offsets with explicit endianness.
// ---------------------------------------------------------------------------
#include "order_command.hpp"
#include "types.hpp"
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>

namespace gw {

struct EncodedMessage {
    std::uint64_t outbound_sequence{0};
    CommandKind kind{CommandKind::NewOrder};
    std::uint16_t length{0};
    std::array<std::byte, 128> bytes{}; // Fixed capacity: no per-message allocation
};

class MessageEncoder {
public:
    [[nodiscard]] EncodedMessage encodeNewOrder(const NewOrderRequest& request, std::uint64_t sequence,
                                                 TimePoint /*sending_time*/) const {
        EncodedMessage message{};
        message.outbound_sequence = sequence;
        message.kind = CommandKind::NewOrder;
        message.length = writeFields(message.bytes, sequence, CommandKind::NewOrder,
                                      request.client_order_id, request.instrument_id,
                                      static_cast<std::uint8_t>(request.side), request.price,
                                      request.quantity);
        return message;
    }

    [[nodiscard]] EncodedMessage encodeCancel(const CancelRequest& request, std::uint64_t sequence,
                                               TimePoint /*sending_time*/) const {
        EncodedMessage message{};
        message.outbound_sequence = sequence;
        message.kind = CommandKind::Cancel;
        message.length = writeFields(message.bytes, sequence, CommandKind::Cancel, request.client_order_id,
                                      0, 0, 0, 0);
        return message;
    }

    [[nodiscard]] EncodedMessage encodeReplace(const ReplaceRequest& request, std::uint64_t sequence,
                                                TimePoint /*sending_time*/) const {
        EncodedMessage message{};
        message.outbound_sequence = sequence;
        message.kind = CommandKind::Replace;
        message.length = writeFields(message.bytes, sequence, CommandKind::Replace,
                                      request.client_order_id, 0, 0, request.new_price,
                                      request.new_quantity);
        return message;
    }

    [[nodiscard]] EncodedMessage encodeHeartbeat(std::uint64_t sequence, TimePoint /*sending_time*/) const {
        EncodedMessage message{};
        message.outbound_sequence = sequence;
        message.kind = CommandKind::Heartbeat;
        message.length = writeFields(message.bytes, sequence, CommandKind::Heartbeat, 0, 0, 0, 0, 0);
        return message;
    }

private:
    // Toy fixed-offset binary layout, purely so the pipeline is testable:
    // [seq:8][kind:1][client_order_id:8][instrument_id:4][side:1][price:8][qty:8]
    [[nodiscard]] static std::uint16_t writeFields(std::array<std::byte, 128>& out, std::uint64_t sequence,
                                                     CommandKind kind, ClientOrderId client_order_id,
                                                     InstrumentId instrument_id, std::uint8_t side,
                                                     PriceTicks price, Quantity quantity) {
        std::size_t offset = 0;
        auto write = [&](const void* data, std::size_t n) {
            std::memcpy(out.data() + offset, data, n);
            offset += n;
        };
        write(&sequence, sizeof(sequence));
        auto kind_byte = static_cast<std::uint8_t>(kind);
        write(&kind_byte, sizeof(kind_byte));
        write(&client_order_id, sizeof(client_order_id));
        write(&instrument_id, sizeof(instrument_id));
        write(&side, sizeof(side));
        write(&price, sizeof(price));
        write(&quantity, sizeof(quantity));
        return static_cast<std::uint16_t>(offset);
    }
};

} // namespace gw
