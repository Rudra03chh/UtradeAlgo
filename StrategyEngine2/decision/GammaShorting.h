// #pragma once
// /**
//  * decision/GammaShorting.h
//  *
//  * Converts GammaShorting signals into concrete orders.
//  *
//  * Signal → Order mapping:
//  *   ENTER_STRADDLE  → SELL 1 lot CE + SELL 1 lot PE at active strike
//  *   FORWARD_HEDGE   → BUY  CE + SELL PE (buy delta)
//  *   REVERSE_HEDGE   → SELL CE + BUY  PE (sell delta)
//  *   EXIT_*          → handled by exit block (squareOff injected there)
//  *
//  * This block knows:
//  *   - which CE/PE to trade (from signal block)
//  *   - how many lots (from params)
//  *   - hedge qty sizing (from D/G ratio in signal)
//  */
// #include "../includes/StrategyBase.h"
// #include "../includes/IBlock.h"
// #include "../strategies/GammaShorting/frontend_params.h"
// #include "../strategies/GammaShorting/id.h"
// #include "../signal/GammaShorting.h"
// #include <cmath>

// class GammaShortDecision : public IDecisionBlock {
// public:
//     explicit GammaShortDecision(const GammaShortSignal& signal)
//         : _p(signal.params()), _signal(signal) {}

//     int  strategyId() const override { return GAMMA_SHORT_ID; }
//     void readParams(StrategyBase& sb) override {}
//     void onSetup(StrategyContext& ctx) override {}

//     std::vector<OrderReq> decide(const std::vector<Signal>& signals,
//                                   const std::vector<Position>& positions,
//                                   StrategyContext& ctx) override {

//         std::vector<OrderReq> orders;

//         for (const auto& sig : signals) {  // already sorted by priority

//             switch (sig.type) {

//             // ── Entry: sell ATM straddle ──────────────────────────────────────
//             case SignalType::ENTER_STRADDLE: {
//                 SIGNED_LONG ce = _signal.activeCE();
//                 SIGNED_LONG pe = _signal.activePE();
//                 if (ce == 0 || pe == 0) break;
//                 if (ctx.getBid(ce) <= 0 || ctx.getBid(pe) <= 0) break;

//                 ctx.log("[GS Decision] ENTER_STRADDLE CE=" +
//                         StrategyBase::str(ce) + " PE=" +
//                         StrategyBase::str(pe));

//                 orders.push_back({
//                     GAMMA_SHORT_ID, ce, -1, 0, 0,
//                     true,           // waitForFill
//                     "entry_ce",
//                     PRIORITY_SIGNAL
//                 });
//                 orders.push_back({
//                     GAMMA_SHORT_ID, pe, -1, 0, 0,
//                     true,
//                     "entry_pe",
//                     PRIORITY_SIGNAL
//                 });
//                 break;
//             }

//             // ── Hedge: buy delta (D/G too positive) ───────────────────────────
//             case SignalType::FORWARD_HEDGE: {
//                 SIGNED_LONG ce = _signal.activeCE();
//                 SIGNED_LONG pe = _signal.activePE();
//                 if (ce == 0 || pe == 0) break;

//                 // Qty from D/G ratio — size to bring x back to band midpoint
//                 SIGNED_LONG qty = _hedgeQty(sig.value);
//                 ctx.log("[GS Decision] FORWARD_HEDGE qty=" +
//                         StrategyBase::str(qty) + " x=" +
//                         StrategyBase::str(sig.value));

//                 orders.push_back({GAMMA_SHORT_ID, ce, +1, qty, 0, false,
//                                    "hedge_ce_buy",  PRIORITY_HEDGE});
//                 orders.push_back({GAMMA_SHORT_ID, pe, -1, qty, 0, false,
//                                    "hedge_pe_sell", PRIORITY_HEDGE});
//                 break;
//             }

//             // ── Hedge: sell delta (D/G too negative) ─────────────────────────
//             case SignalType::REVERSE_HEDGE: {
//                 SIGNED_LONG ce = _signal.activeCE();
//                 SIGNED_LONG pe = _signal.activePE();
//                 if (ce == 0 || pe == 0) break;

//                 SIGNED_LONG qty = _hedgeQty(sig.value);
//                 ctx.log("[GS Decision] REVERSE_HEDGE qty=" +
//                         StrategyBase::str(qty) + " x=" +
//                         StrategyBase::str(sig.value));

