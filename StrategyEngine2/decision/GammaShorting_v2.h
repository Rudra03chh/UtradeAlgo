#pragma once
/**
 * decision/GammaShorting_v2.h
 *
 * ENTER_STRADDLE (signal carries ATM=K, StraddlePrice=S, spot):
 *   CE strike = ceil((A + 2*S) / strikeStep) * strikeStep
 *   PE strike = floor((A - 2*S) / strikeStep) * strikeStep
 *   x_lots = floor(notional / spot / lotSize)
 *
 *   Delta-weighted sizing (equalises dollar-delta across legs):
 *     if |CE_delta| > |PE_delta|:
 *         pe_qty = x_lots * lotSize
 *         ce_qty = floor(x_lots * |PE_delta|/|CE_delta|) * lotSize
 *     else:
 *         ce_qty = x_lots * lotSize
 *         pe_qty = floor(x_lots * |CE_delta|/|PE_delta|) * lotSize
 *
 * FORWARD_HEDGE / REVERSE_HEDGE: identical to V1 — synthetic forward at
 * dynamically resolved ATM strike carried on sig.K / sig.sym.
 *
 * onExecute: squareoff all positions in batchLots increments.
 */
#include "../includes/StrategyBase.h"
#include "../includes/IBlock.h"
#include "../strategies/GammaShorting_v2/frontend_params.h"
#include "../strategies/GammaShorting_v2/id.h"
#include "../signal/GammaShorting_v2.h"
#include <cmath>
#include <limits>
#include <algorithm>

class GammaShortV2Decision : public IDecisionBlock {
public:
    explicit GammaShortV2Decision(GammaShortV2Signal& sig)
        : _p(sig.params()), _sig(sig) {}

    int  strategyId() const override { return GAMMA_SHORT_V2_ID; }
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
            if (!sig.sym || sig.K <= 0) {
                ctx.log("[GS2 Dec] " + std::string(signalName(sig.type))
                         + " — missing sym/K, skipping");
                return {};
            }
            SIGNED_LONG ceSym = sig.sym, peSym = 0;
            auto it = _sig.chain().find(sig.K);
            if (it != _sig.chain().end()) peSym = it->second.peId;
            if (!peSym) {
                ctx.log("[GS2 Dec] " + std::string(signalName(sig.type))
                         + " — no PE at K=" + StrategyBase::str(sig.K));
                return {};
            }
            SIGNED_LONG qty = (SIGNED_LONG)sig.value;
            if (qty <= 0) return {};

            bool isShort = (sig.type == SignalType::FORWARD_HEDGE);
            int ceSide   = isShort ? -1 : +1;
            int peSide   = isShort ? +1 : -1;

            ctx.log("[GS2 Dec] " + std::string(signalName(sig.type))
                     + " " + std::string(isShort ? "SHORT" : "LONG") + " forward"
                     + " K=" + StrategyBase::str(sig.K)
                     + " qty=" + StrategyBase::str(qty)
                     + " batchLots=" + StrategyBase::str(_p.batchLots));

            // Split the hedge qty into batchLots-sized pieces and interleave
            // CE+PE (identical to V1). The decision states the parts; the queue
            // places them. Without this the whole qty went out as one order.
            auto ceB = _splitBatch(ceSym, ceSide, qty,
                                   isShort ? "gs2_hedge_fwd_ce" : "gs2_hedge_rev_ce");
            auto peB = _splitBatch(peSym, peSide, qty,
                                   isShort ? "gs2_hedge_fwd_pe" : "gs2_hedge_rev_pe");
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
            double ceK, peK; SIGNED_LONG ceSym, peSym; double spot;

            // ── Resume path: restart recovered the strike pair already ──────
            // (see signal/GammaShorting_v2.h's onSetup/wasResumed). Trade the
            // ALREADY-SET _activeCE/_activePE strikes directly — do NOT
            // re-derive ceK/peK from sig.K/sig.value (A/S), since on resume
            // sig.value=0 and that formula would collapse both legs onto the
            // wrong strike instead of the one already partially built.
            if (_sig.wasResumed()) {
                ceK   = _sig.activeCEStrike();
                peK   = _sig.activePEStrike();
                ceSym = _sig.activeCE();
                peSym = _sig.activePE();
                spot  = sig.spot > 0 ? sig.spot : ceK;
                if (!ceSym || !peSym) {
                    ctx.log("[GS2 Dec] RESUME — missing recovered CE/PE symbol, aborting");
                    return {};
                }
            } else {
                double A = sig.K;
                double S = sig.value;
                spot     = sig.spot > 0 ? sig.spot : A;

                double step = (double)_p.strikeStep;
                double mul  = _p.strangeMulX10 / 10.0;
                ceK = std::ceil((A + mul * S) / step) * step;
                peK = std::floor((A - mul * S) / step) * step;

                auto itCE = _sig.chain().find(ceK);
                auto itPE = _sig.chain().find(peK);
                if (itCE == _sig.chain().end() || !itCE->second.valid()) {
                    ctx.log("[GS2 Dec] CE strike " + StrategyBase::str(ceK) + " not in chain");
                    return {};
                }
                if (itPE == _sig.chain().end() || !itPE->second.valid()) {
                    ctx.log("[GS2 Dec] PE strike " + StrategyBase::str(peK) + " not in chain");
                    return {};
                }
                ceSym = itCE->second.ceId;
                peSym = itPE->second.peId;
            }

