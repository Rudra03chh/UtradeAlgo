#pragma once
#include "apiDataTypes.h"
#include "../../includes/StrategyBase.h"

// All monetary params (notional, maxLoss) are in rupees as SIGNED_LONG.
// strikeStep is in paise (e.g. 5000 = 50 rupees) matching V1 convention.
//
// Notional: 7.5Cr = 75,000,000 rupees
// SL:        2L   =    200,000 rupees
// Entry sizing: x = notional / spot → lots; delta-weighted across CE/PE legs.

#define GS2_PARAM_LIST(F)                                                        \
    F(SIGNED_LONG, symbolIdCE,        0         ) /* anchor ATM CE symbol ID */  \
    F(SIGNED_LONG, symbolIdPE,        0         ) /* anchor ATM PE symbol ID */  \
    F(SIGNED_LONG, strikeStep,        5000      ) /* paise; 5000=50 rupee step*/ \
    F(SIGNED_LONG, strikesRange,      20        ) /* ± N strikes subscribed */   \
    F(SIGNED_LONG, entryHour,         9         ) /* fire time */                \
    F(SIGNED_LONG, entryMin,          17        )                                \
    F(SIGNED_LONG, notional,          75000000  ) /* 7.5Cr in rupees */          \
    F(SIGNED_LONG, lotSize,           65        ) /* NIFTY lot size */           \
    F(SIGNED_LONG, hedgeCooldownSec,  30        )                                \
    F(SIGNED_LONG, rateX1000,         65        ) /* 6.5% → 65 */               \
    F(SIGNED_LONG, exitHour,          15        ) /* EOD exit (DTE>=1) */        \
    F(SIGNED_LONG, exitMin,           20        )                                \
    F(SIGNED_LONG, maxLoss,           200000    ) /* 2L rupees SL */             \
    F(SIGNED_LONG, strangeMulX10,     20        ) /* A±(mul/10)*S; 20=2.0x    */ \
    F(SIGNED_LONG, batchLots,         20        ) /* lots per squareoff batch */ \

// squareoffGammaShorting2 is read with a LITERAL frontend key (no strategy
// suffix): the params_txt key is the string "squareoffGammaShorting2".
#define GS2_PARAM_LIST_NOSUFFIX(F)                                               \
    F(SIGNED_LONG, squareoffGammaShortingv2, 0) /* checkbox: true=force exit NOW */

#define GS2_STRATEGY_NAME "GammaShortingv2"

namespace GS2 {

struct Params {
#define F(type, name, def) type name = def;
    GS2_PARAM_LIST(F)
    GS2_PARAM_LIST_NOSUFFIX(F)
#undef F
    API2::AccountDetail account;
    double rate() const { return rateX1000 / 1000.0; }
};

inline void readParams(StrategyBase& sb, Params& p) {
#define F(type, name, def) sb.readParam(#name "" GS2_STRATEGY_NAME, p.name);
    GS2_PARAM_LIST(F)
#undef F
#define F(type, name, def) sb.readParam(#name, p.name);
    GS2_PARAM_LIST_NOSUFFIX(F)
#undef F
    sb.readParam("Acc Detail 1", p.account);
}

} // namespace GS2
