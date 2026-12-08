#pragma once
/**
 * decision/GammaShorting.h
 *
 * Two-phase order generation:
 *
 *   onSignal()  → STATIC: freeze order structure at signal time
 *     FORWARD_HEDGE  → SHORT synthetic forward: [SELL CE, BUY PE]
 *                       at the DYNAMICALLY resolved ATM strike (D>0, too
 *                       much +delta → forward removes positive delta)
 *     REVERSE_HEDGE  → LONG  synthetic forward: [BUY CE, SELL PE]
 *                       at the DYNAMICALLY resolved ATM strike (D<0, too
 *                       much -delta → forward removes negative delta)
 *     The hedge block re-resolves the nearest-to-spot strike each time
 *     (not fixed at entry) and carries it on the Signal (sig.K, sig.sym
 *     for the CE leg); the PE leg at that same strike is looked up here
 *     via _sig.chain().find(sig.K).
 *
 *   onExecute() → DYNAMIC: called repeatedly (dynamicMeta) until done
 *     ENTER_STRADDLE: one TWO-LEG COMBO per call (CE + PE in single
 *       OrderWrapperAPI::newOrder), sequentially until full qty filled.
 *       sig.value = zone, sig.K = KLow, sig.spot = spot at entry time.
 *       Fills from positions[] determine remaining qty each call.
 *     EXIT_EOD / EXIT_STOP_LOSS / EXIT_SIGNAL → squareoff all open positions
 *       Called repeatedly until positions are flat.
 */
#include "../includes/StrategyBase.h"
#include "../includes/IBlock.h"
#include "../strategies/GammaShorting_v1/frontend_params.h"
#include "../strategies/GammaShorting_v1/id.h"
#include "../signal/GammaShorting_v1.h"
#include <cmath>
#include <limits>
#include <algorithm>

class GammaShortDecision : public IDecisionBlock {
public:
    explicit GammaShortDecision(GammaShortSignal& sig)
        : _p(sig.params()), _sig(sig) {}

    int  strategyId() const override { return GAMMA_SHORT_V1_ID; }
    void readParams(StrategyBase&) override {}
    void onSetup(StrategyContext&) override {}

    // ── onSignal: STATIC — hedge orders only (ENTER_STRADDLE uses onExecute) ─────
    std::vector<OrderReq> onSignal(const Signal& sig, const std::vector<Position>&,
                                    StrategyContext& ctx) override {
        switch (sig.type) {

        case SignalType::ENTER_STRADDLE:
            // Never reached: signal block emits this with dynamicMeta(0),
            // so onExecute() is called instead of onSignal().
            return {};

        case SignalType::FORWARD_HEDGE:
        case SignalType::REVERSE_HEDGE: {
            if (!sig.sym || sig.K <= 0) {
                ctx.log("[GS Dec] hedge — missing sym/K, skipping");
                return {};
            }
            SIGNED_LONG ceSym = sig.sym, peSym = 0;
            auto it = _sig.chain().find(sig.K);
            if (it != _sig.chain().end()) peSym = it->second.peId;
            if (!peSym) {
                ctx.log("[GS Dec] hedge — no PE at K=" + StrategyBase::str(sig.K));
                return {};
            }

            SIGNED_LONG qty = (SIGNED_LONG)sig.value;
            if (qty <= 0) return {};

            bool isShort = (sig.type == SignalType::FORWARD_HEDGE);
            int ceSide = isShort ? -1 : +1;
            int peSide = isShort ? +1 : -1;

            ctx.log("[GS Dec] " + std::string(signalName(sig.type))
                     + " " + std::string(isShort ? "SHORT" : "LONG") + " forward"
                     + " K=" + StrategyBase::str(sig.K)
                     + " qty=" + StrategyBase::str(qty)
                     + " sliceLots=" + StrategyBase::str(_p.entrySliceLots));

            // Interleave CE+PE hedge batches for combo ordering
            auto ceB = _splitBatch(ceSym, ceSide, qty, false,
                                   isShort ? "hedge_short_ce" : "hedge_long_ce",
                                   SIG_PRIORITY_HEDGE);
            auto peB = _splitBatch(peSym, peSide, qty, false,
                                   isShort ? "hedge_short_pe" : "hedge_long_pe",
                                   SIG_PRIORITY_HEDGE);
            std::vector<OrderReq> orders;
            orders.reserve(ceB.size() + peB.size());
            for (size_t bi = 0; bi < ceB.size() || bi < peB.size(); ++bi) {
                if (bi < ceB.size()) orders.push_back(ceB[bi]);
                if (bi < peB.size()) orders.push_back(peB[bi]);
            }
            return orders;
        }

        default: return {};
        }
    }

