#pragma once
/**
 * decision/SkewStrategy.h
 *
 * onSignal()  → STATIC: freeze 3-leg entry structure at signal time
 *
 *   IV_diff = iv50 - iv25_interp (ATM minus wing; high = 50Δ rich).
 *
 *   SELL_SKEW (IV_diff > mean+std, 50Δ rich vs wings) — "Short50Long25":
 *     SELL 50CE   qty50          (rich leg)
 *     BUY  W1CE   qtyW1 = λ×qty      (cheap leg, ~27Δ)
 *     BUY  W2CE   qtyW2 = (1-λ)×qty  (cheap leg, ~23Δ)
 *
 *   BUY_SKEW (IV_diff < mean-std, 50Δ cheap vs wings) — "Long50Short25":
 *     BUY  50CE   qty50          (cheap leg)
 *     SELL W1CE   qtyW1 = λ×qty      (rich leg, ~27Δ)
 *     SELL W2CE   qtyW2 = (1-λ)×qty  (rich leg, ~23Δ)
 *
 *   λ = (d50-dW2)/(dW1-dW2), solved from the selected legs' deltas so
 *   the combined wing exposure exactly replicates the 50Δ leg — the
 *   3-leg position is delta-neutral by construction, no manual tuning.
 *
 * onExecute() → DYNAMIC: squareoff from current PM state per batch
 *   SKEW_REVERT / EXIT_EOD / EXIT_STOP_LOSS / EXIT_SIGNAL
 */
#include "../includes/StrategyBase.h"
#include "../includes/IBlock.h"
#include "../strategies/Skew/frontend_params.h"
#include "../strategies/Skew/id.h"
#include "../signal/Skew.h"
#include <cmath>

class SkewDecision : public IDecisionBlock {
public:
    explicit SkewDecision(const SkewSignal& sig)
        : _p(sig.params()), _sig(sig) {}

    int  strategyId() const override { return SKEW_ID; }
    void readParams(StrategyBase&) override {}
    void onSetup(StrategyContext&) override {}

    // ── STATIC: freeze entry / hedge at signal time ───────────────────────────
    std::vector<OrderReq> onSignal(const Signal& sig,
                                    const std::vector<Position>&,
                                    StrategyContext& ctx) override {
        switch (sig.type) {
        // 3-leg entry is now DYNAMIC: dynamicExclusive routes it to onExecute,
        // where StrategyBase slices each leg by batchLots. Never reached here.
        case SignalType::SELL_SKEW:
        case SignalType::BUY_SKEW:
            return {};
        default: return {};
        }
    }

