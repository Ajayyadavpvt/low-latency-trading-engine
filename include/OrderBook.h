#ifndef ORDERBOOK_H
#define ORDERBOOK_H

#include <vector>
#include <algorithm>
#include <cstdint>
#include <cstddef>
#include <utility>
#include "Order.h"
#include "Trade.h"
#include "OrderQueue.h"
#include "OrderPool.h"

enum class STPPolicy {
    NONE,
    CANCEL_NEWEST,
    CANCEL_OLDEST,
    CANCEL_BOTH
};

struct MatchResult {
    std::vector<Trade> trades;
    std::vector<Order> stp_cancelled;
    bool incoming_stp_cancelled = false;
};

struct ReplaceResult {
    bool success = false;
    std::vector<Trade> trades;
    std::uint32_t final_remaining_quantity = 0;
    std::vector<Order> stp_cancelled;
    bool incoming_stp_cancelled = false;

    ReplaceResult() = default;
    ReplaceResult(bool ok,
                  std::vector<Trade> t,
                  std::uint32_t remaining,
                  std::vector<Order> stp = {},
                  bool incoming_stp = false)
        : success(ok),
          trades(std::move(t)),
          final_remaining_quantity(remaining),
          stp_cancelled(std::move(stp)),
          incoming_stp_cancelled(incoming_stp) {}
};

class OrderBook {
public:
    explicit OrderBook(size_t pool_capacity = 2000000);

    OrderBook(const OrderBook&) = delete;
    OrderBook& operator=(const OrderBook&) = delete;

    bool addOrder(const Order& order);
    bool cancelOrder(uint64_t order_id);

    ReplaceResult replaceOrder(
        uint64_t order_id,
        double new_price,
        uint32_t new_qty,
        uint64_t new_priority_seq);

    MatchResult matchOrderDetailed(Order& incoming);

    std::vector<Trade> matchOrder(Order& incoming);

    bool getOrderById(uint64_t order_id, Order& out) const;
    bool applyFill(uint64_t order_id, uint32_t fill_qty);

    double getBestBid() const;
    double getBestAsk() const;
    size_t getOrderCount() const;
    void printBook() const;

    void setSTPPolicy(STPPolicy policy) { stp_policy_ = policy; }
    STPPolicy getSTPPolicy() const { return stp_policy_; }

private:
    struct PriceLevel {
        double price;
        OrderQueue orders;

        PriceLevel(OrderPool* pool, double p)
            : price(p), orders(pool) {}

        PriceLevel(const PriceLevel&) = delete;
        PriceLevel& operator=(const PriceLevel&) = delete;
        PriceLevel(PriceLevel&&) noexcept = default;
        PriceLevel& operator=(PriceLevel&&) noexcept = default;
    };

    std::vector<PriceLevel> bids_;
    std::vector<PriceLevel> asks_;

    uint64_t next_trade_id_;
    STPPolicy stp_policy_;
    OrderPool order_pool_;

    bool canFullyFill(const Order& incoming) const;
    bool wouldSelfTrade(const Order& incoming) const;
    size_t findBidLevel(double price) const;
    size_t findAskLevel(double price) const;
};

#endif