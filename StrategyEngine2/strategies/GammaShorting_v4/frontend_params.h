#pragma once
#include "apiDataTypes.h"
#include "../../includes/StrategyBase.h"

// Zone-based entry (same 25%/75% thresholds as V1) with notional sizing.
// strikeStep in paise (5000 = 50 rupee step).
//
// Hedge has two modes depending on how far the portfolio's weighted-average
// strike has drifted from current spot:
//   |AvgStrike - spot| < hedgeRepoParamX10/10 * StraddlePrice
//       → synthetic forward of qty=|D|/2 (near mode)
//   else
//       → close all positions and re-enter ATM straddle (far mode / reposition)

#define GS4_PARAM_LIST(F)                                                        \
    F(SIGNED_LONG, symbolIdCE,         0        ) /* anchor ATM CE */            \
    F(SIGNED_LONG, symbolIdPE,         0        ) /* anchor ATM PE */            \
    F(SIGNED_LONG, strikeStep,         5000     ) /* paise; 5000=50 rupee step*/ \
    F(SIGNED_LONG, strikesRange,       20       ) /* ± N strikes subscribed */   \
    F(SIGNED_LONG, entryHour,          9        )                                \
    F(SIGNED_LONG, entryMin,           17       )                                \
    F(SIGNED_LONG, notional,           75000000 ) /* 7.5Cr rupees */             \
    F(SIGNED_LONG, lotSize,            75       ) /* NIFTY lot size */           \
    F(SIGNED_LONG, hedgeCooldownSec,   30       )                                \
    F(SIGNED_LONG, rateX1000,          65       ) /* 6.5% */                    \
    F(SIGNED_LONG, exitHour,           15       )                                \
    F(SIGNED_LONG, exitMin,            20       )                                \
    F(SIGNED_LONG, maxLoss,            200000   ) /* 2L rupees */                \
    F(SIGNED_LONG, batchLots,          20       ) /* lots per squareoff batch */ \
    F(SIGNED_LONG, hedgeRepoParamX10,  15       ) /* param*10; 15=1.5x S band */ \

#define GS4_PARAM_LIST_NOSUFFIX(F)                                               \
    F(SIGNED_LONG, squareoffGammaShortingv4, 0)

#define GS4_STRATEGY_NAME "GammaShortingv4"

namespace GS4 {

struct Params {
#define F(type, name, def) type name = def;
    GS4_PARAM_LIST(F)
    GS4_PARAM_LIST_NOSUFFIX(F)
#undef F
    API2::AccountDetail account;

    enum Zone : int { ZONE_LOW = 0, ZONE_MID = 1, ZONE_HIGH = 2 };

    double rate()       const { return rateX1000 / 1000.0; }
    double repoParam()  const { return hedgeRepoParamX10 / 10.0; }
};

inline void readParams(StrategyBase& sb, Params& p) {
#define F(type, name, def) sb.readParam(#name GS4_STRATEGY_NAME, p.name);
    GS4_PARAM_LIST(F)
#undef F
#define F(type, name, def) sb.readParam(#name, p.name);
    GS4_PARAM_LIST_NOSUFFIX(F)
#undef F
    sb.readParam("Acc Detail 1", p.account);
}

} // namespace GS4
