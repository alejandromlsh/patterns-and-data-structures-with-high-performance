#include <iostream>
#include <string>
#include <unordered_map>
#include <memory>
#include <vector>
#include <cmath>
#include <stdexcept>
#include <string_view>

// ============================================================================
// DOMAIN STRUCTURES & INTERFACES (SOLID: ISP & DIP)
// ============================================================================

struct TradeEvent {
    std::string_view symbol;
    double price;
    uint32_t quantity;
};

// Interface for metrics consumption (Allows extending metrics systems smoothly)
class IMetricsObserver {
public:
    virtual ~IMetricsObserver() = default;
    virtual void onTradeUpdate(const TradeEvent& trade) = 0;
};

// Interface for querying processed metric states cleanly
class IMetricsQueryEngine {
public:
    virtual ~IMetricsQueryEngine() = default;
    virtual double getVWAP(std::string_view symbol) const = 0;
    virtual double getVolatility(std::string_view symbol) const = 0;
};

// ============================================================================
// CORE METRICS COMPUTER (SOLID: SRP - Manages Math Invariants for One Asset)
// ============================================================================

class SecurityMetricsTracker {
private:
    uint64_t totalVolume_{0};
    double totalTradedValue_{0.0};
    
    // Volatility tracking via constant time Welford's algorithm for running variance
    uint64_t tradeCount_{0};
    double priceMean_{0.0};
    double priceM2_{0.0}; 

public:
    SecurityMetricsTracker() = default;

    // Updates state in O(1) time without keeping an array of past trades
    void recordTrade(double price, uint32_t quantity) noexcept {
        if (quantity == 0) return;

        // 1. Accumulate VWAP components
        totalVolume_ += quantity;
        totalTradedValue_ += (price * quantity);

        // 2. Accumulate Volatility components (Running Variance)
        tradeCount_++;
        double delta = price - priceMean_;
        priceMean_ += delta / tradeCount_;
        double delta2 = price - priceMean_;
        priceM2_ += delta * delta2;
    }

    [[nodiscard]] double calculateVWAP() const noexcept {
        if (totalVolume_ == 0) return 0.0;
        return totalTradedValue_ / totalVolume_;
    }

    [[nodiscard]] double calculateVariance() const noexcept {
        if (tradeCount_ < 2) return 0.0;
        return priceM2_ / (tradeCount_ - 1); // Sample variance
    }

    [[nodiscard]] double calculateVolatility() const noexcept {
        return std::sqrt(calculateVariance()); // Standard deviation
    }
};

// ============================================================================
// CENTRAL MONITOR SYSTEM (SOLID: OCP, LSP, Encapsulation)
// ============================================================================

class MarketMetricsMonitor : public IMetricsObserver, public IMetricsQueryEngine {
private:
    // Fully encapsulated state container mapping ticker symbols to specific math trackers
    std::unordered_map<std::string, SecurityMetricsTracker> metricsRegistry_;

public:
    MarketMetricsMonitor() = default;

    // Explicitly delete copy behaviors to prevent expensive slicing/copying of real-time state
    MarketMetricsMonitor(const MarketMetricsMonitor&) = delete;
    MarketMetricsMonitor& operator=(const MarketMetricsMonitor&) = delete;
    MarketMetricsMonitor(MarketMetricsMonitor&&) noexcept = default;
    MarketMetricsMonitor& operator=(MarketMetricsMonitor&&) noexcept = default;

    // --- IMetricsObserver Implementation ---
    void onTradeUpdate(const TradeEvent& trade) override {
        if (trade.symbol.empty()) return;
        
        // Lookup or implicitly construct the specific security tracker in O(1)
        // using string casting strictly when allocating new keys
        metricsRegistry_[std::string(trade.symbol)].recordTrade(trade.price, trade.quantity);
    }

    // --- IMetricsQueryEngine Implementation (Const-Correct Safe Queries) ---
    [[nodiscard]] double getVWAP(std::string_view symbol) const override {
        auto it = metricsRegistry_.find(std::string(symbol));
        if (it == metricsRegistry_.end()) {
            return 0.0; 
        }
        return it->second.calculateVWAP();
    }

    [[nodiscard]] double getVolatility(std::string_view symbol) const override {
        auto it = metricsRegistry_.find(std::string(symbol));
        if (it == metricsRegistry_.end()) {
            return 0.0;
        }
        return it->second.calculateVolatility();
    }
};

// ============================================================================
// ASSESMENT ENTRY POINT & VERIFICATION
// ============================================================================

int main() {
    // 1. Instantiating via Interface segregation (DIP)
    auto monitor = std::make_unique<MarketMetricsMonitor>();
    
    // Cast to reference paths for execution and decoupled querying
    IMetricsObserver& feedInput = *monitor;
    const IMetricsQueryEngine& queryAPI = *monitor;

    std::cout << "--- Initializing Real-Time Metrics Pipeline ---\n\n";

    // 2. Simulating a stream of trades for asset: AAPL
    std::cout << "[Feed] Simulating trades for AAPL...\n";
    feedInput.onTradeUpdate(TradeEvent{"AAPL", 150.0, 100});
    feedInput.onTradeUpdate(TradeEvent{"AAPL", 152.0, 300});
    feedInput.onTradeUpdate(TradeEvent{"AAPL", 148.0, 200});

    // 3. Query calculations
    std::cout << "\n--- Current Metrics Output ---" << "\n";
    std::cout << "AAPL VWAP:       $" << queryAPI.getVWAP("AAPL") << "\n";
    std::cout << "AAPL Volatility:  " << queryAPI.getVolatility("AAPL") << " (Price Dev)\n\n";

    // 4. Simulating trades for alternative asset to prove multi-asset encapsulation
    std::cout << "[Feed] Simulating trades for high-volatility NVDA...\n";
    feedInput.onTradeUpdate(TradeEvent{"NVDA", 800.0, 10});
    feedInput.onTradeUpdate(TradeEvent{"NVDA", 850.0, 15});
    feedInput.onTradeUpdate(TradeEvent{"NVDA", 720.0, 12});

    std::cout << "\n--- Current Metrics Output ---" << "\n";
    std::cout << "NVDA VWAP:       $" << queryAPI.getVWAP("NVDA") << "\n";
    std::cout << "NVDA Volatility:  " << queryAPI.getVolatility("NVDA") << "\n";

    return 0;
}
