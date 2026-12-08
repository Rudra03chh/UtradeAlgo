// #pragma once
// /**
//  * strategies/GammaShorting/frontend_params.h
//  *
//  * Define params ONCE in GS_PARAM_LIST.
//  * Auto-generates:
//  *   1. GS::Params struct
//  *   2. GS::readParams(sb, p)  — reads every field with label
//  *      "fieldName-GammaShorting" from muTrade frontend
//  *
//  * To add a param:
//  *   1. Add one line to GS_PARAM_LIST
//  *   2. Add matching line in params_txt:
//  *        fieldName-GammaShorting=TYPE:...
//  */

// #include "apiDataTypes.h"
// #include "../../includes/StrategyBase.h"

// // ── Define ALL params here. One line per param. ───────────────────────────────
// //    F( C++ type ,       field name ,     default )
// #define GS_PARAM_LIST(F)                                       \
//     F(SIGNED_LONG,  symbolIdCE,         0       )              \
//     F(SIGNED_LONG,  symbolIdPE,         0       )              \
//     F(SIGNED_LONG,  symbolIdFut,         0       )              \
//     F(SIGNED_LONG,  strikesFromAtm,     0       )              \
//     F(SIGNED_LONG,  strikeStep,         50      )              \
//     F(SIGNED_LONG,  strikesRange,       10      )              \
//     F(SIGNED_LONG,  entryHour,          9       )              \
//     F(SIGNED_LONG,  entryMin,           17      )              \
//     F(SIGNED_LONG,  qty,                1550    )              \
//     F(SIGNED_LONG,  lotSize,            50      )              \
//     F(SIGNED_LONG,  ratioMax,           50      )              \
//     F(int32_t,      ratioMin,           -50     )              \
//     F(SIGNED_LONG,  hedgeCooldownSec,   30      )              \
//     F(SIGNED_LONG,  rateX1000,          65      )              \
//     F(SIGNED_LONG,  exitHour,           15      )              \
//     F(SIGNED_LONG,  exitMin,            20      )              \
//     F(SIGNED_LONG,  maxLossPoints,      50000   )

// #define GS_STRATEGY_NAME "GammaShorting"

// namespace GS {

// // ── Auto-generated Params struct ─────────────────────────────────────────────
// struct Params {
// #define F(type, name, def) type name = def;
//     GS_PARAM_LIST(F)
// #undef F
//     API2::AccountDetail account;
// };

// // ── Auto-generated readParams ─────────────────────────────────────────────────
// // Label = "fieldName-GammaShorting"
// // e.g. symbolIdCE-GammaShorting, entryHour-GammaShorting, ...
// inline void readParams(StrategyBase& sb, Params& p) {
// #define F(type, name, def) \
//     sb.readParam(#name "" GS_STRATEGY_NAME, p.name);
//     GS_PARAM_LIST(F)
// #undef F
//     // sb.readParam("account" GS_STRATEGY_NAME, p.account);
//     sb.readParam("Acc Detail 1", p.account);
// }

// } // namespace GS


#pragma once
/**
 * strategies/GammaShorting/frontend_params.h
 * Label format: "fieldName-GammaShorting"
 */
#include "apiDataTypes.h"
#include "../../includes/StrategyBase.h"

//           C++ type       field name          default
#define GS_PARAM_LIST(F)                                           \
    F(SIGNED_LONG, symbolIdCE,      0    )                         \
    F(SIGNED_LONG, symbolIdPE,      0    )                         \
    F(SIGNED_LONG, strikesFromAtm,  0    ) /* +1 → 1 strike OTM */ \
    F(SIGNED_LONG, strikeStep,      50   ) /* rupees             */ \
    F(SIGNED_LONG, strikesRange,    10   ) /* ± N strikes        */ \
    F(SIGNED_LONG, entryHour,       9    )                         \
    F(SIGNED_LONG, entryMin,        17   )                         \
    F(SIGNED_LONG, qty,             65   )                         \
    F(SIGNED_LONG, lotSize,         65   )                         \
    F(SIGNED_LONG, ratioMin,       -50   ) /* D/G band lower     */ \
    F(SIGNED_LONG, ratioMax,        50   ) /* D/G band upper     */ \
    F(SIGNED_LONG, hedgeCooldownSec,30   )                         \
    F(SIGNED_LONG, rateX1000,       0   ) /* 6.5% risk-free     */ \
    F(SIGNED_LONG, exitHour,        15   )                         \
    F(SIGNED_LONG, exitMin,         20   )                         \
    F(SIGNED_LONG, maxLossPoints,   50000) /* rupees stop-loss   */ \
    F(SIGNED_LONG, squareoff,   0) /* manual square off  */ \
    F(SIGNED_LONG, ordermode,   0) /* ordermode   */ \
    F(SIGNED_LONG, batchLots,       20   ) /* lots per exit step */

#define GS_STRATEGY_NAME "GammaShorting"

namespace GS {

struct Params {
#define F(type, name, def) type name = def;
    GS_PARAM_LIST(F)
#undef F
    API2::AccountDetail account;

    double rate() const { return rateX1000 / 1000.0; }
};

inline void readParams(StrategyBase& sb, Params& p) {
#define F(type, name, def) sb.readParam(#name "" GS_STRATEGY_NAME, p.name);
    GS_PARAM_LIST(F)
#undef F
    sb.readParam("Acc Detail 1", p.account);
}

} // namespace GS