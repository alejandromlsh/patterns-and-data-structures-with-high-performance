#include <iostream>
#include <string>
#include <unordered_map>
#include <vector>
#include <chrono>
#include <memory>
#include <string_view>

// ============================================================================
// DOMAIN STRUCTURES & INTERFACES (SOLID: ISP & DIP)
// ============================================================================

struct OrderAction {
    std::string_view symbol;
    uint64_t orderId;
    double price;
    uint32_t quantity;
};

// Interface for checking throttle compliance before message transmission
class IRateLimiter {
public:
    virtual ~IRateLimiter() = default;
    virtual bool allowOrder(std::string_view clientId, const OrderAction& order) = 0;
};

// Interface for updating or resetting limits dynamically (Administrative task)
class ILimiterConfiguration {
public:
    virtual ~ILimiterConfiguration() = default;
    virtual void updateThresholds(uint32_t maxRequests, std::chrono::milliseconds windowSize) = 0;
};

// ============================================================================
// CLIENT THROTTLE TRACKER (SOLID: SRP - Manages Time Invariants for One Client)
// ============================================================================

class ClientThrottler {
private:
    uint32_t maxRequestsAllowed_;
    std::chrono::milliseconds trackingWindowSize_;
    
    // Log of timestamps for successful requests made by this client
    std::vector<std::chrono::steady_clock::time_point> requestTimestampLog_;

public:
    ClientThrottler(uint32_t maxRequests, std::chrono::milliseconds windowSize)
        : maxRequestsAllowed_(maxRequests), trackingWindowSize_(windowSize) {}

    // Evaluates the sliding time window in real time
    bool evaluateAndRecordRequest(std::chrono::steady_clock::time_point currentTime) noexcept {
        // 1. Calculate the start boundary of the current sliding window
        auto windowStartBoundary = currentTime - trackingWindowSize_;

        // 2. Evict timestamps that have fallen completely outside the sliding window
        size_t validStartIndex = 0;
        while (validStartIndex < requestTimestampLog_.size() && 
               requestTimestampLog_[validStartIndex] < windowStartBoundary) {
            validStartIndex++;
        }

        if (validStartIndex > 0) {
            // Erase expired timestamps from the front to optimize vector memory layout
            requestTimestampLog_.erase(requestTimestampLog_.begin(), requestTimestampLog_.begin() + validStartIndex);
        }

        // 3. Check if the client has capacity remaining in this window
        if (requestTimestampLog_.size() < maxRequestsAllowed_) {
            requestTimestampLog_.push_back(currentTime); // Log the current request
            return true;
        }

        return false; // Throttled! Limit breached.
    }

    void modifyRules(uint32_t maxRequests, std::chrono::milliseconds windowSize) noexcept {
        maxRequestsAllowed_ = maxRequests;
        trackingWindowSize_ = windowSize;
    }
};

// ============================================================================
// CENTRAL THROTTLE CONTROLLER (SOLID: OCP, LSP, Full Encapsulation)
// ============================================================================

class NetworkThrottleController : public IRateLimiter, public ILimiterConfiguration {
private:
    std::unordered_map<std::string, ClientThrottler> clientRegistry_;
    
    // Core parameters for default tracking profiles
    uint32_t defaultMaxRequests_;
    std::chrono::milliseconds defaultWindowSize_;

public:
    NetworkThrottleController(uint32_t maxRequests, std::chrono::milliseconds windowSize)
        : defaultMaxRequests_(maxRequests), defaultWindowSize_(windowSize) {}

    // Explicitly delete copy behaviors to ensure structural registry data cannot be copied/sliced
    NetworkThrottleController(const NetworkThrottleController&) = delete;
    NetworkThrottleController& operator=(const NetworkThrottleController&) = delete;
    NetworkThrottleController(NetworkThrottleController&&) noexcept = default;
    NetworkThrottleController& operator=(NetworkThrottleController&&) noexcept = default;

    // --- IRateLimiter Implementation ---
    bool allowOrder(std::string_view clientId, const OrderAction& order) override {
        if (clientId.empty()) return false;

        std::string clientKey(clientId);
        auto currentTime = std::chrono::steady_clock::now();

        // Find existing client profile or create a new one using default parameters
        auto it = clientRegistry_.find(clientKey);
        if (it == clientRegistry_.end()) {
            auto placement = clientRegistry_.emplace(
                clientKey, ClientThrottler(defaultMaxRequests_, defaultWindowSize_)
            );
            it = placement.first;
        }

        // Delegate mathematical processing to the individual client instance (SRP)
        if (it->second.evaluateAndRecordRequest(currentTime)) {
            std::cout << "[Limiter] ACCEPTED: Client '" << clientId << "' sent Order ID " 
                      << order.orderId << " for " << order.symbol << "\n";
            return true;
        }

        std::cerr << "[RATE BREACH] REJECTED: Client '" << clientId << "' throttled on Order ID " 
                  << order.orderId << ". Rate limit exceeded!\n";
        return false;
    }

    // --- ILimiterConfiguration Implementation ---
    void updateThresholds(uint32_t maxRequests, std::chrono::milliseconds windowSize) override {
        defaultMaxRequests_ = maxRequests;
        defaultWindowSize_ = windowSize;
        
        // Dynamically cascading configuration updates to all existing clients (OCP compliance)
        for (auto& [id, throttler] : clientRegistry_) {
            throttler.modifyRules(maxRequests, windowSize);
        }
    }
};

// ============================================================================
// ASSESSMENT ENTRY POINT & SIMULATION
// ============================================================================

int main() {
    // 1. Setup limiter: Allow a max of 3 requests per 100 milliseconds per client
    auto rateLimiter = std::make_unique<NetworkThrottleController>(3, std::chrono::milliseconds(100));
    
    IRateLimiter& outboundGuard = *rateLimiter;

    std::cout << "--- Outbound Rate Limiter Guard Shield Initialized ---\n\n";

    // 2. Simulating Strategy Desk sending rapid order packets
    std::string_view algoDeskId = "Arbitrage_Bot_01";

    outboundGuard.allowOrder(algoDeskId, OrderAction{"AAPL", 5001, 175.20, 100});
    outboundGuard.allowOrder(algoDeskId, OrderAction{"AAPL", 5002, 175.25, 50});
    outboundGuard.allowOrder(algoDeskId, OrderAction{"AAPL", 5003, 175.22, 200});

    // 4th request within the same 100ms window -> Must be safely blocked
    outboundGuard.allowOrder(algoDeskId, OrderAction{"AAPL", 5004, 175.30, 150});

    // 3. Simulating a brief delay (pause processing for 110ms to clear the sliding window)
    std::cout << "\n[System] Strategy bot sleeping for 110 milliseconds to reset window capacity...\n";
    struct timespec ts;
    ts.tv_sec = 0;
    ts.tv_nsec = 110000000; // 110ms
    nanosleep(&ts, nullptr);
    std::cout << "[System] Resuming order transmissions...\n\n";

    // Request should pass cleanly now since the timestamp sliding window log has reset
    outboundGuard.allowOrder(algoDeskId, OrderAction{"AAPL", 5005, 175.18, 90});

    return 0;
}
