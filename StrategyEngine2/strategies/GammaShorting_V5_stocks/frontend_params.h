#pragma once
/**
 * strategies/GammaShorting_V5_stocks/frontend_params.h
 * Label format: "fieldName-GammaShortingv5stocks"
 *
 * Stock-options variant of GammaShorting_v5 (see signal/GammaShorting_v5.h
 * for the zone-entry/leg-race writeup — identical here). Index options
 * (NIFTY etc.) have one uniform strike gap and one uniform lot size, so V5
 * takes both as frontend params. Individual stocks each have their OWN
 * strike gap and lot size, so here both are resolved PROGRAMMATICALLY
 * instead and are deliberately NOT in GS5_STOCKS_PARAM_LIST:
 *   - strikeStep: looked up per-underlying from StrikeGaps.csv (symbol,
 *     instrument,min_strike_gap — see signal/GammaShorting_V5_stocks.h's
 *     _loadStrikeGaps()/onSetup) instead of one fixed frontend value.
 *   - lotSize: read straight off the traded symbol's own SymbolStaticData
 *     (ctx.lotSizeOf(...), StrategyBase.h) instead of a fixed frontend
 *     value.
 * Both remain plain runtime fields on Params (defaulting to 0) so every
 * existing GS5 decision/exit/hedge call site that reads _p.strikeStep /
 * _p.lotSize keeps working unchanged — only WHO sets them, and from where,
 * differs. signal/GammaShorting_V5_stocks.h's onSetup sets both before any
 * other block's onTick/onExecute/onFill can read them (signal blocks'
 * onSetup runs before hedge/decision/exit's — StrategyBase::_runSetup).
 */
#include "apiDataTypes.h"
#include "../../includes/StrategyBase.h"

//           C++ type       field name          default
#define GS5_STOCKS_PARAM_LIST(F)                                     \
    F(SIGNED_LONG, symbolIdCE,      0    )                         \
    F(SIGNED_LONG, symbolIdPE,      0    )                         \
    F(SIGNED_LONG, strikesRange,    10   ) /* ± N strikes        */ \
    F(SIGNED_LONG, entryHour,       9    )                         \
    F(SIGNED_LONG, entryMin,        17   )                         \
    F(SIGNED_LONG, qty,             65   ) /* fallback if notional=0 */ \
    F(SIGNED_LONG, notional,        75000000) /* 7.5Cr; if >0, overrides qty */ \
    F(SIGNED_LONG, entrySliceLots,  20   ) /* lots per entry batch; 0=all at once */ \
    F(SIGNED_LONG, askBidSpreadPct, 100  ) /* 0-300: 0=ask-spread,100=ask,200=bid,300=bid-spread */ \
    F(SIGNED_LONG, slippageDiffPct, 1   ) /* max (ask-bid)/ask %, per leg, still safe to rest passively on */ \
    F(SIGNED_LONG, hedgeCooldownSec,30   )                         \
    F(SIGNED_LONG, rateX1000,       65   ) /* 6.5% risk-free     */ \
    F(SIGNED_LONG, exitHour,        15   )                         \
    F(SIGNED_LONG, exitMin,         20   )                         \
    F(SIGNED_LONG, maxLossPoints,   50000) /* rupees stop-loss   */ \
    F(SIGNED_LONG, batchLots,       20   ) /* lots per exit step */ \

// squareoffGammaShortingv5stocks's NAME is already fully self-descriptive,
// so it is read WITHOUT the usual suffix.
#define GS5_STOCKS_PARAM_LIST_NOSUFFIX(F)                             \
    F(SIGNED_LONG, squareoffGammaShortingv5stocks, 0) /* checkbox: true=force exit NOW */

#define GS5_STOCKS_STRATEGY_NAME "GammaShortingv5stocks"

namespace GS5Stocks {

struct Params {
#define F(type, name, def) type name = def;
    GS5_STOCKS_PARAM_LIST(F)
    GS5_STOCKS_PARAM_LIST_NOSUFFIX(F)
#undef F
    API2::AccountDetail account;

    // NOT frontend params — resolved at runtime (see file header comment
    // and signal/GammaShorting_V5_stocks.h's onSetup).
    SIGNED_LONG strikeStep = 0;   // rupees; from StrikeGaps.csv for this underlying
    SIGNED_LONG lotSize    = 0;   // from the traded symbol's own SymbolStaticData

    enum EntryMode : int { ENTRY_TIME_ONLY = 0, ENTRY_PRICE_ONLY = 1 };
    enum Zone      : int { ZONE_LOW = 0, ZONE_MID = 1, ZONE_HIGH = 2 };

    double rate() const { return rateX1000 / 1000.0; }

    // ASK-role resting leg's target price from the 0-300 askBidSpreadPct
    // dial — identical to GS5::Params::restingPx, see that file for the
    // full writeup.
    double restingPx(double ask, double bid) const {
        double spread = ask - bid;
        double pct = (double)askBidSpreadPct;
        if (pct <= 100.0)      return bid + (pct / 100.0) * spread;
        else if (pct <= 200.0) return ask - ((pct - 100.0) / 100.0) * spread;
        else                   return bid - ((pct - 200.0) / 100.0) * spread;
    }
};

inline void readParams(StrategyBase& sb, Params& p) {
#define F(type, name, def) sb.readParam(#name "" GS5_STOCKS_STRATEGY_NAME, p.name);
    GS5_STOCKS_PARAM_LIST(F)
#undef F
#define F(type, name, def) sb.readParam(#name, p.name);
    GS5_STOCKS_PARAM_LIST_NOSUFFIX(F)
#undef F
    sb.readParam("Acc Detail 3", p.account);
    // strikeStep/lotSize deliberately NOT read here — see file header.
}

} // namespace GS5Stocks