    // ── onExecute: DYNAMIC — called once per batch until done ───────────────
    std::vector<OrderReq> onExecute(const Signal& sig,
                                     const std::vector<Position>& positions,
                                     StrategyContext& ctx) override {
        switch (sig.type) {

        case SignalType::ENTER_STRADDLE: {
            // Decision block states the FULL target qty.
            // StrategyBase drives batching via _resolveQty:
            //   batchQty = min(entrySliceLots * lotSize, remaining)
            //   remaining = totalQty - |PM.netQty(tradeCE)|
            //   Repeats (via dynamicMeta + _afterFill) until remaining = 0.
            // OrderEngine pairs CE+PE as one two-leg combo newOrder call.
            int    zone = (int)sig.value;
            double KLow = sig.K;
            double spot = sig.spot > 0 ? sig.spot : (double)KLow;

            SIGNED_LONG totalQty;
            if (_p.notional > 0 && spot > 0) {
                totalQty = ((SIGNED_LONG)((double)_p.notional / spot / (double)_p.lotSize))
                           * _p.lotSize;
            } else {
                totalQty = _p.qty;
            }
            ctx.log("totalQty=" + StrategyBase::str(totalQty) + " (notional=" + StrategyBase::str(_p.notional)
                     + " spot=" + StrategyBase::str(spot) + " lotSize=" + StrategyBase::str(_p.lotSize) + ")");
            if (totalQty <= 0) {
                ctx.log("[GS Dec] ENTER_STRADDLE qty=0 — signal done");
                return {};
            }

            auto itLow = _sig.chain().find(KLow);
            if (itLow == _sig.chain().end() || !itLow->second.valid()) {
                ctx.log("[GS Dec] ENTER_STRADDLE — no valid KLow=" + StrategyBase::str(KLow));
                return {};
            }
            auto itHigh = std::next(itLow);
            if (itHigh == _sig.chain().end() || !itHigh->second.valid()) {
                ctx.log("[GS Dec] ENTER_STRADDLE — no valid KHigh");
                return {};
            }
            double      KHigh  = itHigh->first;
            SIGNED_LONG ceLow  = itLow->second.ceId,  peLow  = itLow->second.peId;
            SIGNED_LONG ceHigh = itHigh->second.ceId, peHigh = itHigh->second.peId;

            SIGNED_LONG tradeCE, tradePE;
            const char* zoneName = "LOW";
            switch (zone) {
            case GS::Params::ZONE_LOW:
                tradeCE = ceLow;  tradePE = peLow;  zoneName = "LOW";
                _sig.setActive(zone, KLow, KLow, ceLow, peLow, ceLow, peLow);
                break;
            case GS::Params::ZONE_MID:
                tradeCE = ceHigh; tradePE = peLow;  zoneName = "MID";
                _sig.setActive(zone, KLow, KHigh, ceLow, peLow, ceHigh, peHigh);
                break;
            case GS::Params::ZONE_HIGH:
                tradeCE = ceHigh; tradePE = peHigh; zoneName = "HIGH";
                _sig.setActive(zone, KHigh, KHigh, ceHigh, peHigh, ceHigh, peHigh);
                break;
            default:
                ctx.log("[GS Dec] ENTER_STRADDLE unknown zone=" + StrategyBase::str(zone));
                return {};
            }

            ctx.log("[GS Dec] ENTER_STRADDLE zone=" + std::string(zoneName)
                     + " KLow=" + StrategyBase::str(KLow)
                     + " totalQty=" + StrategyBase::str(totalQty)
                     + " sliceLots=" + StrategyBase::str(_p.entrySliceLots));

            // trackTarget=true: StrategyBase computes remaining from PM each
            // batch and caps to min(entrySliceLots*lotSize, remaining).
            // Both legs placed as one two-leg combo newOrder call (TwoLegPool).
            std::vector<OrderReq> result;
            OrderReq ce;
            ce.strategyId  = GAMMA_SHORT_V1_ID;
            ce.symbol      = tradeCE;
            ce.lotMultiple = -1;
            ce.exactQty    = totalQty;
            ce.limitPx     = 0;
            ce.waitForFill = true;
            ce.tag         = "entry_ce";
            ce.priority    = SIG_PRIORITY_ENTRY;
            ce.trackTarget = true;
            OrderReq pe    = ce;
            pe.symbol      = tradePE;
            pe.tag         = "entry_pe";
            result.push_back(ce);
            result.push_back(pe);
            return result;
        }

        case SignalType::EXIT_EOD:
        case SignalType::EXIT_STOP_LOSS:
        case SignalType::EXIT_SIGNAL: {
            auto orders = _squareOff(positions);
            if (orders.empty()) {
                ctx.log("[GS Dec] all flat — exit done ("
                         + std::string(signalName(sig.type)) + ")");
            } else {
                ctx.log("[GS Dec] squareoff " + StrategyBase::str((int)orders.size())
                         + " legs (" + std::string(signalName(sig.type)) + ")");
            }
            return orders;
        }
        default: return {};
        }
    }

private:
    const GS::Params&  _p;
    GammaShortSignal&  _sig;

