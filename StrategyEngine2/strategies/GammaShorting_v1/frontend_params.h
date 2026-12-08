#pragma once
/**
 * strategies/GammaShorting/frontend_params.h
 * Label format: "fieldName-GammaShorting"
 *
 * ZONE-BASED ENTRY (replaces plain ATM/offset entry):
 *   At entry time, find the two strikes immediately straddling spot
 *   (K_low < spot < K_high, K_high = K_low + strikeStep). Split that
 *   gap into 4 equal parts and pick legs by which quarter spot sits in:
 *
 *     spot <  K_low + 0.25*gap   → straddle at K_low  (CE+PE @ K_low)
 *     spot in [0.25,0.75]*gap    → strangle: PE@K_low + CE@K_high
 *     spot >  K_low + 0.75*gap   → straddle at K_high (CE+PE @ K_high)
 *
 * No more strikesFromAtm — the zone logic always operates on the two
 * strikes immediately bracketing spot, recomputed fresh at every entry.
 */
#include "apiDataTypes.h"
#include "../../includes/StrategyBase.h"
#include <vector>
#include <utility>
#include <string>

//           C++ type       field name          default
#define GS_PARAM_LIST(F)                                           \
    F(SIGNED_LONG, symbolIdCE,      0    )                         \
    F(SIGNED_LONG, symbolIdPE,      0    )                         \
    F(SIGNED_LONG, strikeStep,      50   ) /* rupees             */ \
    F(SIGNED_LONG, strikesRange,    20   ) /* ± N strikes        */ \
    F(SIGNED_LONG, entryHour,       9    )                         \
    F(SIGNED_LONG, entryMin,        17   )                         \
    F(SIGNED_LONG, qty,             65   ) /* fallback if notional=0 */ \
    F(SIGNED_LONG, notional,        750  ) /* LAKHS (750 = 7.5Cr); if >0, overrides qty. */ \
                                            /* Scaled x100000 -> rupees in readParams(). */ \
    F(SIGNED_LONG, entrySliceLots,  20   ) /* lots per entry batch; 0=all at once */ \
    F(SIGNED_LONG, lotSize,         65   )                         \
    F(SIGNED_LONG, hedgeCooldownSec,30   )                         \
    F(SIGNED_LONG, rateX1000,       65   ) /* 6.5% risk-free     */ \
    F(SIGNED_LONG, refIvX100,       20   ) /* 20% fallback IV; used when   */ \
                                            /* impliedVol()'s Newton-      */ \
                                            /* Raphson solver diverges/NaNs*/ \
    F(SIGNED_LONG, exitHour,        15   )                         \
    F(SIGNED_LONG, exitMin,         20   )                         \
    F(SIGNED_LONG, maxLossPoints,   50000) /* rupees stop-loss   */ \
    F(SIGNED_LONG, batchLots,       20   ) /* lots per exit step */ \

// squareoffGammaShorting's NAME is already fully self-descriptive (it
// includes the strategy name), so it is read WITHOUT the usual "-GammaShorting"
// suffix — its params_txt key is the literal string "squareoffGammaShortingv1".
#define GS_PARAM_LIST_NOSUFFIX(F)                                   \
    F(SIGNED_LONG, squareoffGSv1, 0) /* checkbox: true=force exit NOW */

#define GS_STRATEGY_NAME "GSv1"

namespace GS {

struct Params {
#define F(type, name, def) type name = def;
    GS_PARAM_LIST(F)
    GS_PARAM_LIST_NOSUFFIX(F)
#undef F
    API2::AccountDetail account;

    enum EntryMode : int { ENTRY_TIME_ONLY = 0, ENTRY_PRICE_ONLY = 1 };
    enum Zone      : int { ZONE_LOW = 0, ZONE_MID = 1, ZONE_HIGH = 2 };

    double rate()           const { return rateX1000      / 1000.0; }
    double refIv()          const { return refIvX100       / 100.0; }
};

inline void readParams(StrategyBase& sb, Params& p) {
#define F(type, name, def) sb.readParam(#name "" GS_STRATEGY_NAME, p.name);
    GS_PARAM_LIST(F)
#undef F
#define F(type, name, def) sb.readParam(#name, p.name);
    GS_PARAM_LIST_NOSUFFIX(F)
#undef F
    sb.readParam("Acc Detail 1", p.account);
    // Frontend enters notional in LAKHS (e.g. 20 -> 20,00,000 rupees) —
    // scale to rupees here, once, right after reading, so every downstream
    // consumer (decision/GammaShorting_v1.h's totalQty calc, signal block's
    // restart-recovery target calc) keeps working in rupees unchanged.
    p.notional *= 100000;
}

// One "field=value " line covering EVERY frontend param — same shape as
// exit/GammaShorting_v1.h's _paramLine(), pulled up here so it can be
// called from the modify path too (staging a modify has no exit-block
// instance to reach for). Used both for the PositionLogger PARAMS block
// and for the before/after diff logged on every applied modify — see
// logModifyDiff() below.
inline std::string paramLine(const Params& p) {
    std::string pl;
#define F(type, name, def) pl += #name "=" + StrategyBase::str(p.name) + " ";
    GS_PARAM_LIST(F)
    GS_PARAM_LIST_NOSUFFIX(F)
#undef F
    return pl;
}

// Logs exactly which fields changed value between `before` (the live Params
// just before applyStagedParams() runs) and `after` (_stagedP, about to
// become the new live Params) — so a frontend modify's effect is visible in
// the debug log per-field, not just as an opaque "staged params applied"
// line. Unchanged fields are omitted; only real diffs are printed. Call
// this from applyStagedParams(), BEFORE the `_p = _stagedP` assignment
// (needs both the old and new values, both still distinct structs at that
// point).
inline void logModifyDiff(StrategyBase& sb, const Params& before, const Params& after) {
    std::string diff;
    int changed = 0;
#define F(type, name, def)                                                  \
    if (before.name != after.name) {                                       \
        diff += #name ": " + StrategyBase::str(before.name) + " -> "        \
              + StrategyBase::str(after.name) + "  ";                       \
        ++changed;                                                          \
    }
    GS_PARAM_LIST(F)
    GS_PARAM_LIST_NOSUFFIX(F)
#undef F
    if (changed > 0) {
        sb.log("[GS1 modify] " + StrategyBase::str(changed) + " field(s) changed: " + diff);
    } else {
        sb.log("[GS1 modify] applied — no field values actually changed");
    }
}

} // namespace GS