    // ── DYNAMIC: squareoff from PM at execution time ──────────────────────────
    std::vector<OrderReq> onExecute(const Signal& sig,
                                     const std::vector<Position>& positions,
                                     StrategyContext& ctx) override {
        switch (sig.type) {

        // ── 3-leg entry (DYNAMIC): decision states the full per-leg target;
        //    StrategyBase._resolveQty slices each leg by batchLots*lotSize. ──────
        case SignalType::SELL_SKEW:
        case SignalType::BUY_SKEW: {
            if (!_sig.isSelected()) return {};

            bool sell = (sig.type == SignalType::SELL_SKEW);
            // SELL_SKEW ("Short50Long25"): SELL the rich 50Δ, BUY the cheap
            // wings. BUY_SKEW ("Long50Short25") mirrors: BUY the cheap 50Δ,
            // SELL the rich wings.
            int s50 = sell ? -1 : +1;
            int sW  = sell ? +1 : -1;

            SIGNED_LONG sym50 = _sig.sym50CE();
            SIGNED_LONG symW1 = _sig.symW1CE();
            SIGNED_LONG symW2 = _sig.symW2CE();

            // Size ONCE per entry, while still flat, and cache — so the targets
            // stay fixed across batches (remaining = target - |netQty| is stable).
            bool flat = ctx.netQty(SKEW_ID, sym50) == 0 &&
                        ctx.netQty(SKEW_ID, symW1) == 0 &&
                        ctx.netQty(SKEW_ID, symW2) == 0;
            if (flat) {
                double lambda = _sig.lambda();
                SIGNED_LONG qty50;
                if (_p.notional > 0) {
                    double spot = _sig.currentSpot(ctx);
                    if (spot <= 0) {
                        /* ctx.log("[SK Dec] spot<=0 — skip entry"); */
                        return {};
                    }
                    qty50 = ((SIGNED_LONG)((double)_p.notional / spot / (double)_p.lotSize))
                            * _p.lotSize;
                } else {
                    qty50 = (SIGNED_LONG)(std::round((double)_p.qty / _p.lotSize) * _p.lotSize);
                }
                if (qty50 <= 0) {
                    /* ctx.log("[SK Dec] qty50=0 — skip entry"); */
                    return {};
                }

                SIGNED_LONG wingTotal = 2 * qty50;   // wing delta matches the 50Δ leg
                _t50 = qty50;

                // If a selected wing sits EXACTLY at the 0.25Δ target, no
                // interpolation is needed — put the whole 2*qty50 on that single
                // wing and 0 on the other. Otherwise split λ / (1-λ).
                double tgtWing  = _p.wingDelta();
                const double EXACT = 1e-6;
                if (std::abs(_sig.dW1() - tgtWing) < EXACT) {
                    _tW1 = wingTotal; _tW2 = 0;
                } else if (std::abs(_sig.dW2() - tgtWing) < EXACT) {
                    _tW1 = 0;         _tW2 = wingTotal;
                } else {
                    _tW1 = (SIGNED_LONG)(std::round((double)wingTotal * lambda / _p.lotSize)
                                         * _p.lotSize);
                    _tW2 = wingTotal - _tW1;
                }

                /* ctx.log("[SK Dec] " + std::string(signalName(sig.type))
                         + " lambda=" + StrategyBase::str(lambda)
                         + " qty50=" + StrategyBase::str(_t50)
                         + " qtyW1=" + StrategyBase::str(_tW1)
                         + " qtyW2=" + StrategyBase::str(_tW2)
                         + " batchLots=" + StrategyBase::str(_p.batchLots)+" "); */
            }
            if (_t50 <= 0) return {};

            // Per-batch trace (fires on EVERY onExecute call, unlike the sizing
            // log above which only fires while flat): shows progress per leg so
            // you can see the slices advancing toward the target.
            /* ctx.log("[SK Dec] batch " + std::string(signalName(sig.type))
                     + " 50=" + StrategyBase::str(ctx.netQty(SKEW_ID, sym50)) + "/" + StrategyBase::str(_t50)
                     + " W1=" + StrategyBase::str(ctx.netQty(SKEW_ID, symW1)) + "/" + StrategyBase::str(_tW1)
                     + " W2=" + StrategyBase::str(ctx.netQty(SKEW_ID, symW2)) + "/" + StrategyBase::str(_tW2)); */

            OrderReq l50;
            l50.strategyId  = SKEW_ID;  l50.symbol = sym50;
            l50.lotMultiple = s50;      l50.exactQty = _t50;
            l50.limitPx     = 0;        l50.waitForFill = true;
            l50.trackTarget = true;     l50.priority = SIG_PRIORITY_ENTRY;
            l50.tag = sell ? "sk_sell_50ce" : "sk_buy_50ce";

            OrderReq lw1 = l50;
            lw1.symbol = symW1; lw1.lotMultiple = sW; lw1.exactQty = _tW1;
            lw1.tag = sell ? "sk_buy_w1ce" : "sk_sell_w1ce";

            OrderReq lw2 = l50;
            lw2.symbol = symW2; lw2.lotMultiple = sW; lw2.exactQty = _tW2;
            lw2.tag = sell ? "sk_buy_w2ce" : "sk_sell_w2ce";

            // Skip a zero-qty wing (exact-0.25 case) — a 0-exactQty/±1-lotMultiple
            // leg would otherwise be resolved as 1 lot by _resolveQty.
            std::vector<OrderReq> out;
            out.push_back(l50);
            if (_tW1 > 0) out.push_back(lw1);
            if (_tW2 > 0) out.push_back(lw2);
            return out;
        }

        case SignalType::SKEW_REVERT:
        case SignalType::EXIT_EOD:
        case SignalType::EXIT_STOP_LOSS:
        case SignalType::EXIT_SIGNAL: {
            // for(auto &p : positions) {
                /* ctx.log("[SK Dec] pos sym=" + StrategyBase::str(p.sym)
                         + " netQty=" + StrategyBase::str(p.netQty)
                         + " avgPx=" + StrategyBase::str(p.avgEntryPx)
                         + " pending=" + StrategyBase::str(p.pendingQty)); */
            // }
            auto out = _squareOff(positions);
            if (out.empty()) {
                /* ctx.log("[SK Dec] all flat — exit done ("
                         + std::string(signalName(sig.type)) + ")"); */
            } else {
                /* ctx.log("[SK Dec] squareoff " + StrategyBase::str((int)out.size())
                         + " legs (" + std::string(signalName(sig.type)) + ")"); */
            }
            return out;
        }
        default: return {};
        }
    }

private:
    const SK::Params& _p;
    const SkewSignal& _sig;

    // Per-entry targets, computed once while flat and reused across batches.
    SIGNED_LONG _t50 = 0, _tW1 = 0, _tW2 = 0;

    static std::vector<OrderReq> _squareOff(const std::vector<Position>& pos) {
        std::vector<OrderReq> out;
        for (auto& p : pos) {
            if (p.netQty == 0) continue;
            OrderReq req;
            req.strategyId  = SKEW_ID;
            req.symbol      = p.sym;
            req.lotMultiple = p.netQty < 0 ? +1 : -1;
            req.exactQty    = std::abs(p.netQty);
            req.limitPx     = 0;               // 0 -> resolvePx: bid/ask at touch
            // req.waitForFill = false;
            req.waitForFill = true;
            req.tag         = "squareoff";
            req.priority    = SIG_PRIORITY_EXIT;
            // LIMIT+IOC (marketable-at-touch): fills at the current bid/ask,
            // cancels any unfilled remainder instead of sweeping the book at
            // any price. The stale-handle watchdog (SignalQueue::staleHandles,
            // kIocStaleMs in StrategyBase.h) now force-clears any leg that
            // doesn't confirm, so a missed/cancelled remainder gets retried on
            // the next batch/tick instead of hanging forever — that's what
            // made it safe to drop the true-MARKET sweep here.
            out.push_back(req);
        }
        return out;
    }
};