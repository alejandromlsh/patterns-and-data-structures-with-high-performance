#include <iostream>
#include <string>
#include <unordered_map>
#include <memory>
#include <cmath>
#include <stdexcept>
#include <string_view>

// ============================================================================
// DOMAIN STRUCTS & INTERFACES (SOLID: ISP & DIP)
// ============================================================================

enum class TradeSide { BUY, SELL };

struct ExecutionReport {
    std::string_view symbol;
    TradeSide side;
    double price;
    uint32_t quantity;
};

struct PositionState {
    int64_t netPosition{0};
    double realizedPnL{0.0};
    double unrealizedPnL{0.0};
    double averageBookCost{0.0};
};

// Interface for handling trade execution updates
class IExecutionHandler {
public:
    virtual ~IExecutionHandler() = default;
    virtual bool processExecution(const ExecutionReport& report) = 0;
};

// Interface for safely querying current risk states
class IPositionQueryEngine {
public:
    virtual ~IPositionQueryEngine() = default;
    virtual PositionState getPositionState(std::string_view symbol) const = 0;
    virtual double getTotalRealizedPnL() const noexcept = 0;
};

// ============================================================================
// CORE POSITION BOOK (SOLID: SRP - Manages State for a Single Ticker)
// ============================================================================

class SecurityPositionTracker {
private:
    int64_t netPosition_{0};       // Positive = Long, Negative = Short
    double realizedPnL_{0.0};      
    double averageBookCost_{0.0};  // Used to accurately determine PnL adjustments

public:
    SecurityPositionTracker() = default;

    // Updates position holdings and realized PnL using standard accounting formulas
    void updateState(TradeSide side, double price, uint32_t quantity) noexcept {
        if (quantity == 0) return;

        int64_t tradeQty = static_cast<int64_t>(quantity);
        int64_t directionalQty = (side == TradeSide::BUY) ? tradeQty : -tradeQty;

        // Determine if this trade closes or reduces an active position
        bool reducingPosition = (netPosition_ > 0 && directionalQty < 0) || 
                                 (netPosition_ < 0 && directionalQty > 0);

        if (reducingPosition) {
            // Calculate how much volume closes the position vs flips it
            int64_t closedQty = std::min(std::abs(netPosition_), tradeQty);
            double pnlSign = (netPosition_ > 0) ? 1.0 : -1.0;
            
            // Realized PnL = (Selling Price - Average Buying Cost) * Closed Quantity
            realizedPnL_ += (price - averageBookCost_) * closedQty * pnlSign;

            // If the trade completely flips the position polarity
            if (tradeQty > closedQty) {
                netPosition_ = directionalQty + (netPosition_ > 0 ? closedQty : -closedQty);
                averageBookCost_ = price;
            } else {
                netPosition_ += directionalQty;
                if (netPosition_ == 0) averageBookCost_ = 0.0;
            }
        } else {
            // Opening or adding to a position: updates the rolling average cost basis
            double currentTotalValue = std::abs(netPosition_) * averageBookCost_;
            double tradeValue = tradeQty * price;
            
            netPosition_ += directionalQty;
            averageBookCost_ = (currentTotalValue + tradeValue) / std::abs(netPosition_);
        }
    }

    void updateUnrealizedPnL(double currentMarketPrice, PositionState& state) const noexcept {
        state.netPosition = netPosition_;
        state.realizedPnL = realizedPnL_;
        state.averageBookCost = averageBookCost_;
        
        if (netPosition_ == 0) {
            state.unrealizedPnL = 0.0;
        } else {
            // Unrealized PnL = (Mark Price - Average Book Cost) * Position Size
            double pnlSign = (netPosition_ > 0) ? 1.0 : -1.0;
            state.unrealizedPnL = (currentMarketPrice - averageBookCost_) * std::abs(netPosition_) * pnlSign;
        }
    }

    [[nodiscard]] double getRealizedPnL() const noexcept { return realizedPnL_; }
    [[nodiscard]] int64_t getNetPosition() const noexcept { return netPosition_; }
};

// ============================================================================
// CENTRAL POSITION & RISK MANAGER (SOLID: OCP, LSP, Full Encapsulation)
// ============================================================================

class ExecutionPositionManager : public IExecutionHandler, public IPositionQueryEngine {
private:
    std::unordered_map<std::string, SecurityPositionTracker> portfolio_;
    
    // Risk constraints limits (Configurable to satisfy OCP)
    const int64_t maxAbsolutePositionLimit_;

public:
    // Explicit constructor defining hard risk thresholds
    explicit ExecutionPositionManager(int64_t maxPositionLimit) 
        : maxAbsolutePositionLimit_(maxPositionLimit) {}

