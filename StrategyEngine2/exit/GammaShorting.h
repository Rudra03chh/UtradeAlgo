// #pragma once
// /**
//  * exit/GammaShorting.h — Exit conditions for short straddle
//  *
//  * Exits:
//  *   EOD  : at exitHour:exitMin (timer-based, once per day)
//  *   SL   : unrealised PnL < -maxLossPoints (fill-based)
//  */
// #include "../includes/StrategyBase.h"
// #include "../includes/IBlock.h"
// #include "../strategies/GammaShorting/frontend_params.h"
// #include "../strategies/GammaShorting/id.h"
// #include "../signal/GammaShorting.h"
// #include <cmath>

// class GammaShortExit : public IExitBlock {
// public:
//     explicit GammaShortExit(const GammaShortSignal& signal)
//         : _p(signal.params()), _signal(signal) {}

//     int  strategyId() const override { return GAMMA_SHORT_ID; }
//     void readParams(StrategyBase& sb) override {}  // shared via signal
//     void onSetup(StrategyContext& ctx) override {}

//     // ── EOD exit — called every 500ms ────────────────────────────────────────
//     bool shouldExitOnTimer(const std::vector<Position>& pos,
//                             StrategyContext& ctx) override {
//         if (pos.empty()) return false;
//         if (ctx.timeReached((int)_p.exitHour, (int)_p.exitMin)) {
//             ctx.log("[GS Exit] EOD exit triggered");
//             return true;
//         }
//         return false;
//     }

//     // ── Stop-loss — called after every fill ───────────────────────────────────
//     bool shouldExitOnFill(const FillInfo& f,
//                            const std::vector<Position>& pos,
//                            StrategyContext& ctx) override {
//         double pnl = _computePnL(pos, ctx);
//         if (pnl < -(double)_p.maxLossPoints) {
//             ctx.log("[GS Exit] stop-loss pnl=" + StrategyBase::str(pnl));
//             return true;
//         }
//         return false;
//     }

//     // ── Tick-based check — hook for price-breach exit ─────────────────────────
//     bool shouldExitOnTick(SIGNED_LONG sym,
//                            const std::vector<Position>& pos,
//                            StrategyContext& ctx) override {
//         // Uncomment to exit if spot moves > 3% from strike:
//         // double spot = ctx.spotFromFutures(_signal.futSym());
//         // double K    = _signal.activeK();
//         // if (K > 0 && std::abs(spot - K) / K > 0.03) {
//         //     ctx.log("[GS Exit] spot breach");
//         //     return true;
//         // }
//         return false;
//     }

// private:
//     const GS::Params&       _p;
//     const GammaShortSignal& _signal;

//     double _computePnL(const std::vector<Position>& pos,
//                         StrategyContext& ctx) const {
//         double pnl = 0.0;
//         for (const auto& p : pos) {
//             double live = ctx.ltp(p.sym);
//             if (live <= 0) continue;
//             // Short: profit = entry - live; Long: profit = live - entry
//             double pnlPerUnit = p.netQty < 0
//                 ? (p.avgEntryPx - live)
//                 : (live - p.avgEntryPx);
//             pnl += pnlPerUnit * std::abs(p.netQty);
//         }
//         return pnl;
//     }
// };

#pragma once
/**
 * exit/GammaShorting.h
 *
 * Emits DYNAMIC exit signals into the priority queue.
 * Decision block's onExecute() generates the actual squareoff orders.
 *
 *   onTick  → EXIT_STOP_LOSS  when PnL < -maxLossPoints
 *   onTimer → EXIT_EOD        at exitHour:exitMin
 *
 * batchLots from params controls lots-per-execution-step.
 */
#include "../includes/StrategyBase.h"
#include "../includes/IBlock.h"
#include "../strategies/GammaShorting/frontend_params.h"
#include "../strategies/GammaShorting/id.h"
#include "../signal/GammaShorting.h"
#include <map>

class GammaShortExit : public IExitBlock {
public:
    explicit GammaShortExit(const GammaShortSignal& sig)
        : _p(sig.params()), _sig(sig) {}

    int  strategyId() const override { return GAMMA_SHORT_ID; }
    void readParams(StrategyBase&) override {}
    void onSetup(StrategyContext& ctx) override {
        ctx.log("[GS Exit] exitAt=" + StrategyBase::str(_p.exitHour)
                + ":" + StrategyBase::str(_p.exitMin)
                + " maxLoss=" + StrategyBase::str(_p.maxLossPoints)
                + " batchLots=" + StrategyBase::str(_p.batchLots));
    }

