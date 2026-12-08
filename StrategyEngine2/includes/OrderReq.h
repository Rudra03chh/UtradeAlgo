#pragma once
/**
 * includes/OrderReq.h
 * Shared plain-data structs. No muTrade dependency.
 */
#include "apiDataTypes.h"
#include <cstdint>
#include <string>
#include <vector>

using OrderHandle = int;
static constexpr OrderHandle INVALID_ORDER_HANDLE = -1;

// Output of signal / hedge / exit blocks
struct OrderReq {
    int         strategyId  = 0;
    SIGNED_LONG symbol      = 0;
    int         lotMultiple = 0;     // +N buy N lots, -N sell N lots
    SIGNED_LONG exactQty    = 0;     // >0 overrides lotMultiple (squareOff)
    SIGNED_LONG limitPx     = 0;     // paise; 0 = auto bid/ask
    bool        waitForFill = true;  // false = always place (hedge default)
    std::string tag;
    int         priority    = 0;
    // When true: StrategyBase tracks PM progress toward this qty target.
    // Computes remaining = exactQty - |PM.netQty| each batch and caps to
    // min(batchLots * lotSize, remaining). Signals done when remaining = 0.
    // Used for entry orders only; leave false for squareoff / hedge orders.
    bool        trackTarget = false;
    // When true: dispatched to a resting DAY-validity pool (built via
    // StrategyBase::buildOrderPoolDay) instead of the default IOC pool —
    // the order sits in the book at limitPx instead of being cancelled
    // immediately if not marketable. Used by GammaShorting V5's passive
    // leg-race entry; every other strategy leaves this false (IOC).
    bool        restingDay = false;
    // When true: dispatched to a true MARKET+IOC pool (built via
    // StrategyBase::buildOrderPoolMarket) instead of the default marketable-
    // LIMIT-at-touch IOC pool — no price ceiling/floor at all, sweeps as
    // much of the book as needed to fill the requested qty right now.
    // Mutually exclusive with restingDay. Used by sendAggressive's leg-sync
    // catch-up (see GS5 exit's onFill), where guaranteeing the full qty
    // fills instantly matters more than capping the worst-case price.
    bool        marketOrder = false;
};

// Add these constants below the struct:
static constexpr int PRIORITY_SIGNAL = 0;   // signal orders
static constexpr int PRIORITY_HEDGE  = 2;   // hedge orders (higher = first)
static constexpr int PRIORITY_EXIT   = 1;   // exit/squareoff (highest)

// Completed OHLCV bar from Logger
struct Candle {
    SIGNED_LONG sym       = 0;
    int         periodMin = 0;
    int64_t     openTime  = 0;
    int64_t     closeTime = 0;
    double      open=0, high=0, low=0, close=0;
    SIGNED_LONG volume    = 0;
    bool        isComplete = false;
};

// Live position snapshot per (strategyId, symbol)
struct Position {
    SIGNED_LONG sym        = 0;
    SIGNED_LONG netQty     = 0;    // + long, - short
    double      avgEntryPx = 0.0;  // rupees
    SIGNED_LONG pendingQty = 0;    // abs qty in live unconfirmed orders
};

// Fill event passed to exit blocks
struct FillInfo {
    int         strategyId = 0;
    SIGNED_LONG sym        = 0;
    SIGNED_LONG fillPx     = 0;    // paise
    SIGNED_LONG fillQty    = 0;
    SIGNED_LONG cumQty     = 0;
    bool        isPartial  = false;
    std::string tag;
    // Order identifiers + timestamps, for the per-fill trade log (see
    // Logger/FillLogger.h). Populated in StrategyBase::onFilled/onPartialFill
    // from API2::OrderConfirmation — empty/0 in the Test_Engine mock harness,
    // which has no real OrderConfirmation to read these from.
    std::string appOrderId;        // OrderConfirmation::getClOrderId()
    std::string exchangeOrderId;   // OrderConfirmation::getExchangeOrderId()
    int64_t     orderThrownMs = 0; // wall-clock ms when this order was SENT (_placeOne)
    int64_t     orderGenMs    = 0; // wall-clock ms from getExchangeEntryTime() (epoch secs*1000)
};

// CE + PE symbol ID pair for option chains
struct StrikePair {
    SIGNED_LONG ceId = 0;
    SIGNED_LONG peId = 0;
    bool valid() const { return ceId > 0 && peId > 0; }
};

// Returned by sendBurst
struct BurstResult {
    bool        ok   = false;
    OrderHandle leg1 = INVALID_ORDER_HANDLE;
    OrderHandle leg2 = INVALID_ORDER_HANDLE;
    OrderHandle leg3 = INVALID_ORDER_HANDLE;
};