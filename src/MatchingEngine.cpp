#include "MatchingEngine.h"
#include "Journal.h"

#include <chrono>
#include <cmath>
#include <cstdint>
#include <limits>
#include <utility>

static std::uint64_t getEpochTimestamp() {
    using namespace std::chrono;
    return duration_cast<nanoseconds>(
        system_clock::now().time_since_epoch()).count();
}

static std::int64_t doubleToTicks(double price) {
    return static_cast<std::int64_t>(
        price * 1000000.0 + 0.5);
}

std::uint64_t MatchingEngine::nextSequence() {
    if (sequence_counter_) {
        return sequence_counter_->fetch_add(
            1,
            std::memory_order_relaxed);
    }
    return 0;
}

bool MatchingEngine::isHealthy() const {
    if (state() != EngineState::READY) {
        return false;
    }

    if (journal_ && !journal_->isHealthy()) {
        return false;
    }

    return true;
}

// ---------------------------------------------------------------------------
// Market-data helpers
// ---------------------------------------------------------------------------

void MatchingEngine::publishRejected(
    const Order& order,
    RiskRejectReason reason)
{
    if (!publisher_) {
        return;
    }

    publisher_->publish(
        OrderRejectedEvent(
            getEpochTimestamp(),
            nextSequence(),
            order.order_id,
            static_cast<std::uint32_t>(order.symbol_id),
            static_cast<std::uint32_t>(order.trader_id),
            reason));
}

void MatchingEngine::publishCancelled(
    const Order& order,
    std::uint32_t cancelled_qty,
    std::uint64_t ts)
{
    if (!publisher_) {
        return;
    }

    publisher_->publish(
        OrderCancelledEvent(
            ts,
            nextSequence(),
            order.order_id,
            static_cast<std::uint32_t>(order.symbol_id),
            static_cast<std::uint32_t>(order.trader_id),
            cancelled_qty));
}

void MatchingEngine::publishAccepted(
    const Order& resting,
    std::uint64_t ts)
{
    if (!publisher_) {
        return;
    }

    publisher_->publish(
        OrderAcceptedEvent(
            ts,
            nextSequence(),
            resting.order_id,
            static_cast<std::uint32_t>(resting.symbol_id),
            static_cast<std::uint32_t>(resting.trader_id),
            resting.side == OrderSide::BUY,
            doubleToTicks(resting.price),
            resting.quantity,
            resting.remaining_quantity,
            resting.type,
            resting.priority_seq));
}

void MatchingEngine::publishTrades(
    const std::vector<Trade>& trades,
    OrderSide aggressor_side,
    SymbolId symbol,
    std::uint64_t ts)
{
    if (!publisher_) {
        return;
    }

    const bool aggressor_is_buy = (aggressor_side == OrderSide::BUY);

    for (const auto& trade : trades) {
        std::uint64_t resting_id;
        std::uint64_t aggressor_id;
        std::uint32_t aggressor_trader;

        if (aggressor_is_buy) {
            resting_id = trade.sell_order_id;
            aggressor_id = trade.buy_order_id;
            aggressor_trader =
                static_cast<std::uint32_t>(trade.buy_trader_id);
        } else {
            resting_id = trade.buy_order_id;
            aggressor_id = trade.sell_order_id;
            aggressor_trader =
                static_cast<std::uint32_t>(trade.sell_trader_id);
        }

        publisher_->publish(
            TradeEvent(
                ts,
                nextSequence(),
                resting_id,
                aggressor_id,
                static_cast<std::uint32_t>(symbol),
                aggressor_trader,
                trade.quantity,
                doubleToTicks(trade.price),
                aggressor_is_buy));
    }
}

// ---------------------------------------------------------------------------
// Risk helpers
// ---------------------------------------------------------------------------

bool MatchingEngine::applyMatchToRisk(
    const Order& aggressor,
    const std::vector<Order>& stp_cancelled,
    const std::vector<Trade>& trades)
{
    bool ok = true;

    for (const auto& cancelled : stp_cancelled) {
        ok = risk_.onOrderCancelled(
                 cancelled.order_id,
                 cancelled.remaining_quantity) && ok;
    }

    const bool aggressor_is_buy = (aggressor.side == OrderSide::BUY);

    for (const auto& trade : trades) {
        const std::uint32_t qty =
            static_cast<std::uint32_t>(trade.quantity);

        const std::uint64_t resting_id =
            aggressor_is_buy ? trade.sell_order_id : trade.buy_order_id;

        ok = risk_.onFill(resting_id, qty) && ok;

        ok = risk_.onImmediateFill(
                 aggressor.trader_id,
                 aggressor.symbol_id,
                 aggressor.side,
                 qty) && ok;
    }

    return ok;
}

