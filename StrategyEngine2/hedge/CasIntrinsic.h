#pragma once
/**
 * hedge/CasIntrinsic.h
 *
 * DELIBERATE NO-OP. This block emits nothing.
 *
 * It exists so CasIntrinsic has the same four-block shape as every other
 * strategy here (signal / hedge / decision / exit), and so externalInterface.cpp
 * can wire it with the same addSignal/addHedge/addDecision/addExit sequence.
 * Registering it is optional — the strategy behaves identically if the
 * sb->addHedge(...) line is removed.
 *
 * ── Why there is nothing to hedge ────────────────────────────────────────────
 * The strategy is buy-only, and every leg is bought strictly BELOW its own
 * intrinsic value. A long option's worst case is the premium paid, which is
 * already less than the intrinsic the leg must be worth at settlement, so the
 * position carries no short gamma and no assignment risk — there is no delta
 * to neutralise in the sense the GammaShorting hedge blocks mean it. Risk is
 * bounded at entry by construction; the exit block handles the rest (EOD,
 * stop-loss, manual squareoff).
 *
 * ── If you do want hedging later ─────────────────────────────────────────────
 * The obvious candidate is delta-flattening the basket against the future once
 * several ITM legs on the same side stack up. Implement it here:
 *
 *   1. Read the open position from ctx.netQty(CAS_INTRINSIC_ID, leg.sym) over
 *      _sig.chain(), price each leg with ctx.impliedVol + ctx.computeGreeks,
 *      and net it with ctx.netGreeks (see hedge/GammaShorting_v1.h for the
 *      exact shape of that loop).
 *   2. Emit FORWARD_HEDGE / REVERSE_HEDGE with the qty on sig.value and the
 *      strike on sig.K, using staticMeta.
 *   3. Add matching cases to CasIntrinsicDecision::onSignal — it currently
 *      handles BUY_SKEW only and would silently ignore hedge signals.
 *
 * Step 3 is the one that is easy to forget: emitting a hedge signal without
 * handling it in the decision block queues work that produces no orders.
 */
#include "../includes/StrategyBase.h"
#include "../includes/IBlock.h"
#include "../strategies/CasIntrinsic/frontend_params.h"
#include "../strategies/CasIntrinsic/id.h"
#include "../signal/CasIntrinsic.h"
#include <vector>
#include <utility>

class CasIntrinsicHedge : public IHedgeBlock {
public:
    explicit CasIntrinsicHedge(const CasIntrinsicSignal& sig)
        : _sig(sig) {}

    int  strategyId() const override { return CAS_INTRINSIC_ID; }
    void readParams(StrategyBase&) override {}   // shares the signal's params

    void onSetup(StrategyContext& ctx) override {
        ctx.log("[CAS Hedge] no-op block — buy-only strategy, nothing to hedge");
    }

    std::vector<std::pair<Signal,SignalMeta>>
    onTick(SIGNED_LONG /*sym*/, StrategyContext& /*ctx*/) override { return {}; }

private:
    // Unused today. Kept because the future case above needs it: chain() to
    // walk the position, chosen() for the leg actually held.
    const CasIntrinsicSignal& _sig;
};
