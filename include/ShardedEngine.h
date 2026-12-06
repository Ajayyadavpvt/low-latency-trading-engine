#ifndef SHARDEDENGINE_H
#define SHARDEDENGINE_H

#include <vector>
#include <memory>
#include <cstddef>
#include <cstdint>
#include "ConcurrentMatchingEngine.h"
#include "SymbolId.h"
#include "Order.h"

enum class SubmitResult : std::uint8_t {
    ACCEPTED = 0,
    INVALID_ORDER,
    INVALID_SYMBOL,
    SHARD_NOT_READY,
    QUEUE_REJECTED
};

inline constexpr bool isAccepted(SubmitResult r) noexcept {
    return r == SubmitResult::ACCEPTED;
}

class ShardedMatchingEngine {
public:
    ShardedMatchingEngine(size_t num_shards, size_t buffer_size = 256);

    ShardedMatchingEngine(const ShardedMatchingEngine&) = delete;
    ShardedMatchingEngine& operator=(const ShardedMatchingEngine&) = delete;

    void startAll();
    void stopAll();

    SubmitResult submitOrder(const Order& order);

    const ConcurrentMatchingEngine& getShard(size_t idx) const;

    SymbolTable& getSymbolTable() { return symbol_table_; }
    const SymbolTable& getSymbolTable() const { return symbol_table_; }

    size_t numShards() const { return shards_.size(); }

private:
    std::vector<std::unique_ptr<ConcurrentMatchingEngine>> shards_;
    SymbolTable symbol_table_;
};

#endif // SHARDEDENGINE_H