#pragma once
/**
 * decision/CasIntrinsic.h
 *
 *   onExecute() → DYNAMIC, and everything happens here.
 *
 *     BUY_SKEW (this strategy's intrinsic-arb entry — see signal/CasIntrinsic.h
 *     for why that type is reused) is the SCALE-IN loop. StrategyBase calls it
 *     once per batch, and it decides afresh each time whether to buy more:
 *
 *       1. lots already held = |PM.netQty(chosen leg)| / lotSize
 *       2. at maxLots  -> return {} -> signal done
 *       3. edge = frozen intrinsic - LIVE ask
 *       4. edge <= MIN_EDGE -> return {} -> scale-in stops permanently
 *       5. otherwise buy min(SingleOrderLimit, maxLots - held) lots at that ask
 *
 *     Returning empty is what ends the signal (StrategyBase calls
 *     queue.signalDone()), so every stop condition is just "return nothing" —
 *     which is exactly why a merely TRANSIENT problem (no ask right now) must
 *     ask the signal block to re-emit instead. See _scaleIn.
 *
 *     limitPx is pinned to the ask the edge was measured against on THIS batch,
 *     never left at 0. limitPx=0 resolves to whatever the ask is at dispatch,
 *     so if the offer moves between our check and the order landing, a 0 would
 *     chase it up and buy with no edge. Pinning means a moved market produces
 *     an IOC that simply does not fill — for an arbitrage, the correct outcome.
 *
 *     EXIT_EOD / EXIT_STOP_LOSS / EXIT_SIGNAL sell the longs, paced one
 *     SingleOrderLimit batch at a time, called repeatedly until flat. Note the
 *     exit block does not currently emit any of these — see exit/CasIntrinsic.h
 *     — so this path only runs if an exit is driven manually or added later.
 *
 *   onSignal() is unused: the entry is DYNAMIC precisely so the edge can be
 *   re-checked on live prices before every batch.
 *
 * This strategy never sells to open. Every order below is either a buy (entry)
 * or a sell that closes an existing long (squareoff).
 */
#include "../includes/StrategyBase.h"
#include "../includes/IBlock.h"
#include "../strategies/CasIntrinsic/frontend_params.h"
#include "../strategies/CasIntrinsic/id.h"
#include "../signal/CasIntrinsic.h"
#include <algorithm>
#include <limits>
#include <cmath>

class CasIntrinsicDecision : public IDecisionBlock {
public:
    explicit CasIntrinsicDecision(CasIntrinsicSignal& sig)
        : _sig(sig) {}

    int  strategyId() const override { return CAS_INTRINSIC_ID; }
    void readParams(StrategyBase&) override {}
    void onSetup(StrategyContext&) override {}

    // ── onExecute: DYNAMIC — scale-in loop + squareoff ───────────────────────
    std::vector<OrderReq> onExecute(const Signal& sig,
                                     const std::vector<Position>& positions,
                                     StrategyContext& ctx) override {
        switch (sig.type) {

        case SignalType::BUY_SKEW:
            return _scaleIn(ctx);

        case SignalType::EXIT_EOD:
        case SignalType::EXIT_STOP_LOSS:
        case SignalType::EXIT_SIGNAL: {
            auto orders = _squareOff(positions);
            if (orders.empty())
                ctx.log("[CAS Dec] all flat — exit done ("
                        + std::string(signalName(sig.type)) + ")");
            else
                ctx.log("[CAS Dec] squareoff " + StrategyBase::str((int)orders.size())
                        + " legs (" + std::string(signalName(sig.type)) + ")");
            return orders;
        }
        default: return {};
        }
    }

private:
    CasIntrinsicSignal& _sig;
    bool _stopped = false;   // edge died once -> never buy again this session