//                 orders.push_back({GAMMA_SHORT_ID, ce, -1, qty, 0, false,
//                                    "hedge_ce_sell", PRIORITY_HEDGE});
//                 orders.push_back({GAMMA_SHORT_ID, pe, +1, qty, 0, false,
//                                    "hedge_pe_buy",  PRIORITY_HEDGE});
//                 break;
//             }

//             // ── Exit signals: handled by exit block — no orders here ──────────
//             case SignalType::EXIT_EOD:
//             case SignalType::EXIT_STOP_LOSS:
//             case SignalType::EXIT_SIGNAL:
//             case SignalType::ROLL_EXPIRY:
//                 // Exit block intercepts these and injects squareoff
//                 break;

//             default:
//                 break;
//             }
//         }

//         return orders;
//     }

// private:
//     const GS::Params&       _p;
//     const GammaShortSignal& _signal;

//     // Compute hedge lot qty from D/G ratio distance from band midpoint
//     SIGNED_LONG _hedgeQty(double x) const {
//         double mid  = ((double)_p.ratioMin + (double)_p.ratioMax) / 2.0;
//         double dist = std::abs(x - mid) * 0.5;
//         SIGNED_LONG qty = (SIGNED_LONG)std::ceil(dist / _p.lotSize) * _p.lotSize;
//         return std::max(qty, _p.lotSize);
//     }
// };


#pragma once
/**
 * decision/GammaShorting.h
 *
 * Two-phase order generation:
 *
 *   onSignal()  → STATIC: freeze order structure at signal time
 *     ENTER_STRADDLE → [SELL CE, SELL PE]
 *     FORWARD_HEDGE  → [BUY CE, SELL PE]
 *     REVERSE_HEDGE  → [SELL CE, BUY PE]
 *
 *   onExecute() → DYNAMIC: compute squareoff from current PM each batch
 *     EXIT_EOD / EXIT_STOP_LOSS → squareoff all open positions
 *     Called repeatedly until positions are flat
 */
#include "../includes/StrategyBase.h"
#include "../includes/IBlock.h"
#include "../strategies/GammaShorting/frontend_params.h"
#include "../strategies/GammaShorting/id.h"
#include "../signal/GammaShorting.h"
#include <cmath>

class GammaShortDecision : public IDecisionBlock {
public:
    explicit GammaShortDecision(const GammaShortSignal& sig)
        : _p(sig.params()), _sig(sig) {}

    int  strategyId() const override { return GAMMA_SHORT_ID; }
    void readParams(StrategyBase&) override {}
    void onSetup(StrategyContext&) override {}

