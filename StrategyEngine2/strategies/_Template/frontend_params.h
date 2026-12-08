#pragma once
/**
 * strategies/_TEMPLATE/frontend_params.h
 *
 * COPY THIS to strategies/YourStrategy/frontend_params.h
 * Replace "YourStrategy" and "YS" throughout.
 * Edit YOUR_PARAM_LIST — one line per param.
 *
 * params_txt label format: "fieldName-YourStrategy"
 * e.g. entryHour-YourStrategy=UINT64:SPINBOX:0:23:9:0:Entry Hour:1:0:0
 */

#include "apiDataTypes.h"
#include "../../includes/StrategyBase.h"

// ── ONLY EDIT THIS LIST ───────────────────────────────────────────────────────
//    F( C++ type ,  field name ,  default )
#define YOUR_PARAM_LIST(F)                  \
    F(SIGNED_LONG,  symbolId,      0      ) \
    F(SIGNED_LONG,  entryHour,     9      ) \
    F(SIGNED_LONG,  entryMin,      15     ) \
    F(SIGNED_LONG,  qty,           100    ) \
    F(SIGNED_LONG,  lotSize,       50     ) \
    F(SIGNED_LONG,  exitHour,      15     ) \
    F(SIGNED_LONG,  exitMin,       20     )

#define YOUR_STRATEGY_NAME "YourStrategy"

namespace YS {

// ── Auto-generated struct (do not edit) ──────────────────────────────────────
struct Params {
#define F(type, name, def) type name = def;
    YOUR_PARAM_LIST(F)
#undef F
    API2::AccountDetail account;
};

// ── Auto-generated reader (do not edit) ──────────────────────────────────────
inline void readParams(StrategyBase& sb, Params& p) {
#define F(type, name, def) \
    sb.readParam(#name "" YOUR_STRATEGY_NAME, p.name);
    YOUR_PARAM_LIST(F)
#undef F
    sb.readParam("account" YOUR_STRATEGY_NAME, p.account);
}

} // namespace YS