    // ── The scale-in batch ───────────────────────────────────────────────────
    // Called once per batch. Returning empty ends the signal, so a reason to
    // stop only TEMPORARILY has to flag the signal block to re-emit.
    std::vector<OrderReq> _scaleIn(StrategyContext& ctx) {
        const CasArbLeg& leg = _sig.chosen();
        if (!leg.valid()) {
            ctx.log("[CAS Dec] no leg selected — nothing to buy");
            return {};
        }
        if (_stopped) return {};

        const SIGNED_LONG ls      = _sig.lotSize();
        const SIGNED_LONG maxLots = _sig.maxLots();
        const SIGNED_LONG slice   = _sig.sliceLots();
        if (ls <= 0 || maxLots <= 0 || slice <= 0) return {};

        // 1. How much is already on. Read from PM, not from a counter of our
        //    own: partial fills and IOC cancels mean orders sent != qty held,
        //    and the position is the only number that is always true.
        const SIGNED_LONG heldQty  = std::abs(ctx.netQty(CAS_INTRINSIC_ID, leg.sym));
        const SIGNED_LONG heldLots = heldQty / ls;

        // 2. Target reached — a real, final stop.
        if (heldLots >= maxLots) {
            _stopped = true;
            _sig.notifyScaleStopped();
            ctx.log("[CAS Dec] scale-in COMPLETE: " + StrategyBase::str(heldLots)
                    + "/" + StrategyBase::str(maxLots) + " lots ("
                    + StrategyBase::str(heldQty) + " units)");
            return {};
        }

        // 3. Re-check the edge on the LIVE ask against the frozen intrinsic.
        const double intrinsic = _sig.chosenIntrinsic();
        const double ask       = ctx.ask(leg.sym);
        if (ask <= 0.0) {
            // No offer at this instant. NOT a decision about the trade — we
            // simply cannot price it right now. Ask the signal block to re-emit
            // so the next tick retries with a fresh book; without that, one
            // empty quote inside the 15:28-15:30 window would silently abandon
            // the remaining lots.
            _sig.notifyScalePaused();
            ctx.log("[CAS Dec] no ask on " + StrategyBase::str(leg.sym)
                    + " — scale-in paused at " + StrategyBase::str(heldLots)
                    + "/" + StrategyBase::str(maxLots) + " lots, will retry");
            return {};
        }
        // 3b. Price ceiling. The ask is capped at selection, but it can drift
        //     up mid-scale-in — every batch has to respect the same limit, or
        //     the later lots quietly break the rule the first one obeyed.
        //     Treated as final, like an edge collapse: it is a judgement about
        //     price, not an inability to read one.
        if (ask > CAS::MAX_OPTION_PRICE) {
            _stopped = true;
            _sig.notifyScaleStopped();
            ctx.log("[CAS Dec] scale-in STOPPED: ask=" + StrategyBase::str(ask)
                    + " exceeds maxOptionPrice="
                    + StrategyBase::str(CAS::MAX_OPTION_PRICE)
                    + " — held " + StrategyBase::str(heldLots)
                    + "/" + StrategyBase::str(maxLots) + " lots");
            return {};
        }

        const double edge = intrinsic - ask;

        // 4. Edge gone -> stop permanently. This is the "check after each buy,
        //    and if the diff is not > 20 then stop" rule. No re-emit: this is a
        //    judgement about the trade, not a hiccup.
        if (edge <= CAS::MIN_EDGE) {
            _stopped = true;
            _sig.notifyScaleStopped();
            ctx.log("[CAS Dec] scale-in STOPPED: edge=" + StrategyBase::str(edge)
                    + " (intrinsic=" + StrategyBase::str(intrinsic)
                    + " ask=" + StrategyBase::str(ask)
                    + ") <= minEdge=" + StrategyBase::str(CAS::MIN_EDGE)
                    + " — held " + StrategyBase::str(heldLots)
                    + "/" + StrategyBase::str(maxLots) + " lots");
            return {};
        }

        // 5. Buy the next slice, never overshooting maxLots.
        const SIGNED_LONG lots = std::min<SIGNED_LONG>(slice, maxLots - heldLots);
        OrderReq r;
        r.strategyId  = CAS_INTRINSIC_ID;
        r.symbol      = leg.sym;
        r.lotMultiple = +1;                 // BUY. Sign only; exactQty rules.
        r.exactQty    = lots * ls;
        r.limitPx     = (SIGNED_LONG)std::llround(ask * 100.0);   // pinned, see header
        r.waitForFill = true;
        r.tag         = leg.isCall ? "arb_buy_ce" : "arb_buy_pe";
        r.priority    = SIG_PRIORITY_ENTRY;

        ctx.log("[CAS Dec] BUY batch " + StrategyBase::str(lots) + " lots @"
                + StrategyBase::str(ask) + " (edge=" + StrategyBase::str(edge)
                + " intrinsic=" + StrategyBase::str(intrinsic) + ") — held "
                + StrategyBase::str(heldLots) + "/" + StrategyBase::str(maxLots));
        return { r };
    }

    // Close one leg. This strategy is buy-only, so in practice netQty is always
    // > 0 and this always sells — the short branch is kept so a manually
    // adjusted book still squares off correctly rather than doubling down on a
    // position it did not expect.
    static OrderReq _closeReq(SIGNED_LONG sym, SIGNED_LONG netQty,
                              SIGNED_LONG qtyUnits) {
        int side = netQty > 0 ? -1 : +1;
        return {CAS_INTRINSIC_ID, sym, side, qtyUnits, 0, true,
                "squareoff", SIG_PRIORITY_EXIT};
    }

    // Budget-capped close-all: every open leg, up to SingleOrderLimit lots per
    // batch. Returns empty when flat, which is how StrategyBase knows the exit
    // signal is finished.
    //
    // No ratio-unwind logic here (unlike the GammaShorting decision blocks):
    // those hold two legs whose sizes must stay balanced as they close. This
    // strategy holds a single leg.
    std::vector<OrderReq> _squareOff(const std::vector<Position>& positions) const {
        std::vector<OrderReq> orders;
        const SIGNED_LONG ls    = _sig.lotSize();
        const SIGNED_LONG slice = _sig.sliceLots();
        SIGNED_LONG budget = (slice > 0 && ls > 0)
            ? slice * ls
            : std::numeric_limits<SIGNED_LONG>::max();

        for (const auto& p : positions) {
            if (p.netQty == 0) continue;
            if (budget <= 0) break;
            SIGNED_LONG qty = std::min<SIGNED_LONG>(std::abs(p.netQty), budget);
            orders.push_back(_closeReq(p.sym, p.netQty, qty));
            budget -= qty;
        }
        return orders;
    }
};