    // Disable copy mechanics completely to guarantee tracking integrity
    ExecutionPositionManager(const ExecutionPositionManager&) = delete;
    ExecutionPositionManager& operator=(const ExecutionPositionManager&) = delete;
    ExecutionPositionManager(ExecutionPositionManager&&) noexcept = default;
    ExecutionPositionManager& operator=(ExecutionPositionManager&&) noexcept = default;

    // --- IExecutionHandler Implementation ---
    bool processExecution(const ExecutionReport& report) override {
        if (report.symbol.empty() || report.quantity == 0) return false;

        std::string symbolKey(report.symbol);
        int64_t currentHoldings = portfolio_[symbolKey].getNetPosition();
        int64_t tradeDelta = (report.side == TradeSide::BUY) ? report.quantity : -static_cast<int64_t>(report.quantity);
        
        // Pre-Execution Risk Check: Will this trade breach the risk limits?
        int64_t projectedPosition = currentHoldings + tradeDelta;
        if (std::abs(projectedPosition) > maxAbsolutePositionLimit_) {
            std::cerr << "[RISK REJECTION] Trade denied for " << report.symbol 
                      << ". Limit: " << maxAbsolutePositionLimit_ 
                      << " | Projected: " << projectedPosition << "\n";
            return false; // Safely drop the execution without corrupting state
        }

        // Commit transaction update
        portfolio_[symbolKey].updateState(report.side, report.price, report.quantity);
        return true;
    }

    // --- IPositionQueryEngine Implementation ---
    [[nodiscard]] PositionState getPositionState(std::string_view symbol) const override {
        PositionState state;
        auto it = portfolio_.find(std::string(symbol));
        if (it != portfolio_.end()) {
            // For this interview mock, we mark unrealized PnL assuming market price equals the latest cost basis
            it->second.updateUnrealizedPnL(it->second.getNetPosition() != 0 ? it->second.getNetPosition() : 0.0, state);
        }
        return state;
    }

    // High performance projection calculations mimicking HFT monitoring tools
    [[nodiscard]] PositionState getPositionStateWithMarkPrice(std::string_view symbol, double markPrice) const {
        PositionState state;
        auto it = portfolio_.find(std::string(symbol));
        if (it != portfolio_.end()) {
            it->second.updateUnrealizedPnL(markPrice, state);
        }
        return state;
    }

    [[nodiscard]] double getTotalRealizedPnL() const noexcept override {
        double grandTotal = 0.0;
        for (const auto& [symbol, tracker] : portfolio_) {
            grandTotal += tracker.getRealizedPnL();
        }
        return grandTotal;
    }
};

// ============================================================================
// ASSESSMENT ENTRY POINT & RISK VALIDATION
// ============================================================================

int main() {
    // 1. Initialize system with a strict max risk boundary of 5,000 max units per asset
    auto riskManager = std::make_unique<ExecutionPositionManager>(5000);
    
    IExecutionHandler& executionPipe = *riskManager;
    const IPositionQueryEngine& queryEngine = *riskManager;

    std::cout << "--- Trading Position Engine Active ---\n\n";

    // 2. Simulating clean executions
    std::cout << "[Exchange] Executed: BUY 2000 MSFT @ $400.00\n";
    executionPipe.processExecution(ExecutionReport{"MSFT", TradeSide::BUY, 400.00, 2000});

    std::cout << "[Exchange] Executed: BUY 2000 MSFT @ $410.00 (Adding to position)\n";
    executionPipe.processExecution(ExecutionReport{"MSFT", TradeSide::BUY, 410.00, 2000});

    // 3. Check position status and average cost basis
    PositionState msftState = riskManager->getPositionStateWithMarkPrice("MSFT", 415.00);
    std::cout << "\n--- MSFT Audit Summary ---" << "\n"
              << "Current Position:   " << msftState.netPosition << " shares\n"
              << "Average Book Cost:  $" << msftState.averageBookCost << "\n"
              << "Realized PnL:       $" << msftState.realizedPnL << "\n"
              << "Unrealized PnL:     $" << msftState.unrealizedPnL << " (At Mark $415.00)\n\n";

    // 4. Simulating a partial position liquidating trade (Generates Realized PnL)
    std::cout << "[Exchange] Executed: SELL 1000 MSFT @ $420.00 (Closing partial position)\n";
    executionPipe.processExecution(ExecutionReport{"MSFT", TradeSide::SELL, 420.00, 1000});
    
    std::cout << "MSFT Realized PnL after closing: $" << queryEngine.getPositionState("MSFT").realizedPnL << "\n\n";

    // 5. Triggering an explicit Pre-Execution Risk breach
    std::cout << "[Strategy] Attempting risky trade: BUY 3000 MSFT (Will cross 5000 max limit threshold)...\n";
    bool executionStatus = executionPipe.processExecution(ExecutionReport{"MSFT", TradeSide::BUY, 420.00, 3000});
    
    std::cout << "Trade Status: " << (executionStatus ? "ACCEPTED" : "REJECTED") << "\n";

    return 0;
}
