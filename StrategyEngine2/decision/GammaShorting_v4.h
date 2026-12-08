#pragma once
/**
 * decision/GammaShorting_v4.h
 *
 * ENTER_STRADDLE:
 *   sig.value = zone (0=LOW, 1=MID, 2=HIGH)   sig.K = K_low
 *   sig.spot  = spot at fire time
 *   qty = floor(notional / sig.spot / lotSize) * lotSize
 *   Zone mapping (identical to V1):
 *     ZONE_LOW  → SELL CE+PE @ K_low
 *     ZONE_MID  → SELL PE@K_low + CE@K_high
 *     ZONE_HIGH → SELL CE+PE @ K_high
 *
 * FORWARD_HEDGE / REVERSE_HEDGE:
 *   Synthetic forward (near-mode hedge) — same as V1:
 *     FORWARD_HEDGE (D>0) → SELL CE + BUY PE  @ resolved ATM K
 *     REVERSE_HEDGE (D<0) → BUY  CE + SELL PE @ resolved ATM K
 *   sig.sym = CE symbol, sig.K = ATM strike, sig.value = qty
 *
 * EXIT_*: squareoff all positions (also used for reposition signal from hedge).
 */
#include "../includes/StrategyBase.h"
#include "../includes/IBlock.h"
#include "../strategies/GammaShorting_v4/frontend_params.h"
#include "../strategies/GammaShorting_v4/id.h"
#include "../signal/GammaShorting_v4.h"
#include <cmath>
#include <limits>
#include <algorithm>

class GammaShortV4Decision : public IDecisionBlock {
public:
    explicit GammaShortV4Decision(GammaShortV4Signal& sig)
        : _p(sig.params()), _sig(sig) {}

    int  strategyId() const override { return GAMMA_SHORT_V4_ID; }
    void readParams(StrategyBase&) override {}
    void onSetup(StrategyContext&) override {}

