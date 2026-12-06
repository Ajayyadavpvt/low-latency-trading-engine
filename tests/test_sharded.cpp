// tests/test_sharded.cpp
#include <gtest/gtest.h>
#include "ShardedEngine.h"
#include "Order.h"
#include <thread>
#include <chrono>

#define SETUP_SHARDED_RISK(engine) \
    for (size_t i = 0; i < (engine).numShards(); ++i) { \
        auto& shard = const_cast<ConcurrentMatchingEngine&>((engine).getShard(i)); \
        shard.getEngineForSetup().riskEngine().setMaxPosition(10000000); \
        shard.getEngineForSetup().riskEngine().setMaxOrderSize(1000000); \
        for (uint32_t s = 0; s < 10; ++s) { \
            shard.getEngineForSetup().riskEngine().setReferencePrice(s, 100.00); \
        } \
    }

TEST(ShardedEngineTest, RoutesOrdersBySymbol) {
    ShardedMatchingEngine engine(2, 256);
    auto& table = engine.getSymbolTable();

    SymbolId btc = table.registerSymbol("BTCUSD");
    SymbolId eth = table.registerSymbol("ETHUSD");
    table.freeze();

    SETUP_SHARDED_RISK(engine);

    Order btc_buy(1, 100, OrderSide::BUY, OrderType::LIMIT, 100.0, 10, btc);
    Order eth_sell(2, 200, OrderSide::SELL, OrderType::LIMIT, 101.0, 5, eth);

    engine.startAll();
    EXPECT_TRUE(isAccepted(engine.submitOrder(btc_buy)));
    EXPECT_TRUE(isAccepted(engine.submitOrder(eth_sell)));

    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);
    while ((engine.getShard(0).getProcessedCount() < 1 ||
            engine.getShard(1).getProcessedCount() < 1) &&
           std::chrono::steady_clock::now() < deadline) {
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    engine.stopAll();

    EXPECT_EQ(engine.getShard(0).getProcessedCount(), 1);
    EXPECT_EQ(engine.getShard(1).getProcessedCount(), 1);
    EXPECT_EQ(engine.getShard(0).getEngine().getOrderCount(), 1);
    EXPECT_DOUBLE_EQ(engine.getShard(0).getEngine().getBestBid(), 100.0);
    EXPECT_EQ(engine.getShard(1).getEngine().getOrderCount(), 1);
    EXPECT_DOUBLE_EQ(engine.getShard(1).getEngine().getBestAsk(), 101.0);
}

TEST(ShardedEngineTest, InvalidSymbolRejected) {
    ShardedMatchingEngine engine(2, 256);
    auto& table = engine.getSymbolTable();
    table.freeze();

    SETUP_SHARDED_RISK(engine);

    Order bad(1, 100, OrderSide::BUY, OrderType::LIMIT, 100.0, 10, 999);
    EXPECT_FALSE(isAccepted(engine.submitOrder(bad)));
}