
#pragma once
/**
 * strategies/SkewStrategy/frontend_params.h
 *
 * User enters ONE symbol on the frontend (any option in the target
 * expiry/underlying — CE or PE, any strike). The strategy:
 *   1. Resolves underlying + expiry from that symbol.
 *   2. Builds the full option chain (calls + puts) around it.
 *   3. Selects 3 PUT legs: 50Δ, just-above-25Δ (W1), just-below-25Δ (W2).
 *   4. Derives spot via put-call parity at the 50Δ strike (C-P+K*e^-rT) —
 *      no separate futures symbol required.
 *
 * Label format: "fieldName-SkewStrategy"
 */
#include "apiDataTypes.h"
#include "../../includes/StrategyBase.h"

#define SK_PARAM_LIST(F)                                                    \
    F(SIGNED_LONG, entrySymId,       0   ) /* user-entered symbol (CE/PE)*/ \
    F(SIGNED_LONG, strikesRange,      20  ) /* ± N strikes to scan        */ \
    F(SIGNED_LONG, strikeStep,       50  ) /* strike spacing (rupees)    */ \
    F(SIGNED_LONG, wingDeltaX100,    25  ) /* wing threshold: 25 → 0.25Δ */ \
    F(SIGNED_LONG, atmDeltaX100,     50  ) /* ATM target: 50 → 0.50Δ    */ \
    F(SIGNED_LONG, rateX1000,        0  ) /* risk-free rate × 1000      */ \
    F(SIGNED_LONG, qty,              1550) /* base 50Δ qty if notional=0  */ \
    F(SIGNED_LONG, notional,    75000000) /* 7.5Cr; qty50=notional/spot, lot-rounded; >0 overrides qty */ \
    F(SIGNED_LONG, lotSize,          65  )                                  \
    F(SIGNED_LONG, exitHour,         15  )                                  \
    F(SIGNED_LONG, exitMin,          20  )                                  \
    F(SIGNED_LONG, batchLots,        20  ) /* lots per exit step         */ \
    F(SIGNED_LONG, maxLossRupees,    0   ) /* 0 = disabled               */ \
    F(SIGNED_LONG, instanceId,       0   ) /* re-enter same value next day to resume the position log */

// squareoffSkew is read with a LITERAL frontend key (no strategy suffix):
// the params_txt key is the string "squareoffSkew". 1 = force exit forever.
#define SK_PARAM_LIST_NOSUFFIX(F)                                           \
    F(SIGNED_LONG, squareoffSkew, 0) /* checkbox: true=force exit NOW */

#define SK_STRATEGY_NAME "Skew"

namespace SK {

struct Params {
#define F(type, name, def) type name = def;
    SK_PARAM_LIST(F)
    SK_PARAM_LIST_NOSUFFIX(F)
#undef F
    API2::AccountDetail account;

    std::string ivMeanFile   = "/home/utrade/Utrade/muTrade_3.0_Linux_Converge/configs_bg/NIFTY_50-25_CE_Skew_mean.csv";
    std::string ivStdFile    = "/home/utrade/Utrade/muTrade_3.0_Linux_Converge/configs_bg/NIFTY_50-25_CE_Skew_std.csv";
    std::string ivCountFile  = "/home/utrade/Utrade/muTrade_3.0_Linux_Converge/configs_bg/NIFTY_50-25_CE_Skew_count.csv";   // optional
    std::string underlying   = "NIFTY";     

    double wingDelta()   const { return wingDeltaX100   / 100.0; }
    double atmDelta()    const { return atmDeltaX100    / 100.0; }
    double rate()        const { return rateX1000       / 1000.0; }
    double maxLoss()     const { return (double)maxLossRupees; }
};

inline void readParams(StrategyBase& sb, Params& p) {
#define F(type, name, def) sb.readParam(#name "" SK_STRATEGY_NAME, p.name);
    SK_PARAM_LIST(F)
#undef F
#define F(type, name, def) sb.readParam(#name, p.name);
    SK_PARAM_LIST_NOSUFFIX(F)
#undef F
    sb.readParam("ivMeanFile"  SK_STRATEGY_NAME, p.ivMeanFile);
    sb.readParam("ivStdFile"   SK_STRATEGY_NAME, p.ivStdFile);
    sb.readParam("ivCountFile" SK_STRATEGY_NAME, p.ivCountFile);
    sb.readParam("underlying"  SK_STRATEGY_NAME, p.underlying);
    sb.readParam("Acc Detail 1", p.account);
}

} // namespace SK