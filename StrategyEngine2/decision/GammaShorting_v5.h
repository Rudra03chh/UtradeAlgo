#pragma once
/**
 * decision/GammaShorting_v5.h
 *
 * Hedge handling (onSignal for FORWARD_HEDGE/REVERSE_HEDGE) and squareoff
 * (onExecute for EXIT_*) are identical to V1 — see decision/GammaShorting_v1.h.
 *
 * ENTER_STRADDLE is the one thing V5 does differently — ASK-REST / BID-REACTIVE:
 *
 *   Each leg gets an ASK role or a BID role from the per-leg spread ratio
 *   spread2/spread1 (see onExecute):
 *     ratio in [0.8, 1.2] -> BOTH legs ASK.
 *     otherwise           -> the cheaper-to-cross leg is BID, the other ASK.
 *
 *   ONLY the ASK-role leg(s) are dispatched here, as RESTING DAY orders.
 *   exit/GammaShorting_v5.h's onTimer/onTick reprice each resting leg to the
 *   current ask every cycle so it never goes stale. trackTarget slices each
 *   to its own remaining qty (target - |netQty|).
 *
 *   The BID-role leg is NEVER dispatched from here. It is fired reactively as
 *   a MARKET order by exit/GammaShorting_v5.h's onFill (_syncLegRace) the
 *   instant the paired ASK leg records a fill, sized to match that fill:
 *     - one ask + one bid: rest the ASK; when it fills, cross the other leg at
 *       market for the filled qty (secure the hard passive leg first, then
 *       grab the easy one — never leg into a naked position).
 *     - both ask: rest both; when either fills by `gap`, onFill shrinks the
 *       other's resting order by `gap` and markets `gap`, keeping the two
 *       legs matched in lockstep.
 */
#include "../includes/StrategyBase.h"
#include "../includes/IBlock.h"
#include "../strategies/GammaShorting_v5/frontend_params.h"
#include "../strategies/GammaShorting_v5/id.h"
#include "../signal/GammaShorting_v5.h"
#include <cmath>
#include <limits>
#include <algorithm>

class GammaShortV5Decision : public IDecisionBlock {
public:
    explicit GammaShortV5Decision(GammaShortV5Signal& sig)
        : _p(sig.params()), _sig(sig) {}

    int  strategyId() const override { return GAMMA_SHORT_V5_ID; }
    void readParams(StrategyBase&) override {}
    void onSetup(StrategyContext&) override {}