    // Ratio-squareoff frozen state (see _squareOff). Set on the first exit
    // batch from the full position, reset when flat. Same logic as
    // decision/GammaShorting_v5.h — see that file for the full writeup.
    bool        _sqInited   = false;
    SIGNED_LONG _sqSmallSym = 0, _sqBigSym = 0;
    SIGNED_LONG _sqK        = 1;   // = ceil(bigLots / smallLots)

    // Splits totalQty into multiple orders of ≤(entrySliceLots * lotSize) each.
    // All returned orders are placed simultaneously as a burst.
    std::vector<OrderReq> _splitBatch(SIGNED_LONG sym, int side, SIGNED_LONG totalQty,
                                       bool waitForFill, const char* tag, int prio) const {
        std::vector<OrderReq> orders;
        SIGNED_LONG cap = (_p.entrySliceLots > 0) ? _p.entrySliceLots * _p.lotSize : totalQty;
        SIGNED_LONG rem = totalQty;
        while (rem > 0) {
            SIGNED_LONG batch = std::min(rem, cap);
            orders.push_back({GAMMA_SHORT_V1_ID, sym, side, batch, 0, waitForFill, tag, prio});
            rem -= batch;
        }
        return orders;
    }

    // Build one squareoff OrderReq that closes `qtyUnits` of a leg: buy if the
    // leg is short (netQty<0), sell if long (>0). exactQty overrides the
    // ±1 lotMultiple, so its sign only carries the side.
    static OrderReq _closeReq(SIGNED_LONG sym, SIGNED_LONG netQty, SIGNED_LONG qtyUnits) {
        int side = netQty > 0 ? -1 : +1;
        return {GAMMA_SHORT_V1_ID, sym, side, qtyUnits, 0, true,
                "squareoff", SIG_PRIORITY_EXIT};
    }

