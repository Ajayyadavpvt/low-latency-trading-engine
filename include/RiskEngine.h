#ifndef RISKENGINE_H
#define RISKENGINE_H

#include "Order.h"
#include "SymbolId.h"

#include <cstddef>
#include <cstdint>
#include <functional>
#include <limits>
#include <unordered_map>
#include <vector>

// Forward declaration only. checkInvariant() takes a const reference.
class OrderBook;

// ---------------------------------------------------------------------------
// RiskRejectReason
// ---------------------------------------------------------------------------
enum class RiskRejectReason : uint8_t {
    NONE = 0,
    INVALID_SYMBOL,
    INVALID_QUANTITY,
    ORDER_TOO_LARGE,
    POSITION_LIMIT_EXCEEDED,
    PRICE_BAND_VIOLATION,
    INVALID_PRICE,
    STATE_VIOLATION,
    INVALID_CONFIGURATION,
    UNKNOWN,

    // ---- Appended for matching-engine integration ----
    NOTIONAL,
    STATE_CORRUPT,
    SHARD_HALTED,

    // ---- Appended for order-identity checks ----
    INVALID_ORDER_ID,     // order_id == 0
    INVALID_TRADER_ID,    // trader_id == 0
    DUPLICATE_ORDER_ID    // order_id already resting (checked by MatchingEngine)
};

// ---------------------------------------------------------------------------
// RiskEngine — per-shard pre-trade / in-flight risk gate.
// ---------------------------------------------------------------------------
class RiskEngine {
public:
    RiskEngine() = default;

    // ---------- configuration ----------
    void setMaxOrderSize(uint64_t max_qty) noexcept;
    void setMaxPosition(uint64_t max_pos) noexcept;
    void setPriceBandPct(double pct) noexcept;
    bool setReferencePrice(SymbolId symbol, double price);
    void reservePositions(std::size_t expected_pairs);

    // ---------- stateless validation (ANY thread) ----------
    static RiskRejectReason checkStatelessFields(const Order& order) noexcept;

    // ---------- side-effect-free validation (shard thread only) ----------
    RiskRejectReason validate(const Order& order) const noexcept;

    // FIX: Removed 'const' so it can set state_corrupt_ = true
    RiskRejectReason validateReplace(uint64_t old_order_id,
                                     const Order& new_order,
                                     uint32_t already_filled = 0) noexcept;

    // ---------- live state transitions (owner thread only) ----------
    bool onOrderResting(const Order& order, uint32_t remaining_qty,
                        bool enforce_limits = true) noexcept;

    bool onFill(uint64_t order_id, uint32_t fill_qty) noexcept;
    bool onOrderCancelled(uint64_t order_id, uint32_t cancelled_qty) noexcept;

    bool onImmediateFill(uint64_t trader_id, SymbolId symbol, OrderSide side,
                         uint32_t fill_qty) noexcept;

    // ---------- recovery state transitions (startup replay only) ----------
    void restoreAccepted(const Order& order, uint32_t remaining_qty) noexcept;
    void restoreFill(uint64_t order_id, uint32_t fill_qty) noexcept;
    void restoreCancelled(uint64_t order_id, uint32_t cancelled_qty) noexcept;

    // ---- Recovery counterpart for aggressor-side fills ----
    void restoreImmediateFill(uint64_t trader_id, SymbolId symbol,
                              OrderSide side, uint32_t fill_qty) noexcept;
    // ------------------------------------------------------------

    // ---------- read-only queries ----------
    int64_t getPosition(uint64_t trader_id, SymbolId symbol) const noexcept;
    bool isOrderTracked(uint64_t order_id) const noexcept;
    bool isStateCorrupt() const noexcept { return state_corrupt_; }
    bool checkInvariant(const OrderBook& book) const noexcept;

private:
    struct PositionKey {
        uint64_t trader_id;
        SymbolId symbol_id;

        bool operator==(const PositionKey& other) const noexcept {
            return trader_id == other.trader_id &&
                   symbol_id == other.symbol_id;
        }
    };

    struct PositionKeyHash {
        std::size_t operator()(const PositionKey& key) const noexcept {
            const std::size_t h1 = std::hash<uint64_t>{}(key.trader_id);
            const std::size_t h2 = std::hash<uint32_t>{}(static_cast<uint32_t>(key.symbol_id));
            return h1 ^ (h2 + static_cast<std::size_t>(0x9e3779b9) + (h1 << 6) + (h1 >> 2));
        }
    };

    struct PositionState {
        int64_t  position     = 0;
        uint64_t working_buy  = 0;
        uint64_t working_sell = 0;
    };

    struct OrderRiskInfo {
        uint64_t  trader_id    = 0;
        SymbolId  symbol_id    = 0;
        OrderSide side         = OrderSide::BUY;
        uint32_t  reserved_qty = 0;
    };

    static constexpr std::size_t MAX_SYMBOLS = 1'000'000;

    uint64_t max_order_qty_  = 1'000'000;
    uint64_t max_position_   = 10'000'000;
    double   price_band_pct_ = 5.0;

    std::vector<double>  ref_prices_;
    std::vector<uint8_t> ref_price_set_;

    std::unordered_map<PositionKey, PositionState, PositionKeyHash> positions_;
    std::unordered_map<uint64_t, OrderRiskInfo>                     order_risk_;

    bool state_corrupt_ = false;

    static RiskRejectReason checkIdentity(const Order& order) noexcept;
    RiskRejectReason checkOrderFields(const Order& order) const noexcept;

    bool applyResting(const Order& order, uint32_t remaining_qty,
                      bool enforce_limits) noexcept;
    bool applyFill(uint64_t order_id, uint32_t fill_qty) noexcept;
    bool applyCancelled(uint64_t order_id, uint32_t cancelled_qty) noexcept;

    void markStateCorrupt() noexcept { state_corrupt_ = true; }

    static bool canAddSigned(int64_t a, int64_t b, int64_t& result) noexcept;
    static bool canSubSigned(int64_t a, int64_t b, int64_t& result) noexcept;
    static bool canAddUnsigned(uint64_t a, uint64_t b, uint64_t& result) noexcept;
};

#endif // RISKENGINE_H