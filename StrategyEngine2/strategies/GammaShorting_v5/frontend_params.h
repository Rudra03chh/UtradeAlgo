#pragma once
/**
 * strategies/GammaShorting_v5/frontend_params.h
 * Label format: "fieldName-GammaShortingv5"
 *
 * Same zone-based entry as V1 (see signal/GammaShorting_v5.h). The only
 * behavioural difference from V1 is HOW each entry leg gets filled — see
 * decision/GammaShorting_v5.h — which needs one extra param:
 * askBidSpreadPct, a 0-300 percentage-of-spread dial controlling where the
 * ASK-role (resting) leg's price sits, piecewise across three spread-widths:
 *   0   -> ask - spread (= bid)
 *   100 -> ask
 *   200 -> bid
 *   300 -> bid - spread
 * (0-100 rises from bid to ask; 100-200 falls back from ask to bid; 200-300
 * continues falling from bid to bid-spread — a literal, non-monotonic
 * triangle-wave dial, not a single linear interpolation.)
 */
#include "apiDataTypes.h"
#include "../../includes/StrategyBase.h"

//           C++ type       field name          default
#define GS5_PARAM_LIST(F)                                           \
    F(SIGNED_LONG, symbolIdCE,      0    )                         \
    F(SIGNED_LONG, symbolIdPE,      0    )                         \
    F(SIGNED_LONG, strikeStep,      50   ) /* rupees             */ \
    F(SIGNED_LONG, strikesRange,    10   ) /* ± N strikes        */ \
    F(SIGNED_LONG, entryHour,       9    )                         \
    F(SIGNED_LONG, entryMin,        17   )                         \
    F(SIGNED_LONG, qty,             65   ) /* fallback if notional=0 */ \
    F(SIGNED_LONG, notional,        75000000) /* 7.5Cr; if >0, overrides qty */ \
    F(SIGNED_LONG, entrySliceLots,  20   ) /* lots per entry batch; 0=all at once */ \
    F(SIGNED_LONG, lotSize,         65   )                         \
    F(SIGNED_LONG, askBidSpreadPct, 100  ) /* 0-300: 0=ask-spread,100=ask,200=bid,300=bid-spread */ \
    F(SIGNED_LONG, slippageDiffPct, 1   ) /* max (ask-bid)/ask %, per leg, still safe to rest passively on */ \
    F(SIGNED_LONG, hedgeCooldownSec,30   )                         \
    F(SIGNED_LONG, rateX1000,       65   ) /* 6.5% risk-free     */ \
    F(SIGNED_LONG, exitHour,        15   )                         \
    F(SIGNED_LONG, exitMin,         20   )                         \
    F(SIGNED_LONG, maxLossPoints,   50000) /* rupees stop-loss   */ \
    F(SIGNED_LONG, batchLots,       20   ) /* lots per exit step */ \

// squareoffGammaShorting5's NAME is already fully self-descriptive, so it
// is read WITHOUT the usual "GammaShortingv5" suffix — the frontend key is
// the literal string "squareoffGammaShorting5".
#define GS5_PARAM_LIST_NOSUFFIX(F)                                   \
    F(SIGNED_LONG, squareoffGammaShortingv5, 0) /* checkbox: true=force exit NOW */

#define GS5_STRATEGY_NAME "GammaShortingv5"

namespace GS5 {

struct Params {
#define F(type, name, def) type name = def;
    GS5_PARAM_LIST(F)
    GS5_PARAM_LIST_NOSUFFIX(F)
#undef F
    API2::AccountDetail account;

    enum EntryMode : int { ENTRY_TIME_ONLY = 0, ENTRY_PRICE_ONLY = 1 };
    enum Zone      : int { ZONE_LOW = 0, ZONE_MID = 1, ZONE_HIGH = 2 };

    double rate()        const { return rateX1000     / 1000.0; }

    // ASK-role resting leg's target price from the 0-300 askBidSpreadPct
    // dial, given the current ask/bid. Piecewise linear across 3 segments,
    // each spanning exactly one spread-width (ask-bid):
    //   [0,100]   : bid          -> ask   (pct/100 of the way up)
    //   [100,200] : ask          -> bid   (falling back down)
    //   [200,300] : bid          -> bid-spread (continuing down)
    double restingPx(double ask, double bid) const {
        double spread = ask - bid;
        double pct = (double)askBidSpreadPct;
        if (pct <= 100.0)      return bid + (pct / 100.0) * spread;
        else if (pct <= 200.0) return ask - ((pct - 100.0) / 100.0) * spread;
        else                   return bid - ((pct - 200.0) / 100.0) * spread;
    }
};

inline void readParams(StrategyBase& sb, Params& p) {
#define F(type, name, def) sb.readParam(#name "" GS5_STRATEGY_NAME, p.name);
    GS5_PARAM_LIST(F)
#undef F
#define F(type, name, def) sb.readParam(#name, p.name);
    GS5_PARAM_LIST_NOSUFFIX(F)
#undef F
    sb.readParam("Acc Detail 3", p.account);
}

} // namespace GS5