    // RATIO SQUAREOFF (same logic as decision/GammaShorting_v5.h's
    // _squareOff — see that file for the full writeup). Called once per exit
    // batch — reads the CURRENT positions and returns THIS batch's orders;
    // empty when flat. With exactly two open legs sized x:y (y>x), close
    // them in a 1:k lot ratio (k=ceil(y/x)), paced by batchLots units/batch,
    // so the bigger leg is unwound at least proportionally and the two stay
    // roughly balanced as they close. k and the small/big-leg identity are
    // FROZEN at the first batch, not recomputed as the legs shrink. Once the
    // remaining sizes can no longer sustain a full 1:k batch, the leftover on
    // BOTH legs is closed outright (no ratio). Anything other than exactly
    // two open legs (e.g. a hedge leg still present) falls back to the
    // original plain budget-capped close-all — this also covers V4's
    // REPOSITION reuse of this same function for "close everything."
    std::vector<OrderReq> _squareOff(const std::vector<Position>& positions) {
        std::vector<const Position*> open;
        for (auto& p : positions) if (p.netQty != 0) open.push_back(&p);

        if (open.empty()) { _sqInited = false; return {}; }   // flat -> done, reset

        // ── Fallback: not a clean 2-leg book -> budget-capped close-all ──────
        if (open.size() != 2) {
            std::vector<OrderReq> orders;
            SIGNED_LONG budget = _p.batchLots > 0 ? _p.batchLots * _p.lotSize
                                                  : std::numeric_limits<SIGNED_LONG>::max();
            for (auto* p : open) {
                if (budget <= 0) break;
                SIGNED_LONG qty = std::min<SIGNED_LONG>(std::abs(p->netQty), budget);
                orders.push_back(_closeReq(p->sym, p->netQty, qty));
                budget -= qty;
            }
            return orders;
        }

        // ── Freeze small/big identity + k on the first batch ─────────────────
        if (!_sqInited) {
            const Position* s = (std::abs(open[0]->netQty) <= std::abs(open[1]->netQty))
                                ? open[0] : open[1];
            const Position* b = (s == open[0]) ? open[1] : open[0];
            _sqSmallSym = s->sym;
            _sqBigSym   = b->sym;
            SIGNED_LONG xLots = std::abs(s->netQty) / _p.lotSize; if (xLots < 1) xLots = 1;
            SIGNED_LONG yLots = std::abs(b->netQty) / _p.lotSize;
            _sqK = (yLots + xLots - 1) / xLots;               // ceil(y/x)
            if (_sqK < 1) _sqK = 1;
            _sqInited = true;
        }

        // Locate the frozen legs in the current book.
        const Position* small = nullptr; const Position* big = nullptr;
        for (auto* p : open) {
            if (p->sym == _sqSmallSym) small = p;
            if (p->sym == _sqBigSym)   big   = p;
        }
        // A frozen leg fully gone but the other remains -> close remainder raw.
        if (!small || !big) {
            std::vector<OrderReq> orders;
            for (auto* p : open)
                orders.push_back(_closeReq(p->sym, p->netQty, std::abs(p->netQty)));
            return orders;
        }

        SIGNED_LONG xLots = std::abs(small->netQty) / _p.lotSize;
        SIGNED_LONG yLots = std::abs(big->netQty)   / _p.lotSize;

        // How many whole 1:k ratio-units are still sustainable.
        SIGNED_LONG maxUnits  = std::min<SIGNED_LONG>(xLots, yLots / _sqK);
        SIGNED_LONG paceUnits = _p.batchLots > 0 ? _p.batchLots : 1;

        if (maxUnits >= 1) {
            SIGNED_LONG u = std::min(paceUnits, maxUnits);
            return { _closeReq(small->sym, small->netQty, u * _p.lotSize),
                     _closeReq(big->sym,   big->netQty,   u * _sqK * _p.lotSize) };
        }

        // Can't sustain a full ratio batch -> dump the remainder on both legs.
        return { _closeReq(small->sym, small->netQty, std::abs(small->netQty)),
                 _closeReq(big->sym,   big->netQty,   std::abs(big->netQty)) };
    }

    // Rounds a raw quantity (computed by the hedge block from its delta
    // offset calculation) up to the nearest whole lot, minimum 1 lot.
    SIGNED_LONG _lotRound(SIGNED_LONG raw) const {
        if (_p.lotSize <= 0) return raw;
        SIGNED_LONG lots = (raw + _p.lotSize - 1) / _p.lotSize;   // ceil
        if (lots <= 0) lots = 1;
        return lots * _p.lotSize;
    }
};