#include "market_feed.hpp"

int main() {
    // 1. Construct the pipeline using concrete implementations via smart pointers
    auto parser = std::make_unique<CommaSeparatedParser>();
    MarketDataFeedPipeline feedPipeline(std::move(parser));

    // 2. Register distinct specialized functional subscribers (SRP)
    auto volumeTracker = std::make_shared<RealTimeVolumeTracker>();
    auto auditor = std::make_shared<OrderAuditor>();

    feedPipeline.registerSubscriber(volumeTracker);
    feedPipeline.registerSubscriber(auditor);

    // 3. Simulating real exchange network packets
    std::cout << "--- Initializing Processing Pipeline ---\n";
    feedPipeline.handleIncomingNetworkPacket("ADD,AAPL,1001,B,175.50,500");
    feedPipeline.handleIncomingNetworkPacket("ADD,MSFT,1002,S,420.15,200");
    feedPipeline.handleIncomingNetworkPacket("TRD,AAPL,175.50,100");
    feedPipeline.handleIncomingNetworkPacket("DEL,1002");

    return 0;
}