            // Compute target quantities once on first call; reuse on subsequent batches.
            if (_targetCEQty == 0) {
                double T = ctx.dteYearsOf(_p.symbolIdCE) * 365.0;
                double r = _p.rate();
                double deltaCE = 0.16, deltaPE = 0.16;
                double ltpCE = ctx.ltp(ceSym), ltpPE = ctx.ltp(peSym);
                if (ltpCE > 0 && T > 0) {
                    OptionLeg l = {ltpCE, spot, ceK, T, r, 1.0, true};
                    auto g = ctx.netGreeks({l});
                    if (std::abs(g.D) > 1e-6) deltaCE = std::abs(g.D);
                }
                if (ltpPE > 0 && T > 0) {
                    OptionLeg l = {ltpPE, spot, peK, T, r, 1.0, false};
                    auto g = ctx.netGreeks({l});
                    if (std::abs(g.D) > 1e-6) deltaPE = std::abs(g.D);
                }
                SIGNED_LONG xLots = (SIGNED_LONG)((double)_p.notional / spot / (double)_p.lotSize);
                if (xLots <= 0) {
                    ctx.log("[GS2 Dec] xLots=0 — signal done");
                    return {};
                }
                if (deltaCE > deltaPE) {
                    _targetPEQty = xLots * _p.lotSize;
                    _targetCEQty = (SIGNED_LONG)(xLots * deltaPE / deltaCE) * _p.lotSize;
                } else {
                    _targetCEQty = xLots * _p.lotSize;
                    _targetPEQty = (SIGNED_LONG)(xLots * deltaCE / deltaPE) * _p.lotSize;
                }
                if (_targetCEQty <= 0 || _targetPEQty <= 0) {
                    ctx.log("[GS2 Dec] delta-weight qty=0 — signal done");
                    return {};
                }
                _sig.setActive(ceK, ceSym, peK, peSym);
                _sig.clearResumed();
                ctx.log("[GS2 Dec] ENTER_STRANGLE"
                         " ceK=" + StrategyBase::str(ceK)
                         + " peK=" + StrategyBase::str(peK)
                         + " ceQty=" + StrategyBase::str(_targetCEQty)
                         + " peQty=" + StrategyBase::str(_targetPEQty)
                         + " dCE=" + std::to_string(deltaCE)
                         + " dPE=" + std::to_string(deltaPE)
                         + " batchLots=" + StrategyBase::str(_p.batchLots));
            }

            // trackTarget=true: _resolveQty computes remaining = targetQty - |PM.netQty|
            // per leg and caps to batchLots. signalDone() when both legs reach target.
            std::vector<OrderReq> result;
            OrderReq ce;
            ce.strategyId  = GAMMA_SHORT_V2_ID;
            ce.symbol      = ceSym;
            ce.lotMultiple = -1;
            ce.exactQty    = _targetCEQty;
            ce.limitPx     = 0;
            ce.waitForFill = true;
            ce.tag         = "gs2_entry_ce";
            ce.priority    = SIG_PRIORITY_ENTRY;
            ce.trackTarget = true;
            OrderReq pe    = ce;
            pe.symbol      = peSym;
            pe.exactQty    = _targetPEQty;
            pe.tag         = "gs2_entry_pe";
            result.push_back(ce);
            result.push_back(pe);
            return result;
        }

        case SignalType::EXIT_EOD:
        case SignalType::EXIT_STOP_LOSS:
        case SignalType::EXIT_SIGNAL: {
            auto orders = _squareOff(positions);
            if (orders.empty()) {
                ctx.log("[GS2 Dec] all flat — exit done ("
                         + std::string(signalName(sig.type)) + ")");
            } else {
                ctx.log("[GS2 Dec] squareoff " + StrategyBase::str((int)orders.size())
                         + " legs (" + std::string(signalName(sig.type)) + ")");
            }
            return orders;
        }
        default: return {};
        }
    }

private:
    const GS2::Params& _p;
    GammaShortV2Signal& _sig;
    SIGNED_LONG _targetCEQty = 0;
    SIGNED_LONG _targetPEQty = 0;

    // Ratio-squareoff frozen state (see _squareOff). Set on the first exit
    // batch from the full position, reset when flat. Same logic as
    // decision/GammaShorting_v5.h — see that file for the full writeup.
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
            orders.push_back({GAMMA_SHORT_V2_ID, sym, side, batch, 0, false,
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
        return {GAMMA_SHORT_V2_ID, sym, side, qtyUnits, 0, true,
                "gs2_squareoff", SIG_PRIORITY_EXIT};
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