    // ── onSignal: STATIC — hedge orders only (ENTER_STRADDLE uses onExecute) ────
    std::vector<OrderReq> onSignal(const Signal& sig, const std::vector<Position>&,
                                    StrategyContext& ctx) override {
        switch (sig.type) {

        case SignalType::ENTER_STRADDLE:
            return {};   // dynamicMeta(0) -> onExecute() handles this instead

        case SignalType::FORWARD_HEDGE:
        case SignalType::REVERSE_HEDGE: {
            if (!sig.sym || sig.K <= 0) {
                ctx.log("[GS5 Dec] hedge — missing sym/K, skipping");
                return {};
            }
            SIGNED_LONG ceSym = sig.sym, peSym = 0;
            auto it = _sig.chain().find(sig.K);
            if (it != _sig.chain().end()) peSym = it->second.peId;
            if (!peSym) {
                ctx.log("[GS5 Dec] hedge — no PE at K=" + StrategyBase::str(sig.K));
                return {};
            }

            SIGNED_LONG qty = (SIGNED_LONG)sig.value;
            if (qty <= 0) return {};

            bool isShort = (sig.type == SignalType::FORWARD_HEDGE);
            int ceSide = isShort ? -1 : +1;
            int peSide = isShort ? +1 : -1;

            ctx.log("[GS5 Dec] " + std::string(signalName(sig.type))
                     + " " + std::string(isShort ? "SHORT" : "LONG") + " forward"
                     + " K=" + StrategyBase::str(sig.K)
                     + " qty=" + StrategyBase::str(qty)
                     + " sliceLots=" + StrategyBase::str(_p.entrySliceLots));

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
            if (totalQty <= 0) {
                ctx.log("[GS5 Dec] ENTER_STRADDLE qty=0 — signal done");
                return {};
            }
            // Let exit know what "done" means for this entry (same totalQty
            // every batch of this signal) — see signal's entryTargetQty()
            // comment: exit's _chaseRestingPrice uses this to recognize a
            // stray resting order once a leg has already reached target,
            // instead of chasing it forever.
            _sig.setEntryTargetQty(totalQty);

            auto itLow = _sig.chain().find(KLow);
            if (itLow == _sig.chain().end() || !itLow->second.valid()) {
                ctx.log("[GS5 Dec] ENTER_STRADDLE — no valid KLow=" + StrategyBase::str(KLow));
                return {};
            }
            auto itHigh = std::next(itLow);
            if (itHigh == _sig.chain().end() || !itHigh->second.valid()) {
                ctx.log("[GS5 Dec] ENTER_STRADDLE — no valid KHigh");
                return {};
            }
            double      KHigh  = itHigh->first;
            SIGNED_LONG ceLow  = itLow->second.ceId,  peLow  = itLow->second.peId;
            SIGNED_LONG ceHigh = itHigh->second.ceId, peHigh = itHigh->second.peId;

            SIGNED_LONG tradeCE, tradePE;
            const char* zoneName = "LOW";
            switch (zone) {
            case GS5::Params::ZONE_LOW:
                tradeCE = ceLow;  tradePE = peLow;  zoneName = "LOW";
                _sig.setActive(zone, KLow, KLow, ceLow, peLow, ceLow, peLow);
                break;
            case GS5::Params::ZONE_MID:
                tradeCE = ceHigh; tradePE = peLow;  zoneName = "MID";
                _sig.setActive(zone, KLow, KHigh, ceLow, peLow, ceHigh, peHigh);
                break;
            case GS5::Params::ZONE_HIGH:
                tradeCE = ceHigh; tradePE = peHigh; zoneName = "HIGH";
                _sig.setActive(zone, KHigh, KHigh, ceHigh, peHigh, ceHigh, peHigh);
                break;
            default:
                ctx.log("[GS5 Dec] ENTER_STRADDLE unknown zone=" + StrategyBase::str(zone));
                return {};
            }

            SIGNED_LONG ceFilled = 0, peFilled = 0;
            for (auto& p : positions) {
                if (p.sym == tradeCE) ceFilled = std::abs(p.netQty);
                if (p.sym == tradePE) peFilled = std::abs(p.netQty);
            }

            // ── ASK-rest vs BID-reactive, decided by spread ratio ──────────────
            // Each leg is assigned an ASK role or a BID role. ASK-role legs
            // rest passively at their own ask (repriced to the moving ask each
            // cycle by exit's onTimer/onTick). BID-role legs are NOT priced or
            // dispatched here — they are fired reactively at MARKET by exit's
            // onFill the instant the paired ASK leg fills (see the dispatch
            // block below and _syncLegRace in exit/GammaShorting_v5.h).
            //
            // Per-leg spread: spread1 = CE's (ask-bid), spread2 = PE's.
            // x1/x2 = remainingQty*(ask-bid) — rupee crossing cost.
            //   spread2/spread1 in [0.8, 1.2] (comparably wide/tight)
            //     -> BOTH legs are ASK: both rest; whichever fills first drags
            //        the other along at market, keeping them lockstep-matched.
            //   otherwise -> the lower-x leg (cheaper to cross) is BID: it is
            //     withheld and crosses at market only once the costlier ASK
            //     leg (which rests) has secured a fill. This secures the hard
            //     passive leg first, then grabs the easy one — never legging
            //     into a naked position.
            double askCe = ctx.ask(tradeCE), bidCe = ctx.bid(tradeCE);
            double askPe = ctx.ask(tradePE), bidPe = ctx.bid(tradePE);
            double spread1 = askCe - bidCe;
            double spread2 = askPe - bidPe;
            SIGNED_LONG refCe = totalQty - ceFilled;
            SIGNED_LONG refPe = totalQty - peFilled;
            double x1 = (double)refCe * spread1;
            double x2 = (double)refPe * spread2;
            double spreadRatio = (spread1 > 1e-9) ? (spread2 / spread1) : 1e9;
            
            bool ceBid, peBid;
            if (spreadRatio >= 0.8 && spreadRatio <= 1.2) {
                ceBid = false; peBid = false;              // both ASK
            } else if (x1 <= x2) {
                ceBid = true;  peBid = false;               // CE cheaper -> CE BID
            } else {
                ceBid = false; peBid = true;                // PE cheaper -> PE BID
            }
            
            double pxCe = ceBid ? bidCe : askCe;
            double pxPe = peBid ? bidPe : askPe;

            ctx.log("[GS5 Dec] ENTER_STRADDLE zone=" + std::string(zoneName)
            + " KLow=" + StrategyBase::str(KLow)
            + " totalQty=" + StrategyBase::str(totalQty)
            + " ceFilled=" + StrategyBase::str(ceFilled)
            + " peFilled=" + StrategyBase::str(peFilled)
            + " spread1(CE)=" + StrategyBase::str(spread1)
            + " spread2(PE)=" + StrategyBase::str(spread2)
            + " ratio=" + StrategyBase::str(spreadRatio)
            + " x1=" + StrategyBase::str(x1) + " x2=" + StrategyBase::str(x2)
            + " -> CE " + (ceBid ? "BID(reactive)" : "ASK(rest)") + "=" + StrategyBase::str(pxCe)
            + " PE " + (peBid ? "BID(reactive)" : "ASK(rest)") + "=" + StrategyBase::str(pxPe));

            // Dispatch ONLY the ASK-role leg(s), as RESTING DAY orders, so
            // exit/GammaShorting_v5.h's onTimer/onTick can reprice them to the
            // current ask each cycle (an IOC would cancel near-instantly,
            // leaving nothing to reprice).
            //
            // A BID-role leg is deliberately NOT dispatched here. It is fired
            // reactively as a MARKET order by exit/GammaShorting_v5.h's onFill
            // leg-sync the instant the ASK leg records a fill, sized to match
            // that fill. This enforces the required sequencing:
            //   - one ask + one bid: only the ASK rests; when it fills, the
            //     other leg crosses at MARKET for the filled qty (secures the
            //     hard/passive leg first, then grabs the easy leg — no naked
            //     leg from a bid filling before the ask).
            //   - both ask: both rest; when either fills, onFill shrinks the
            //     other's resting order by the gap and MARKETs the gap, keeping
            //     the two legs matched in lockstep.
            // Since ratio-in-range -> both ask and otherwise exactly one bid,
            // at least one ASK leg is always dispatched here.
            OrderReq base;
            base.strategyId  = GAMMA_SHORT_V5_ID;
            base.lotMultiple = -1;
            base.exactQty    = totalQty;
            base.waitForFill = true;
            base.priority    = SIG_PRIORITY_ENTRY;
            base.trackTarget = true;
            base.marketOrder = false;

            OrderReq ce = base;
            ce.symbol     = tradeCE; ce.tag = "entry_ce";
            ce.limitPx    = (pxCe > 0) ? (SIGNED_LONG)std::llround(pxCe * 100.0) : 0;
            ce.restingDay = true;

            OrderReq pe = base;
            pe.symbol     = tradePE; pe.tag = "entry_pe";
            pe.limitPx    = (pxPe > 0) ? (SIGNED_LONG)std::llround(pxPe * 100.0) : 0;
            pe.restingDay = true;

            std::vector<OrderReq> result;
            if (!ceBid) result.push_back(ce);   // CE is ASK -> rest it
            if (!peBid) result.push_back(pe);   // PE is ASK -> rest it
            return result;
        }

        case SignalType::EXIT_EOD:
        case SignalType::EXIT_STOP_LOSS:
        case SignalType::EXIT_SIGNAL: {
            auto orders = _squareOff(positions);
            if (orders.empty()) {
                ctx.log("[GS5 Dec] all flat — exit done  ("
                         + std::string(signalName(sig.type)) + ")");
            } else {
                ctx.log("[GS5 Dec] squareoff " + StrategyBase::str((int)orders.size())
                         + " legs (" + std::string(signalName(sig.type)) + ")");
            }
            return orders;
        }
        default: return {};
        }
    }

private:
    const GS5::Params&  _p;
    GammaShortV5Signal&  _sig;

