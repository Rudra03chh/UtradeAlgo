#pragma once
/**
 * decision/GammaShorting_v3.h
 *
 * ENTER_STRADDLE (tranche signal):
 *   sig.value = tranche index (1-based, 1..numTranches)
 *   sig.K     = current ATM strike
 *   sig.spot  = spot (unused here; spotAtTranche1 from signal used for qty)
 *
 *   The signal block persists an independent trancheQty for this row.
 *   sellCE = max(0, trancheQty - this row's CE sell fills)
 *   sellPE = max(0, trancheQty - this row's PE sell fills)
 *   Broker netQty is intentionally not used: hedge BUYs live in a separate
 *   book and must not cause this or a later tranche to sell extra quantity.
 *   Batched per entrySliceLots (see frontend_params.h), NOT batchLots —
 *   entrySliceLots is deliberately smaller so a hedge signal gets a
 *   preemption point between batches sooner (StrategySignalQueue::advance
 *   can only switch signals BETWEEN batches, never mid-batch).
 *
 * FORWARD_HEDGE (V3 repurpose: close most ITM CE):
 *   sig.sym   = CE symbol to buy back
 *   sig.value = qty (lotSize)
 *   → BUY sig.sym qty (closes short CE position)
 *
 * REVERSE_HEDGE (V3 repurpose: close most ITM PE):
 *   sig.sym   = PE symbol to buy back
 *   sig.value = qty (lotSize)
 *   → BUY sig.sym qty (closes short PE position)
 *
 * onExecute: squareoff all positions in batchLots increments.
 */
#include "../includes/StrategyBase.h"
#include "../includes/IBlock.h"
#include "../strategies/GammaShorting_v3/frontend_params.h"
#include "../strategies/GammaShorting_v3/id.h"
#include "../signal/GammaShorting_v3.h"
#include <cmath>
#include <limits>
#include <algorithm>

class GammaShortV3Decision : public IDecisionBlock {
public:
    explicit GammaShortV3Decision(GammaShortV3Signal& sig)
        : _p(sig.params()), _sig(sig) {}

    int  strategyId() const override { return GAMMA_SHORT_V3_ID; }
    void readParams(StrategyBase&) override {}
    void onSetup(StrategyContext&) override {}

    std::vector<OrderReq> onSignal(const Signal& sig,
                                    const std::vector<Position>&,
                                    StrategyContext& ctx) override {
        switch (sig.type) {

        case SignalType::ENTER_STRADDLE: {
            int trancheId = (int)sig.value;
            auto itATM = _sig.chain().find(sig.K);
            if (itATM == _sig.chain().end() || !itATM->second.valid()) {
                ctx.log("[GS3 Dec] ATM=" + StrategyBase::str(sig.K) + " not in chain");
                return {};
            }

            SIGNED_LONG ceRemaining = _sig.entryRemainingForTranche(trancheId, true);
            SIGNED_LONG peRemaining = _sig.entryRemainingForTranche(trancheId, false);
            SIGNED_LONG cap = _p.entrySliceLots > 0
                            ? _p.entrySliceLots * _p.lotSize
                            : std::numeric_limits<SIGNED_LONG>::max();

            ctx.log("[GS3 Dec] ENTER slice tranche=" + StrategyBase::str(trancheId)
                     + " ATM=" + StrategyBase::str(sig.K)
                     + " ceRemaining=" + StrategyBase::str(ceRemaining)
                     + " peRemaining=" + StrategyBase::str(peRemaining)
                     + " sliceCap=" + StrategyBase::str(cap));

            std::vector<OrderReq> result;
            if (ceRemaining > 0) {
                OrderReq ce;
                ce.strategyId  = GAMMA_SHORT_V3_ID;
                ce.symbol      = itATM->second.ceId;
                ce.lotMultiple = -1;
                ce.exactQty    = std::min(ceRemaining, cap);
                ce.limitPx     = 0;
                ce.waitForFill = true;
                ce.tag         = "gs3_entry_ce";
                ce.priority    = SIG_PRIORITY_ENTRY;
                result.push_back(ce);
            }
            if (peRemaining > 0) {
                OrderReq pe;
                pe.strategyId  = GAMMA_SHORT_V3_ID;
                pe.symbol      = itATM->second.peId;
                pe.lotMultiple = -1;
                pe.exactQty    = std::min(peRemaining, cap);
                pe.limitPx     = 0;
                pe.waitForFill = true;
                pe.tag         = "gs3_entry_pe";
                pe.priority    = SIG_PRIORITY_ENTRY;
                result.push_back(pe);
            }
            return result;
        }

        // V3 hedge repurposes FORWARD/REVERSE_HEDGE to mean:
        //   FORWARD_HEDGE → BUY (close) the most ITM short CE
        //   REVERSE_HEDGE → BUY (close) the most ITM short PE
        case SignalType::FORWARD_HEDGE: {
            SIGNED_LONG ceSym = sig.sym;
            SIGNED_LONG qty   = (SIGNED_LONG)sig.value;
            if (!ceSym || qty <= 0) return {};
            ctx.log("[GS3 Dec] hedge close ITM CE sym=" + StrategyBase::str(ceSym)
                     + " K=" + StrategyBase::str(sig.K)
                     + " qty=" + StrategyBase::str(qty)
                     + " batchLots=" + StrategyBase::str(_p.batchLots));
            // Split the V1-style |D|/2 hedge quantity into batchLots pieces.
            return _splitBatch(ceSym, +1, qty, "gs3_hedge_close_ce");
        }
        case SignalType::REVERSE_HEDGE: {
            SIGNED_LONG peSym = sig.sym;
            SIGNED_LONG qty   = (SIGNED_LONG)sig.value;
            if (!peSym || qty <= 0) return {};
            ctx.log("[GS3 Dec] hedge close ITM PE sym=" + StrategyBase::str(peSym)
                     + " K=" + StrategyBase::str(sig.K)
                     + " qty=" + StrategyBase::str(qty)
                     + " batchLots=" + StrategyBase::str(_p.batchLots));
            return _splitBatch(peSym, +1, qty, "gs3_hedge_close_pe");
        }

        default: return {};
        }
    }

    std::vector<OrderReq> onExecute(const Signal& sig,
                                     const std::vector<Position>& positions,
                                     StrategyContext& ctx) override {
        switch (sig.type) {

        case SignalType::ENTER_STRADDLE:
            // Entry is static, one persisted slice per signal; see onSignal.
            return {};

        case SignalType::EXIT_EOD:
        case SignalType::EXIT_STOP_LOSS:
        case SignalType::EXIT_SIGNAL: {
            auto orders = _squareOff(positions);
            if (orders.empty()) {
                ctx.log("[GS3 Dec] all flat (" + std::string(signalName(sig.type)) + ")");
            } else {
                ctx.log("[GS3 Dec] squareoff " + StrategyBase::str((int)orders.size())
                         + " legs (" + std::string(signalName(sig.type)) + ")");
            }
            return orders;
        }
        default: return {};
        }
    }

private:
    const GS3::Params& _p;
    GammaShortV3Signal& _sig;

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
            orders.push_back({GAMMA_SHORT_V3_ID, sym, side, batch, 0, false,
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
        return {GAMMA_SHORT_V3_ID, sym, side, qtyUnits, 0, true,
                "gs3_squareoff", SIG_PRIORITY_EXIT};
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
    // two open legs (e.g. a hedge leg still present, or several tranches'
    // worth of distinct strikes) falls back to the original plain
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
