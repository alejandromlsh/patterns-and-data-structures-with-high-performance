#include <iostream>
#include <string>
#include <sstream>
#include <vector>
#include <unordered_map>
#include <memory>
#include <stdexcept>
#include <string_view>

// ============================================================================
// DATA DOMAIN LAYER (Encapsulated Data Invariants)
// ============================================================================

enum class Side { BUY, SELL, UNKNOWN };

struct OrderUpdate {
    std::string symbol;
    uint64_t orderId;
    Side side;
    double price;
    uint32_t quantity;
};

struct TradeMatch {
    std::string symbol;
    double price;
    uint32_t quantity;
};

// ============================================================================
// SOLID: INTERFACE SEGREGATION & DEPENDENCY INVERSION PRINCIPLES
// ============================================================================

// Interface for classes processing structured, parsed market events.
class IMarketDataListener {
public:
    virtual ~IMarketDataListener() = default;
    virtual void onOrderAdd(const OrderUpdate& order) = 0;
    virtual void onOrderDelete(uint64_t orderId) = 0;
    virtual void onTrade(const TradeMatch& trade) = 0;
};

// Interface for classes parsing raw wire data.
class IMarketDataParser {
public:
    virtual ~IMarketDataParser() = default;
    virtual void parseAndPublish(std::string_view rawMessage, IMarketDataListener& listener) = 0;
};

// ============================================================================
// SOLID: SINGLE RESPONSIBILITY PRINCIPLE (Parser Class)
// ============================================================================

class CommaSeparatedParser : public IMarketDataParser {
public:
    // Handles parsing mechanics exclusively; delegates processing downstream
    void parseAndPublish(std::string_view rawMessage, IMarketDataListener& listener) override {
        if (rawMessage.empty()) return;

        std::vector<std::string> tokens;
        std::string token;
        std::stringstream ss((std::string(rawMessage)));
        
        while (std::getline(ss, token, ',')) {
            tokens.push_back(token);
        }

        if (tokens.empty()) return;
        std::string_view msgType = tokens[0];

        try {
            if (msgType == "ADD") { // Format: ADD,SYMBOL,ORDER_ID,SIDE(B/S),PRICE,QTY
                if (tokens.size() != 6) throw std::runtime_error("Malformed ADD packet");
                
                Side side = (tokens[3] == "B") ? Side::BUY : ((tokens[3] == "S") ? Side::SELL : Side::UNKNOWN);
                OrderUpdate update{
                    tokens[1],
                    std::stoull(tokens[2]),
                    side,
                    std::stod(tokens[4]),
                    static_cast<uint32_t>(std::stoul(tokens[5]))
                };
                listener.onOrderAdd(update);
            } 
            else if (msgType == "DEL") { // Format: DEL,ORDER_ID
                if (tokens.size() != 2) throw std::runtime_error("Malformed DEL packet");
                listener.onOrderDelete(std::stoull(tokens[1]));
            } 
            else if (msgType == "TRD") { // Format: TRD,SYMBOL,PRICE,QTY
                if (tokens.size() != 4) throw std::runtime_error("Malformed TRD packet");
                TradeMatch trade{
                    tokens[1],
                    std::stod(tokens[2]),
                    static_cast<uint32_t>(std::stoul(tokens[3]))
                };
                listener.onTrade(trade);
            }
        } catch (const std::exception& e) {
            // Production note: Log to a dedicated diagnostics component rather than leaking or breaking execution
            std::cerr << "[Parser Error] Failed parsing: " << e.what() << " Msg: " << rawMessage << "\n";
        }
    }
};

// ============================================================================
// SOLID: OPEN/CLOSED PRINCIPLE (Core Feed Router Class)
// ============================================================================

class MarketDataFeedPipeline : public IMarketDataListener {
private:
    std::unique_ptr<IMarketDataParser> parser_;
    std::vector<std::shared_ptr<IMarketDataListener>> subscribers_;
    
    // Encapsulated state tracking for system auditability
    std::unordered_map<uint64_t, std::string> orderIdToSymbolMap_;

public:
    // Dependency Injection via explicit constructor
    explicit MarketDataFeedPipeline(std::unique_ptr<IMarketDataParser> parser) 
        : parser_(std::move(parser)) {}

    // Rule of 5 Implementation: Block slicing and copy behavior explicitly
    MarketDataFeedPipeline(const MarketDataFeedPipeline&) = delete;
    MarketDataFeedPipeline& operator=(const MarketDataFeedPipeline&) = delete;
    MarketDataFeedPipeline(MarketDataFeedPipeline&&) noexcept = default;
    MarketDataFeedPipeline& operator=(MarketDataFeedPipeline&&) noexcept = default;

    // Extend functionality seamlessly by attaching listeners without modifying core routing logic
    void registerSubscriber(std::shared_ptr<IMarketDataListener> subscriber) {
        if (subscriber) {
            subscribers_.push_back(subscriber);
        }
    }

    // High-level boundary processing inbound strings
    void handleIncomingNetworkPacket(std::string_view packet) {
        parser_->parseAndPublish(packet, *this);
    }

    // --- Implementation of IMarketDataListener Internal Hooks ---
    void onOrderAdd(const OrderUpdate& order) override {
        orderIdToSymbolMap_[order.orderId] = order.symbol;
        for (auto& sub : subscribers_) {
            sub->onOrderAdd(order);
        }
    }

    void onOrderDelete(uint64_t orderId) override {
        auto it = orderIdToSymbolMap_.find(orderId);
        if (it != orderIdToSymbolMap_.end()) {
            for (auto& sub : subscribers_) {
                sub->onOrderDelete(orderId);
            }
            orderIdToSymbolMap_.erase(it);
        }
    }

    void onTrade(const TradeMatch& trade) override {
        for (auto& sub : subscribers_) {
            sub->onTrade(trade);
        }
    }
};

// ============================================================================
// PRODUCTION DOWNSTREAM EXAMPLES (Subscribers implementing logic)
// ============================================================================

// Example Component 1: Volume Tracker
class RealTimeVolumeTracker : public IMarketDataListener {
private:
    uint64_t totalVolumeTraded_{0};
public:
    void onOrderAdd(const OrderUpdate&) override {} 
    void onOrderDelete(uint64_t) override {}
    
    void onTrade(const TradeMatch& trade) override {
        totalVolumeTraded_ += trade.quantity;
        std::cout << "[Volume Tracker] Matched event on " << trade.symbol 
                  << ". System running total volume: " << totalVolumeTraded_ << "\n";
    }
};

// Example Component 2: Basic Risk/Audit Logger
class OrderAuditor : public IMarketDataListener {
public:
    void onOrderAdd(const OrderUpdate& order) override {
        std::cout << "[Audit System] Book modification recorded. ID: " << order.orderId 
                  << " | " << order.symbol << " | Qty: " << order.quantity << "\n";
    }
    void onOrderDelete(uint64_t orderId) override {
        std::cout << "[Audit System] Cancellation recorded. ID: " << orderId << "\n";
    }
    void onTrade(const TradeMatch&) override {}
};