bool MatchingEngine::cancelRestingOrder(const Order& resting) {
    if (!book_.cancelOrder(resting.order_id)) {
        return false;
    }

    if (!risk_.onOrderCancelled(
            resting.order_id,
            resting.remaining_quantity)) {
        halt();
        return false; // Fail closed
    }

    publishCancelled(
        resting,
        resting.remaining_quantity,
        getEpochTimestamp());

    return true;
}

// ---------------------------------------------------------------------------
// processOrder
// ---------------------------------------------------------------------------

std::vector<Trade> MatchingEngine::processOrder(Order& order) {
    if (!isHealthy()) {
        publishRejected(order, RiskRejectReason::SHARD_HALTED);
        return {};
    }

    if (order.remaining_quantity != order.quantity) {
        publishRejected(order, RiskRejectReason::INVALID_QUANTITY);
        return {};
    }

    RiskRejectReason reason = risk_.validate(order);

    if (reason == RiskRejectReason::NONE &&
        risk_.isOrderTracked(order.order_id)) {
        reason = RiskRejectReason::DUPLICATE_ORDER_ID;
    }

    if (reason != RiskRejectReason::NONE) {
        if (reason == RiskRejectReason::STATE_CORRUPT) {
            halt();
        }
        publishRejected(order, reason);
        return {};
    }

    std::uint64_t priority_seq = 0;

    if (!tryNextPriority(priority_seq)) {
        halt();
        publishRejected(order, RiskRejectReason::SHARD_HALTED);
        return {};
    }

    order.priority_seq = priority_seq;

    MatchResult result = book_.matchOrderDetailed(order);

    const std::uint64_t ts = getEpochTimestamp();

    bool consistent = applyMatchToRisk(
        order,
        result.stp_cancelled,
        result.trades);

    Order resting;
    bool rests = false;

    if (!result.incoming_stp_cancelled &&
        order.type == OrderType::LIMIT &&
        order.remaining_quantity > 0) {

        rests = book_.getOrderById(order.order_id, resting);

        if (rests) {
            consistent =
                (resting.remaining_quantity == order.remaining_quantity) &&
                consistent;

            consistent =
                risk_.onOrderResting(
                    order,
                    order.remaining_quantity,
                    /*enforce_limits=*/false) &&
                consistent;
        } else {
            consistent = false;
        }
    }

    if (publisher_) {
        for (const auto& cancelled : result.stp_cancelled) {
            publishCancelled(
                cancelled,
                cancelled.remaining_quantity,
                ts);
        }

        publishTrades(result.trades, order.side, order.symbol_id, ts);

        if (rests) {
            publishAccepted(resting, ts);
        } else if (result.incoming_stp_cancelled) {
            // STP Cancellation Event Fix
            publishCancelled(order, order.remaining_quantity, ts);
        }
    }

    if (!consistent) {
        halt();
    }

    return std::move(result.trades);
}

// ---------------------------------------------------------------------------
// cancelOrder
// ---------------------------------------------------------------------------

bool MatchingEngine::cancelOrder(uint64_t order_id) {
    if (!isHealthy()) {
        return false;
    }

    Order old_order;

    if (!book_.getOrderById(order_id, old_order)) {
        return false;
    }

    return cancelRestingOrder(old_order);
}

// ---------------------------------------------------------------------------
// replaceOrder
// ---------------------------------------------------------------------------

