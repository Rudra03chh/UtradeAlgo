#pragma once
#include "apiDataTypes.h"
#include "../../includes/StrategyBase.h"

// Tranche times: trancheStartHour:trancheStartMin + n * trancheIntervalMin
//   Default: 09:30, 10:30, 11:30, 12:30, 13:30, 14:30 (numTranches=6, interval=60)
//
// qty = notional / fwd_at_tranche_1
// qty_to_achieve(n) = qty * n / numTranches
// tranche_qty(n) = qty_to_achieve(n) - qty_to_achieve(n-1)
// Each tranche independently sells tranche_qty(n) CE and PE at its current
// ATM. Hedge BUYs are tracked separately and never alter tranche quantity.
//
// Hedge: V1-style floor(|D|/2) quantity, buying back most-ITM short CE (D<0)
// or most-ITM short PE (D>0), capped by the available short quantity.
// strikeStep in paise (5000 = 50 rupee step).

#define GS3_PARAM_LIST(F)                                                        \
    F(SIGNED_LONG, symbolIdCE,         0        ) /* anchor ATM CE */            \
    F(SIGNED_LONG, symbolIdPE,         0        ) /* anchor ATM PE */            \
    F(SIGNED_LONG, strikeStep,         5000     ) /* paise; 5000=50 rupee step*/ \
    F(SIGNED_LONG, strikesRange,       50       ) /* ± N strikes subscribed */   \
    F(SIGNED_LONG, numTranches,        6        ) /* total tranches */            \
    F(SIGNED_LONG, trancheStartHour,   9        ) /* first tranche fire time */  \
    F(SIGNED_LONG, trancheStartMin,    30       )                                \
    F(SIGNED_LONG, trancheIntervalMin, 60       ) /* minutes between tranches */ \
    F(SIGNED_LONG, notional,           75000000 ) /* 7.5Cr in rupees */          \
    F(SIGNED_LONG, lotSize,            75       ) /* NIFTY lot size */           \
    F(SIGNED_LONG, hedgeCooldownSec,   30       )                                \
    F(SIGNED_LONG, rateX1000,          0       ) /* 6.5% */                    \
    F(SIGNED_LONG, exitHour,           15       )                                \
    F(SIGNED_LONG, exitMin,            20       )                                \
    F(SIGNED_LONG, maxLoss,            200000   ) /* 2L rupees SL */             \
    F(SIGNED_LONG, batchLots,          20       ) /* lots per squareoff batch */ \
    F(SIGNED_LONG, entrySliceLots,     5        ) /* lots per tranche entry    */ \
                                        /* batch. Smaller than batchLots on    */ \
                                        /* purpose: a tranche's entry orders   */ \
                                        /* only preempt for a hedge BETWEEN    */ \
                                        /* batches (StrategySignalQueue::      */ \
                                        /* advance's ordersPending() gate) —   */ \
                                        /* smaller slices means more, shorter  */ \
                                        /* pending-fill windows, so a hedge    */ \
                                        /* signal gets a preemption point      */ \
                                        /* sooner instead of waiting out one   */ \
                                        /* big batch's whole fill time.        */ \

// squareoffGammaShorting3 is read with a LITERAL frontend key (no strategy
// suffix): the params_txt key is the string "squareoffGammaShorting3".
#define GS3_PARAM_LIST_NOSUFFIX(F)                                               \
    F(SIGNED_LONG, squareoffGammaShortingv3, 0) /* checkbox: true=force exit NOW */

#define GS3_STRATEGY_NAME "GammaShortingv3"

namespace GS3 {

struct Params {
#define F(type, name, def) type name = def;
    GS3_PARAM_LIST(F)
    GS3_PARAM_LIST_NOSUFFIX(F)
#undef F
    API2::AccountDetail account;
    double rate() const { return rateX1000 / 1000.0; }
};

inline void readParams(StrategyBase& sb, Params& p) {
#define F(type, name, def) sb.readParam(#name GS3_STRATEGY_NAME, p.name);
    GS3_PARAM_LIST(F)
#undef F
#define F(type, name, def) sb.readParam(#name, p.name);
    GS3_PARAM_LIST_NOSUFFIX(F)
#undef F
    sb.readParam("Acc Detail 1", p.account);
}

} // namespace GS3
