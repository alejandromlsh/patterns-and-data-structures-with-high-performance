
#include <cstdint>
#include <iostream>
#include <cassert>

// 1. Message Types
// Using a fixed uint8_t size ensures minimal footprint for the tag.
enum class MsgType : uint8_t {
    Unknown = 0,
    NewOrder = 1,
    CancelOrder = 2,
    Trade = 3
};

// 2. Network Structs
// In a real HFT environment (e.g., NASDAQ ITCH), these would typically 
// be tightly packed using `#pragma pack(1)` to mirror network layout.
struct NewOrder {
    uint64_t order_id;
    uint64_t instrument_id;
    uint32_t price;
    uint32_t quantity;
    char side;        // 'B' or 'S'
};

struct CancelOrder {
    uint64_t order_id;
    uint64_t instrument_id;
};

struct Trade {
    uint64_t trade_id;
    uint64_t order_id;
    uint32_t price;
    uint32_t quantity;
};

// 3. The Tagged Union
// alignas(64) forces the entire structure to exactly match a CPU cache line.
struct alignas(64) Message {
    MsgType type;
    
    // Anonymous union (standard in C++)
    // Ensures all payloads share the same memory space, keeping the footprint small.
    union {
        NewOrder new_order;
        CancelOrder cancel_order;
        Trade trade;
    };
};

// --- STATIC ASSERTIONS ---
// Crucial for HFT code. This proves to the compiler (and the interviewer) 
// that we haven't accidentally bloated the size or broken cache alignment.
static_assert(sizeof(Message) == 64, "Message must be exactly 64 bytes (cache line size)!");
static_assert(alignof(Message) == 64, "Message must be aligned to 64 bytes!");


// 4. The Event Handler / Dispatcher
class OrderDispatcher {
public:
    // dispatch() takes a const reference. In a real system, this would likely be 
    // a pointer directly into a memory-mapped ring buffer to avoid all copying.
    void dispatch(const Message& msg) noexcept {
        // A switch statement compiles to a highly efficient jump table.
        // It avoids the vtable pointer dereference required by OOP virtual functions.
        switch (msg.type) {
            case MsgType::NewOrder:
                handleNewOrder(msg.new_order);
                break;
            case MsgType::CancelOrder:
                handleCancelOrder(msg.cancel_order);
                break;
            case MsgType::Trade:
                handleTrade(msg.trade);
                break;
            default:
                // C++20/23 attribute hinting to the CPU branch predictor that 
                // this path is mathematically improbable.
                [[unlikely]] 
                handleUnknown(msg);
                break;
        }
    }

private:
    // inline and noexcept keywords prevent function call overhead 
    // and exception-handling bloat in the generated assembly.
    inline void handleNewOrder(const NewOrder& order) noexcept {
        std::cout << "[NewOrder] ID: " << order.order_id 
                  << " | Inst: " << order.instrument_id 
                  << " | Price: " << order.price 
                  << " | Qty: " << order.quantity 
                  << " | Side: " << order.side << "\n";
    }

    inline void handleCancelOrder(const CancelOrder& cancel) noexcept {
        std::cout << "[Cancel]   ID: " << cancel.order_id 
                  << " | Inst: " << cancel.instrument_id << "\n";
    }

    inline void handleTrade(const Trade& trade) noexcept {
        std::cout << "[Trade]    ID: " << trade.trade_id 
                  << " | OrderID: " << trade.order_id 
                  << " | Price: " << trade.price 
                  << " | Qty: " << trade.quantity << "\n";
    }

    inline void handleUnknown(const Message& msg) noexcept {
        std::cerr << "Received unknown message type!\n";
    }
};

// 5. Runtime Tests
int main() {
    OrderDispatcher dispatcher;

    // Simulating messages read from a socket or Lock-Free Ring Buffer
    Message msg1{};
    msg1.type = MsgType::NewOrder;
    msg1.new_order = {10001, 105, 45000, 100, 'B'};

    Message msg2{};
    msg2.type = MsgType::CancelOrder;
    msg2.cancel_order = {10001, 105};

    Message msg3{};
    msg3.type = MsgType::Trade;
    msg3.trade = {9999, 10001, 45000, 100};

    // Dispatching
    dispatcher.dispatch(msg1);
    dispatcher.dispatch(msg2);
    dispatcher.dispatch(msg3);

    return 0;
}