ReplaceResult MatchingEngine::replaceOrder(
    uint64_t order_id,
    double new_price,
    uint32_t new_qty)
{
    if (!isHealthy()) {
        return ReplaceResult{false, {}, 0};
    }

    Order old_order;

    if (!book_.getOrderById(order_id, old_order)) {
        return ReplaceResult{false, {}, 0};
    }

    if (old_order.remaining_quantity > old_order.quantity) {
        halt();
        return ReplaceResult{false, {}, 0};
    }

    if (new_qty > 0 &&
        (!std::isfinite(new_price) || new_price <= 0.0)) {
        return ReplaceResult{false, {}, 0};
    }

    const std::uint32_t already_filled =
        old_order.quantity - old_order.remaining_quantity;

    if (new_qty == 0 || new_qty == already_filled) {
        if (!cancelRestingOrder(old_order)) {
            return ReplaceResult{false, {}, 0};
        }
        return ReplaceResult{true, {}, 0};
    }

    if (new_qty < already_filled) {
        return ReplaceResult{false, {}, 0};
    }

    Order replacement = old_order;
    replacement.price = new_price;
    replacement.quantity = new_qty;
    replacement.remaining_quantity = new_qty - already_filled;

    const RiskRejectReason reason =
        risk_.validateReplace(order_id, replacement, already_filled);

    if (reason != RiskRejectReason::NONE) {
        if (reason == RiskRejectReason::STATE_CORRUPT ||
            reason == RiskRejectReason::STATE_VIOLATION) {
            halt();
        }
        return ReplaceResult{false, {}, 0};
    }

    const bool same_price = (new_price == old_order.price);
    const bool quantity_increased = (new_qty > old_order.quantity);
    const bool loses_priority = !same_price || quantity_increased;

    std::uint64_t replacement_priority = old_order.priority_seq;

    if (loses_priority) {
        if (!tryNextPriority(replacement_priority)) {
            halt();
            return ReplaceResult{false, {}, 0};
        }
    }

    ReplaceResult result = book_.replaceOrder(
        order_id,
        new_price,
        new_qty,
        replacement_priority);

    if (!result.success) {
        return result;
    }

    const std::uint64_t ts = getEpochTimestamp();

    bool consistent = risk_.onOrderCancelled(
        order_id,
        old_order.remaining_quantity);

    consistent = applyMatchToRisk(
                     old_order,
                     result.stp_cancelled,
                     result.trades) && consistent;

    Order resting;
    bool rests = false;

    if (!result.incoming_stp_cancelled &&
        result.final_remaining_quantity > 0) {

        rests = book_.getOrderById(order_id, resting);

        if (rests) {
            consistent =
                (resting.remaining_quantity ==
                 result.final_remaining_quantity) &&
                consistent;

            consistent =
                risk_.onOrderResting(
                    resting,
                    result.final_remaining_quantity,
                    /*enforce_limits=*/false) &&
                consistent;
        } else {
            consistent = false;
        }
    }

    if (publisher_) {
        publishCancelled(old_order, old_order.remaining_quantity, ts);

        for (const auto& cancelled : result.stp_cancelled) {
            publishCancelled(
                cancelled,
                cancelled.remaining_quantity,
                ts);
        }

        publishTrades(
            result.trades,
            old_order.side,
            old_order.symbol_id,
            ts);

        if (rests) {
            publishAccepted(resting, ts);
        } else if (result.incoming_stp_cancelled) {
            publishCancelled(replacement, replacement.remaining_quantity, ts);
        }
    }

    if (!consistent) {
        halt();
    }

    return result;
}

// ---------------------------------------------------------------------------
// Recovery path
// ---------------------------------------------------------------------------

bool MatchingEngine::restoreOrder(
    const Order& order,
    uint32_t remaining_quantity)
{
    if (order.type != OrderType::LIMIT) {
        return false;
    }

    if (remaining_quantity == 0 ||
        remaining_quantity > order.quantity) {
        return false;
    }

    if (!std::isfinite(order.price) || order.price <= 0.0) {
        return false;
    }

    Order existing;

    if (book_.getOrderById(order.order_id, existing)) {
        return false;
    }

    Order restored = order;
    restored.remaining_quantity = remaining_quantity;

    if (!book_.addOrder(restored)) {
        return false;
    }

    risk_.restoreAccepted(restored, remaining_quantity);

    if (risk_.isStateCorrupt()) {
        book_.cancelOrder(restored.order_id);
        halt();
        return false;
    }

    return true;
}

bool MatchingEngine::restoreCancel(uint64_t order_id) {
    Order existing;

    if (!book_.getOrderById(order_id, existing)) {
        return false;
    }

    if (!book_.cancelOrder(order_id)) {
        return false;
    }

    risk_.restoreCancelled(order_id, existing.remaining_quantity);

    if (risk_.isStateCorrupt()) {
        halt();
        return false;
    }

    return true;
}

bool MatchingEngine::applyFill(
    uint64_t order_id,
    uint32_t fill_qty)
{
    if (!book_.applyFill(order_id, fill_qty)) {
        return false;
    }

    risk_.restoreFill(order_id, fill_qty);

    if (risk_.isStateCorrupt()) {
        halt();
        return false;
    }

    return true;
}

bool MatchingEngine::applyImmediateFill(uint64_t trader_id, SymbolId symbol, OrderSide side, uint32_t fill_qty) {
    risk_.restoreImmediateFill(trader_id, symbol, side, fill_qty);
    
    if (risk_.isStateCorrupt()) {
        halt();
        return false;
    }
    return true;
}

double MatchingEngine::getBestBid() const {
    return book_.getBestBid();
}

double MatchingEngine::getBestAsk() const {
    return book_.getBestAsk();
}

size_t MatchingEngine::getOrderCount() const {
    return book_.getOrderCount();
}

void MatchingEngine::printBook() const {
    book_.printBook();
}

void MatchingEngine::setSTPPolicy(STPPolicy policy) {
    book_.setSTPPolicy(policy);
}

STPPolicy MatchingEngine::getSTPPolicy() const {
    return book_.getSTPPolicy();
}

bool MatchingEngine::getOrderById(
    uint64_t order_id,
    Order& out) const
{
    return book_.getOrderById(order_id, out);
}