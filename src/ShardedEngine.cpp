// src/ShardedEngine.cpp
#include "../include/ShardedEngine.h"
#include "../include/RiskEngine.h"
#include <stdexcept>

ShardedMatchingEngine::ShardedMatchingEngine(size_t num_shards, size_t buffer_size)
    : symbol_table_(num_shards)
{
    shards_.reserve(num_shards);
    for (size_t i = 0; i < num_shards; ++i) {
        shards_.push_back(std::make_unique<ConcurrentMatchingEngine>(buffer_size));
    }
}

void ShardedMatchingEngine::startAll() {
    symbol_table_.freeze();
    for (auto& shard : shards_) {
        shard->start();
    }
}

void ShardedMatchingEngine::stopAll() {
    for (auto& shard : shards_) {
        shard->stop();
    }
}

SubmitResult ShardedMatchingEngine::submitOrder(const Order& order) {
    if (RiskEngine::checkStatelessFields(order) != RiskRejectReason::NONE) {
        return SubmitResult::INVALID_ORDER;
    }
    if (order.remaining_quantity != order.quantity) {
        return SubmitResult::INVALID_ORDER;
    }
    
    size_t shard_idx = symbol_table_.getShardIndex(order.symbol_id);
    if (shard_idx == static_cast<size_t>(-1)) {
        return SubmitResult::INVALID_SYMBOL;
    }
    if (shard_idx >= shards_.size()) {
        return SubmitResult::INVALID_SYMBOL;
    }

    ConcurrentMatchingEngine& shard = *shards_[shard_idx];

    if (!shard.getEngine().isReady()) {
        return SubmitResult::SHARD_NOT_READY;
    }

    if (!shard.submitOrder(order)) {
        return SubmitResult::QUEUE_REJECTED;
    }

    return SubmitResult::ACCEPTED;
}

const ConcurrentMatchingEngine& ShardedMatchingEngine::getShard(size_t idx) const {
    if (idx >= shards_.size()) {
        throw std::out_of_range("ShardedMatchingEngine::getShard: index out of range");
    }
    return *shards_[idx];
}