    std::vector<OrderReq> onSignal(const Signal& sig,
                                    const std::vector<Position>&,
                                    StrategyContext& ctx) override {
        switch (sig.type) {

        case SignalType::ENTER_STRADDLE:
            // Never reached: dynamicMeta routes to onExecute instead.
            return {};

        case SignalType::FORWARD_HEDGE:
        case SignalType::REVERSE_HEDGE: {
            if (!sig.sym || sig.K <= 0) return {};
            SIGNED_LONG ceSym = sig.sym, peSym = 0;
            auto it = _sig.chain().find(sig.K);
            if (it != _sig.chain().end()) peSym = it->second.peId;
            if (!peSym) {
                ctx.log("[GS4 Dec] no PE at K=" + StrategyBase::str(sig.K));
                return {};
            }
            SIGNED_LONG qty = (SIGNED_LONG)sig.value;
            if (qty <= 0) return {};

            bool isShort = (sig.type == SignalType::FORWARD_HEDGE);
            int  ceSide  = isShort ? -1 : +1;
            int  peSide  = isShort ? +1 : -1;
            ctx.log("[GS4 Dec] " + std::string(signalName(sig.type))
                     + " K=" + StrategyBase::str(sig.K)
                     + " qty=" + StrategyBase::str(qty)
                     + " batchLots=" + StrategyBase::str(_p.batchLots));

            // Split the hedge qty into batchLots-sized pieces and interleave
            // CE+PE (identical to V1/V2). The decision states the parts; the
            // queue places them. Without this the whole qty went out as one order.
            auto ceB = _splitBatch(ceSym, ceSide, qty, "gs4_hedge_ce");
            auto peB = _splitBatch(peSym, peSide, qty, "gs4_hedge_pe");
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

    std::vector<OrderReq> onExecute(const Signal& sig,
                                     const std::vector<Position>& positions,
                                     StrategyContext& ctx) override {
        switch (sig.type) {

        case SignalType::ENTER_STRADDLE: {
            int    zone = (int)sig.value;
            double KLow = sig.K;
            double spot = sig.spot > 0 ? sig.spot : KLow;

            SIGNED_LONG qty =
                ((SIGNED_LONG)((double)_p.notional / spot / (double)_p.lotSize))
                * _p.lotSize;
            if (qty <= 0) {
                ctx.log("[GS4 Dec] ENTER_STRADDLE qty=0 — signal done");
                return {};
            }

            auto itLow = _sig.chain().find(KLow);
            if (itLow == _sig.chain().end() || !itLow->second.valid()) {
                ctx.log("[GS4 Dec] ENTER_STRADDLE no valid KLow=" + StrategyBase::str(KLow));
                return {};
            }
            auto itHigh = std::next(itLow);
            if (itHigh == _sig.chain().end() || !itHigh->second.valid()) {
                ctx.log("[GS4 Dec] ENTER_STRADDLE no valid KHigh");
                return {};
            }
            double KHigh = itHigh->first;

            SIGNED_LONG ceLow  = itLow->second.ceId,  peLow  = itLow->second.peId;
            SIGNED_LONG ceHigh = itHigh->second.ceId, peHigh = itHigh->second.peId;

            SIGNED_LONG tradeCE, tradePE;
            const char* zoneName = "LOW";
            switch (zone) {
            case GS4::Params::ZONE_LOW:
                tradeCE = ceLow; tradePE = peLow; zoneName = "LOW";
                if (_sig.activeCELow() == 0)
                    _sig.setActive(zone, KLow, KLow, ceLow, peLow, ceLow, peLow);
                break;
            case GS4::Params::ZONE_MID:
                tradeCE = ceHigh; tradePE = peLow; zoneName = "MID";
                if (_sig.activeCELow() == 0)
                    _sig.setActive(zone, KLow, KHigh, ceLow, peLow, ceHigh, peHigh);
                break;
            case GS4::Params::ZONE_HIGH:
                tradeCE = ceHigh; tradePE = peHigh; zoneName = "HIGH";
                if (_sig.activeCELow() == 0)
                    _sig.setActive(zone, KHigh, KHigh, ceHigh, peHigh, ceHigh, peHigh);
                break;
            default:
                ctx.log("[GS4 Dec] ENTER_STRADDLE unknown zone=" + StrategyBase::str(zone));
                return {};
            }

            ctx.log("[GS4 Dec] ENTER_STRADDLE zone=" + std::string(zoneName)
                     + " KLow=" + StrategyBase::str(KLow)
                     + " totalQty=" + StrategyBase::str(qty)
                     + " batchLots=" + StrategyBase::str(_p.batchLots));

            std::vector<OrderReq> result;
            OrderReq ce;
            ce.strategyId  = GAMMA_SHORT_V4_ID;
            ce.symbol      = tradeCE;
            ce.lotMultiple = -1;
            ce.exactQty    = qty;
            ce.limitPx     = 0;
            ce.waitForFill = true;
            ce.tag         = "gs4_entry_ce";
            ce.priority    = SIG_PRIORITY_ENTRY;
            ce.trackTarget = true;
            OrderReq pe    = ce;
            pe.symbol      = tradePE;
            pe.tag         = "gs4_entry_pe";
            result.push_back(ce);
            result.push_back(pe);
            return result;
        }

        case SignalType::EXIT_EOD:
        case SignalType::EXIT_STOP_LOSS:
        case SignalType::EXIT_SIGNAL: {
            auto orders = _squareOff(positions);
            if (orders.empty()) {
                ctx.log("[GS4 Dec] all flat (" + std::string(signalName(sig.type)) + ")");
            } else {
                ctx.log("[GS4 Dec] squareoff " + StrategyBase::str((int)orders.size())
                         + " legs");
            }
            return orders;
        }

        // Hedge's FAR-mode reposition: close every held leg first, and only
        // once fully flat, rebuild a fresh ATM straddle at current spot.
        // Phase is tracked purely by sig.tsMs (a fresh REPOSITION signal has
        // a new tsMs each time hedge fires it) — no reliance on position
        // state to infer phase, which is what let the old resetForReentry()
        // approach race (its flat-check looked at the wrong symbol).
        case SignalType::REPOSITION: {
            if (sig.tsMs != _repoSessionTs) {
                _repoSessionTs  = sig.tsMs;
                _repoRebuilding = false;
            }

            if (!_repoRebuilding) {
                auto closeOrders = _squareOff(positions);
                if (!closeOrders.empty()) {
                    ctx.log("[GS4 Dec] REPOSITION closing "
                            + StrategyBase::str((int)closeOrders.size()) + " legs");
                    return closeOrders;
                }
                // Flat now — clear the cached active strike so the rebuild
                // below re-resolves it fresh, and switch to rebuild phase.
                _sig.clearActiveStrike();
                _repoRebuilding = true;
            }

            // Phase 2: rebuild ATM straddle at current spot (always a single
            // straddle at the nearest strike — not zone-dependent like the
            // normal entry — since the whole point of a reposition is to
            // recenter tightly on spot).
            double spot = _sig.atmParitySpot(ctx);
            if (spot <= 0) {
                ctx.log("[GS4 Dec] REPOSITION: no spot, abandoning rebuild");
                _repoRebuilding = false;
                return {};
            }

            double step = (double)_p.strikeStep;
            double atmK = std::round(spot / step) * step;
            auto it = _sig.chain().find(atmK);
            if (it == _sig.chain().end() || !it->second.valid()) {
                ctx.log("[GS4 Dec] REPOSITION: no valid ATM strike K="
                        + StrategyBase::str(atmK));
                _repoRebuilding = false;
                return {};
            }

            SIGNED_LONG qty =
                ((SIGNED_LONG)((double)_p.notional / spot / (double)_p.lotSize))
                * _p.lotSize;
            if (qty <= 0) {
                ctx.log("[GS4 Dec] REPOSITION: qty=0, done");
                _repoRebuilding = false;
                return {};
            }

            if (_sig.activeCELow() == 0)
                _sig.setActive(GS4::Params::ZONE_LOW, atmK, atmK,
                                it->second.ceId, it->second.peId,
                                it->second.ceId, it->second.peId);

            ctx.log("[GS4 Dec] REPOSITION rebuilding ATM straddle K="
                    + StrategyBase::str(atmK) + " qty=" + StrategyBase::str(qty));

            // Overwrite the hedge's close-time snapshot with the rebuild-time
            // context — the rebuild is a fresh decision (new ATM straddle at
            // current spot), made once flat, not at the original drift-trigger.
            ctx.snapshotOrder(GAMMA_SHORT_V4_ID, spot, 0.0, 0.0, 0.0, 0.0,
                               "REPOSITION_REBUILD");

            std::vector<OrderReq> result;
            OrderReq ce;
            ce.strategyId  = GAMMA_SHORT_V4_ID;
            ce.symbol      = it->second.ceId;
            ce.lotMultiple = -1;
            ce.exactQty    = qty;
            ce.limitPx     = 0;
            ce.waitForFill = true;
            ce.tag         = "gs4_reposition_ce";
            ce.priority    = SIG_PRIORITY_ENTRY;
            ce.trackTarget = true;
            OrderReq pe    = ce;
            pe.symbol      = it->second.peId;
            pe.tag         = "gs4_reposition_pe";
            result.push_back(ce);
            result.push_back(pe);
            return result;
        }

        default: return {};
        }
    }

private:
    const GS4::Params& _p;
    GammaShortV4Signal& _sig;

    // REPOSITION phase tracking (see onExecute's REPOSITION case).
    int64_t _repoSessionTs  = -1;    // tsMs of the in-progress REPOSITION signal
    bool    _repoRebuilding = false; // false=closing old legs, true=rebuilding ATM straddle

    // Ratio-squareoff frozen state (see _squareOff). Set on the first exit
    // batch from the full position, reset when flat. Same logic as
    // decision/GammaShorting_v5.h — see that file for the full writeup.
    // Shared by both the terminal EXIT_* cases AND REPOSITION's "close
    // everything" phase — resets to unfrozen whenever positions go flat, so
    // a REPOSITION close-then-rebuild cycle never leaks stale state into a
    // later real exit.
    bool        _sqInited   = false;
    SIGNED_LONG _sqSmallSym = 0, _sqBigSym = 0;
    SIGNED_LONG _sqK        = 1;   // = ceil(bigLots / smallLots)

    // Splits totalQty into multiple orders of <=(batchLots * lotSize) each,
    // so a large hedge is placed in parts rather than one big order (V1 parity).
    std::vector<OrderReq> _splitBatch(SIGNED_LONG sym, int side,
                                       SIGNED_LONG totalQty, const char* tag) const {
        std::vector<OrderReq> orders;
        SIGNED_LONG cap = (_p.batchLots > 0) ? _p.batchLots * _p.lotSize : totalQty;
        SIGNED_LONG rem = totalQty;
        while (rem > 0) {
            SIGNED_LONG batch = std::min(rem, cap);
            orders.push_back({GAMMA_SHORT_V4_ID, sym, side, batch, 0, false,
                               tag, SIG_PRIORITY_HEDGE});
            rem -= batch;
        }
        return orders;
    }

    // Build one squareoff OrderReq that closes `qtyUnits` of a leg: buy if the
    // leg is short (netQty<0), sell if long (>0). exactQty overrides the
    // ±1 lotMultiple, so its sign only carries the side.
    static OrderReq _closeReq(SIGNED_LONG sym, SIGNED_LONG netQty, SIGNED_LONG qtyUnits) {
        int side = netQty > 0 ? -1 : +1;
        return {GAMMA_SHORT_V4_ID, sym, side, qtyUnits, 0, true,
                "gs4_squareoff", SIG_PRIORITY_EXIT};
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
    // original plain budget-capped close-all.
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