    // ── Tick: stop-loss ───────────────────────────────────────────────────────
    std::vector<std::pair<Signal,SignalMeta>>
    onTick(SIGNED_LONG sym, const std::vector<Position>& pos,
           StrategyContext& ctx) override {
        ctx.log("gs exit 1");
        if (pos.empty()) return {};
        ctx.log("gs exit: "+std::to_string(_p.squareoff)); 
        if (_p.squareoff != 0) {
            ctx.log("[GS Exit] squareoff triggered from frontend checkbox");
            return { _make(SignalType::EXIT_SIGNAL, 0, "squareoff checkbox") };
        }

        if (_p.maxLossPoints <= 0) return {};

        // Only check on ticks from our symbols
        SIGNED_LONG ce = _sig.activeCE();
        SIGNED_LONG pe = _sig.activePE();
        if (sym != ce && sym != pe) return {};

        // Unrealized P&L across all legs
        double pnl = 0;
        for (auto& p : pos)
            pnl += (ctx.mid(p.sym) - p.avgEntryPx) * p.netQty;

        if (pnl >= -(double)_p.maxLossPoints) return {};

        char buf[64];
        snprintf(buf, sizeof(buf), "pnl=%.2f < -%.0f",
                 pnl, (double)_p.maxLossPoints);
        ctx.log("[GS Exit] STOP LOSS " + std::string(buf));
        return { _make(SignalType::EXIT_STOP_LOSS, pnl, buf) };
    }

    // ── Timer: EOD ────────────────────────────────────────────────────────────
    std::vector<std::pair<Signal,SignalMeta>>
    onTimer(const std::vector<Position>& pos, StrategyContext& ctx) override {

        if (pos.empty()) return {};
        if (!ctx.timeReached((int)_p.exitHour, (int)_p.exitMin)) return {};

        char buf[32];
        snprintf(buf, sizeof(buf), "EOD %lld:%02lld",
                 (long long)_p.exitHour, (long long)_p.exitMin);
        ctx.log("[GS Exit] " + std::string(buf));
        return { _make(SignalType::EXIT_EOD, 0, buf) };
    }

    std::vector<std::pair<Signal,SignalMeta>>
    onFill(const FillInfo& fi, const std::vector<Position>& pos,
           StrategyContext& ctx) override {
        // Determine buy/sell direction from netQty change
        SIGNED_LONG curQty = 0;
        for (auto& p : pos) if (p.sym == fi.sym) { curQty = p.netQty; break; }
        SIGNED_LONG prevQty = _prevNetQty.count(fi.sym) ? _prevNetQty[fi.sym] : 0;
        bool isBuy = (curQty > prevQty);
        _prevNetQty[fi.sym] = curQty;

        // Accumulate buy/sell turnover for cost calculation
        double fillValue = (fi.fillPx / 100.0) * fi.fillQty;
        if (isBuy) _buyValue  += fillValue;
        else        _sellValue += fillValue;

        // Track avg entry price; stays valid after full close (map retains value)
        for (auto& p : pos)
            if (p.sym == fi.sym) { _avgPx[fi.sym] = p.avgEntryPx; break; }

        // Realized PnL: sold short at avgPx, buying back at fillPx
        bool isSq = fi.tag.find("squareoff") != std::string::npos;
        if (isSq && _avgPx.count(fi.sym))
            _realizedPnl += (_avgPx[fi.sym] - fi.fillPx / 100.0) * fi.fillQty;

        // Unrealized PnL: open positions marked to mid
        double unrealizedPnl = 0.0;
        for (auto& p : pos)
            if (ctx.mid(p.sym) > 0)
                unrealizedPnl += (ctx.mid(p.sym) - p.avgEntryPx) * p.netQty;

        // Transaction costs (cumulative over all fills so far)
        double txnBuy  = 0.0003503 * _buyValue;
        double txnSell = 0.0003503 * _sellValue;
        double sebi    = 0.000001  * _sellValue;
        double cost    = 0.0015    * _sellValue             // STT on sell
                       + txnBuy + txnSell                   // NSE transaction charge
                       + sebi                               // SEBI charges (sell only)
                       + 0.18 * (txnBuy + txnSell + sebi)  // GST on txn+sebi
                       + 0.00003 * _buyValue;               // stamp duty on buy

        double totalPnl = _realizedPnl + unrealizedPnl - cost;
        char buf[320];
        snprintf(buf, sizeof(buf),
                 "[GS PnL] total=%.2f realized=%.2f unrealized=%.2f cost=%.2f"
                 " | fill sym=%lld px=%.2f qty=%lld tag=%s",
                 totalPnl, _realizedPnl, unrealizedPnl, cost,
                 (long long)fi.sym, fi.fillPx / 100.0,
                 (long long)fi.fillQty, fi.tag.c_str());
        ctx.log(std::string(buf));
        return {};
    }

private:
    const GS::Params&       _p;
    const GammaShortSignal& _sig;
    double                  _realizedPnl = 0.0;
    double                  _buyValue    = 0.0;
    double                  _sellValue   = 0.0;
    std::map<SIGNED_LONG, double>       _avgPx;
    std::map<SIGNED_LONG, SIGNED_LONG>  _prevNetQty;

    std::pair<Signal,SignalMeta> _make(SignalType t, double val,
                                       const char* reason) const {
        Signal sig;
        sig.type       = t;
        sig.strategyId = GAMMA_SHORT_ID;
        sig.priority   = SIG_PRIORITY_EXIT;
        sig.value      = val;
        sig.reason     = reason;
        return { sig, dynamicMeta((int)_p.batchLots) };
    }
};