    // ── STATIC: freeze order structure NOW ───────────────────────────────────
    std::vector<OrderReq> onSignal(const Signal& sig,
                                    const std::vector<Position>&,
                                    StrategyContext& ctx) override {
        switch (sig.type) {

        case SignalType::ENTER_STRADDLE: {
            SIGNED_LONG ce = _sig.activeCE();
            SIGNED_LONG pe = _sig.activePE();
            if (!ce || !pe) return {};

            // Reject if market data not ready for either leg
            if (ctx.getBid(ce) <= 0 || ctx.getBid(pe) <= 0) {
                ctx.log("[GS Dec] bids not ready CE=" + StrategyBase::str(ctx.getBid(ce))
                        + " PE=" + StrategyBase::str(ctx.getBid(pe)) + " — rejected");
                return {};   // empty = signal not queued
            }

            ctx.log("[GS Dec] ENTER_STRADDLE frozen CE=" +
                    StrategyBase::str(ce) + " PE=" + StrategyBase::str(pe) +
                    " qty=" + StrategyBase::str(_p.qty));
            // return {
            //     {GAMMA_SHORT_ID, ce, -1, 0, _p.qty, true, "entry_ce", SIG_PRIORITY_ENTRY},
            //     {GAMMA_SHORT_ID, pe, -1, 0, _p.qty, true, "entry_pe", SIG_PRIORITY_ENTRY}
            // };
            return {
                {GAMMA_SHORT_ID, ce, -1, _p.qty, 0, true, "entry_ce", SIG_PRIORITY_ENTRY},
                {GAMMA_SHORT_ID, pe, -1, _p.qty, 0, true, "entry_pe", SIG_PRIORITY_ENTRY}
            };
        }

        // case SignalType::FORWARD_HEDGE: {
        //     SIGNED_LONG ce = _sig.activeCE();
        //     SIGNED_LONG pe = _sig.activePE();
        //     if (!ce || !pe) return {};
        //     SIGNED_LONG qty = _hedgeQty(sig.value);
        //     ctx.log("[GS Dec] FORWARD_HEDGE frozen qty=" + StrategyBase::str(qty)
        //             + " x=" + StrategyBase::str(sig.value));
        //     return {
        //         {GAMMA_SHORT_ID, ce, +1, qty,0, false, "hedge_ce_buy",  SIG_PRIORITY_HEDGE},
        //         {GAMMA_SHORT_ID, pe, -1, qty,0, false, "hedge_pe_sell", SIG_PRIORITY_HEDGE}
        //     };
        // }

        // case SignalType::REVERSE_HEDGE: {
        //     SIGNED_LONG ce = _sig.activeCE();
        //     SIGNED_LONG pe = _sig.activePE();
        //     if (!ce || !pe) return {};
        //     SIGNED_LONG qty = _hedgeQty(sig.value);
        //     ctx.log("[GS Dec] REVERSE_HEDGE frozen qty=" + StrategyBase::str(qty)
        //             + " x=" + StrategyBase::str(sig.value));
        //     return {
        //         {GAMMA_SHORT_ID, ce, -1, qty,0, false, "hedge_ce_sell", SIG_PRIORITY_HEDGE},
        //         {GAMMA_SHORT_ID, pe, +1, qty,0, false, "hedge_pe_buy",  SIG_PRIORITY_HEDGE}
        //     };
        // }

        case SignalType::FORWARD_HEDGE:
        case SignalType::REVERSE_HEDGE: {
            SIGNED_LONG ce = _sig.activeCE();
            SIGNED_LONG pe = _sig.activePE();
            if (!ce || !pe) return {};

            // Hedge qty: flatten portfolio delta
            // sig.value = current portfolio delta (in rupees × shares)
            // qty = |delta| / (futures delta per share ≈ 1)
            // Round to lot size
            SIGNED_LONG qty = ((SIGNED_LONG)(std::abs(sig.value) / _p.lotSize) + 1) * _p.lotSize;
            qty = std::max(qty, _p.lotSize);

            ctx.log("[GS Dec] " + std::string(signalName(sig.type))
                    + " D=" + StrategyBase::str(sig.value)
                    + " hedgeQty=" + StrategyBase::str(qty));

            bool buyDelta = (sig.type == SignalType::REVERSE_HEDGE);  // D<0 → buy delta
            return {
                {GAMMA_SHORT_ID, ce, buyDelta?+1:-1, qty,0, false,
                buyDelta?"hedge_ce_buy":"hedge_ce_sell", SIG_PRIORITY_HEDGE},
                {GAMMA_SHORT_ID, pe, buyDelta?-1:+1, qty,0, false,
                buyDelta?"hedge_pe_sell":"hedge_pe_buy", SIG_PRIORITY_HEDGE}
            };
        }

        default: return {};
        }
    }

    // ── DYNAMIC: compute squareoff from current PM state ──────────────────────
    // Called per batchLots until positions flat → signal done
    std::vector<OrderReq> onExecute(const Signal& sig,
                                     const std::vector<Position>& positions,
                                     StrategyContext& ctx) override {
        switch (sig.type) {
        case SignalType::EXIT_EOD:
        case SignalType::EXIT_STOP_LOSS: {
            auto orders = _squareOff(positions);
            if (orders.empty())
                ctx.log("[GS Dec] all flat — exit done ("
                        + std::string(signalName(sig.type)) + ")");
            else
                ctx.log("[GS Dec] squareoff " + StrategyBase::str((int)orders.size())
                        + " legs (" + std::string(signalName(sig.type)) + ")");
            return orders;
        }
        default: return {};
        }
    }

private:
    const GS::Params&       _p;
    const GammaShortSignal& _sig;

    SIGNED_LONG _hedgeQty(double x) const {
        double mid  = ((double)_p.ratioMin + (double)_p.ratioMax) / 2.0;
        SIGNED_LONG q = (SIGNED_LONG)std::ceil(std::abs(x - mid) * 0.5 / _p.lotSize)
                        * _p.lotSize;
        return std::max(q, _p.lotSize);
    }

    static std::vector<OrderReq> _squareOff(const std::vector<Position>& pos) {
        std::vector<OrderReq> out;
        for (auto& p : pos) {
            if (p.netQty == 0) continue;
            out.push_back({
                GAMMA_SHORT_ID, p.sym,
                p.netQty < 0 ? +1 : -1,   // buy to close short, sell to close long
                0, std::abs(p.netQty),
                false, "squareoff", SIG_PRIORITY_EXIT
            });
        }
        return out;
    }
};