    // Ratio-squareoff frozen state (see _squareOff). Set on the first exit
    // batch from the full position, reset when flat.
    bool        _sqInited   = false;
    SIGNED_LONG _sqSmallSym = 0, _sqBigSym = 0;
    SIGNED_LONG _sqK        = 1;   // = ceil(bigLots / smallLots)

    std::vector<OrderReq> _splitBatch(SIGNED_LONG sym, int side, SIGNED_LONG totalQty,
                                       bool waitForFill, const char* tag, int prio) const {
        std::vector<OrderReq> orders;
        SIGNED_LONG cap = (_p.entrySliceLots > 0) ? _p.entrySliceLots * _p.lotSize : totalQty;
        SIGNED_LONG rem = totalQty;
        while (rem > 0) {
            SIGNED_LONG batch = std::min(rem, cap);
            orders.push_back({GAMMA_SHORT_V5_ID, sym, side, batch, 0, waitForFill, tag, prio});
            rem -= batch;
        }
        return orders;
    }

    // Build one squareoff OrderReq that closes `qtyUnits` of a leg: buy if the
    // leg is short (netQty<0), sell if long (>0). exactQty overrides the
    // ±1 lotMultiple, so its sign only carries the side.
    static OrderReq _closeReq(SIGNED_LONG sym, SIGNED_LONG netQty, SIGNED_LONG qtyUnits) {
        int side = netQty > 0 ? -1 : +1;
        return {GAMMA_SHORT_V5_ID, sym, side, qtyUnits, 0, true,
                "squareoff", SIG_PRIORITY_EXIT};
    }

    // RATIO SQUAREOFF. Called once per exit batch (dynamic exit signal) —
    // reads the CURRENT positions and returns THIS batch's orders; empty when
    // flat. With exactly two open legs sized x:y (y>x), close them in a
    //   1 : k    lot ratio  (k = ceil(y/x)),  paced by batchLots units/batch,
    // so the bigger leg is unwound at least proportionally and the two stay
    // roughly balanced as they close. k and the small/big-leg identity are
    // FROZEN at the first batch (the full position), not recomputed as the
    // legs shrink. Once the remaining sizes can no longer sustain a full 1:k
    // batch, the leftover on BOTH legs is closed outright (no ratio) — the
    // "remaining qty, close without ratio" tail. Anything other than exactly
    // two open legs (e.g. hedge legs present) falls back to a plain
    // budget-capped close-all.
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
};
