// // #pragma once
// // /**
// //  * hedge/GammaShorting.h — D/G ratio hedge for short straddle
// //  *
// //  * Computes net delta / gamma from filled short positions.
// //  * x = D/G. If outside [ratioMin, ratioMax] → forward hedge.
// //  * LONG hedge:  BUY CE + SELL PE (delta too positive)
// //  * SHORT hedge: SELL CE + BUY PE (delta too negative)
// //  * waitForFill=false always — hedge fires regardless of pending orders.
// //  */
// // #include "../includes/StrategyBase.h"
// // #include "../includes/IBlock.h"
// // #include "../strategies/GammaShorting/frontend_params.h"
// // #include "../strategies/GammaShorting/id.h"
// // #include "../signal/GammaShorting.h"
// // #include <cmath>

// // class GammaShortHedge : public IHedgeBlock {
// // public:
// //     explicit GammaShortHedge(const GammaShortSignal& signal)
// //         : _p(signal.params()), _signal(signal) {}

// //     int strategyId() const override { return GAMMA_SHORT_ID; }

// //     // readParams is empty — params shared via signal.params() reference
// //     void readParams(StrategyBase& sb) override {}
// //     void onSetup(StrategyContext& ctx) override {}

// //     std::vector<OrderReq> onTick(SIGNED_LONG sym, StrategyContext& ctx) override {
// //         SIGNED_LONG ce = _signal.activeCE();
// //         SIGNED_LONG pe = _signal.activePE();
// //         ctx.log("gs hedge 1");
// //         if (ce == 0 || pe == 0) return {};
        
// //         // Only hedge when short position exists
// //         ctx.log("gs hedge 2");
// //         // if (ctx.netQty(GAMMA_SHORT_ID, ce) >= 0) return {};
// //         // ctx.log("gs hedge 3");
        
// //         // Cooldown
// //         ctx.log("gs hedge 3");
// //         if (_lastHedgeMs > 0 &&
// //             ctx.nowMs() - _lastHedgeMs < _p.hedgeCooldownSec * 1000LL)
// //             return {};
            
// //         // double spot = ctx.spotFromFutures(_signal.futSym());
// //         double spot = ctx.spotFromParity(ce,pe,_signal.activeK(),_p.rateX1000/1000.0,ctx.dteYearsOf(ce));
// //         double K    = _signal.activeK();
// //         double T = ctx.dteYearsOf(_signal.activeCE());
// //         double r    = _p.rateX1000 / 1000.0;
// //         ctx.log("[GS Hedge] spot=" + StrategyBase::str(spot) +
// //             " K=" + StrategyBase::str(K) +
// //             " T=" + StrategyBase::str(T) +
// //             " r=" + StrategyBase::str(r));
// //         if (spot<=0||K<=0||T<=0) return {};

// //         // Cache IV — recompute only when price moves > 0.5%
// //         double ceLtp = ctx.ltp(ce);
// //         double peLtp = ctx.ltp(pe);
// //         if (ceLtp > 0 && std::abs(ceLtp - _lastCELtp) > _lastCELtp * 0.005) {
// //             _ivCE = ctx.impliedVol(ceLtp, spot, K, T, r, true,  _ivCE);
// //             _lastCELtp = ceLtp;
// //         }
// //         if (peLtp > 0 && std::abs(peLtp - _lastPELtp) > _lastPELtp * 0.005) {
// //             _ivPE = ctx.impliedVol(peLtp, spot, K, T, r, false, _ivPE);
// //             _lastPELtp = peLtp;
// //         }

// //         SIGNED_LONG cqty = -ctx.netQty(GAMMA_SHORT_ID, ce);
// //         SIGNED_LONG pqty = -ctx.netQty(GAMMA_SHORT_ID, pe);

// //         auto pg = ctx.netGreeks({
// //             { ceLtp, spot, K, T, r, -(double)cqty, true  },
// //             { peLtp, spot, K, T, r, -(double)pqty, false },
// //         });

// //         ctx.log("[GS] Hedge check: D=" + StrategyBase::str(pg.D) +
// //                 " G=" + StrategyBase::str(pg.G));
// //         if (std::abs(pg.G) < 1e-9) return {};

// //         double x = pg.D / pg.G;

// //         if (x >= (double)_p.ratioMin && x <= (double)_p.ratioMax) return {};

// //         // Hedge qty to bring D/G back to midpoint of band
// //         double mid = ((double)_p.ratioMin + (double)_p.ratioMax) / 2.0;
// //         double qf  = std::abs((mid * pg.G - pg.D) * 0.5);
// //         SIGNED_LONG qty = (SIGNED_LONG)std::ceil(qf / _p.lotSize) * _p.lotSize;
// //         if (qty <= 0) qty = _p.lotSize;

// //         bool isLong = (x > _p.ratioMax);
// //         _lastHedgeMs = ctx.nowMs();

// //         ctx.log("[GS] HEDGE x=" + StrategyBase::str(x) +
// //                 " D=" + StrategyBase::str(pg.D) +
// //                 " G=" + StrategyBase::str(pg.G) +
// //                 " side=" + (isLong ? "LONG" : "SHORT") +
// //                 " qty=" + StrategyBase::str(qty));

// //         // waitForFill=false — hedge always fires
// //         if (isLong) {
// //             return {
// //                 { GAMMA_SHORT_ID, ce,  +1, 0, 0, false, "hedge_ce_buy" ,  PRIORITY_HEDGE },
// //                 { GAMMA_SHORT_ID, pe,  -1, 0, 0, false, "hedge_pe_sell" , PRIORITY_HEDGE },
// //             };
// //         } else {
// //             return {
// //                 { GAMMA_SHORT_ID, ce, -1, 0, 0, false, "hedge_ce_sell",  PRIORITY_HEDGE },
// //                 { GAMMA_SHORT_ID, pe, +1, 0, 0, false, "hedge_pe_buy" ,  PRIORITY_HEDGE },
// //             };
// //         }
// //     }

// // private:
// //     const GS::Params&       _p;
// //     const GammaShortSignal& _signal;
// //     double  _ivCE=0.20,  _ivPE=0.20;
// //     double  _lastCELtp=0, _lastPELtp=0;
// //     int64_t _lastHedgeMs=0;
// // };

// #pragma once
// /**
//  * hedge/GammaShorting.h — D/G ratio hedge signal emitter
//  *
//  * Emits Signal{FORWARD_HEDGE} or Signal{REVERSE_HEDGE}
//  * when delta/gamma ratio goes outside [ratioMin, ratioMax].
//  *
//  * Does NOT decide qty or which symbols to trade.
//  * Decision block handles that.
//  */
// #include "../includes/StrategyBase.h"
// #include "../includes/IBlock.h"
// #include "../strategies/GammaShorting/frontend_params.h"
// #include "../strategies/GammaShorting/id.h"
// #include "../signal/GammaShorting.h"
// #include <cmath>

// class GammaShortHedge : public IHedgeBlock {
// public:
//     explicit GammaShortHedge(const GammaShortSignal& signal)
//         : _p(signal.params()), _signal(signal) {}

//     int  strategyId() const override { return GAMMA_SHORT_ID; }
//     void readParams(StrategyBase& sb) override {}
//     void onSetup(StrategyContext& ctx) override {}

//     std::vector<Signal> onTick(SIGNED_LONG sym, StrategyContext& ctx) override {
//         SIGNED_LONG ce = _signal.activeCE();
//         SIGNED_LONG pe = _signal.activePE();
//         if (ce == 0 || pe == 0) return {};

//         // if (ctx.netQty(GAMMA_SHORT_ID, ce) >= 0) return {};
//         ctx.log("GSH1");
//         if (_lastHedgeMs > 0 &&
//             ctx.nowMs() - _lastHedgeMs < _p.hedgeCooldownSec * 1000LL) {
//                 return { Signal::hedge(GAMMA_SHORT_ID, SignalType::COOLDOWN,
//                     0,0,0,"cooldown") };
//                 }
//         ctx.log("GSH2");
        
//         double K    = _signal.activeK() / 100.0;
//         double T    = ctx.dteYearsOf(_p.symbolIdCE);
//         double r    = _p.rateX1000 / 1000.0;
//         double spot = ctx.spotFromParity(ce, pe, K, r, T);
//         ctx.log("GSH3 "+std::to_string(K)+" "+std::to_string(spot));
//         if (spot <= 0) spot = ctx.spotFromFutures(_signal.futSym());
//         if (spot <= 0 || K <= 0 || T <= 0) return {};
        
//         double ceLtp = ctx.ltp(ce);
//         double peLtp = ctx.ltp(pe);
        
//         ctx.log("GSH4");
//         if (ceLtp > 0 && (_lastCELtp <= 0 ||
//             std::abs(ceLtp - _lastCELtp) / _lastCELtp > 0.005)) {
//                 _ivCE = ctx.impliedVol(ceLtp, spot, K, T, r, true,  _ivCE);
//                 _lastCELtp = ceLtp;
//             }
//         ctx.log("GSH5");
//         if (peLtp > 0 && (_lastPELtp <= 0 ||
//             std::abs(peLtp - _lastPELtp) / _lastPELtp > 0.005)) {
//                 _ivPE = ctx.impliedVol(peLtp, spot, K, T, r, false, _ivPE);
//                 _lastPELtp = peLtp;
//             }
            
//         ctx.log("GSH6");
//         SIGNED_LONG cqty = -ctx.netQty(GAMMA_SHORT_ID, ce);
//         SIGNED_LONG pqty = -ctx.netQty(GAMMA_SHORT_ID, pe);
        
//         ctx.log("GSH7");
//         auto pg = ctx.netGreeks({
//             { ceLtp, spot, K, T, r, -(double)cqty, true  },
//             { peLtp, spot, K, T, r, -(double)pqty, false },
//         });
        
//         ctx.log("GSH8");
//         if (std::abs(pg.G) < 1e-9) return {};
//         ctx.log("GSH9");
        
//         double x = pg.D / pg.G;
        
//         if (x >= (double)_p.ratioMin && x <= (double)_p.ratioMax) return {};
        
//         // Outside band — emit hedge signal
//         _lastHedgeMs = ctx.nowMs();
        
//         SignalType type = (x > _p.ratioMax)
//         ? SignalType::FORWARD_HEDGE    // D/G too positive → buy delta
//         : SignalType::REVERSE_HEDGE;   // D/G too negative → sell delta
        
//         return { Signal::hedge(GAMMA_SHORT_ID, type, x, pg.D, pg.G) };
//     }

// private:
//     const GS::Params&       _p;
//     const GammaShortSignal& _signal;
//     double  _ivCE=0.20, _ivPE=0.20;
//     double  _lastCELtp=0, _lastPELtp=0;
//     int64_t _lastHedgeMs=0;
// };

#pragma once
/**
 * hedge/GammaShorting.h
 *
 * FORWARD_HEDGE / REVERSE_HEDGE — STATIC, not exclusive, priority=50
 * No batch cap (hedge is urgent — place full qty immediately)
 *
 * Fires when: D/G ratio outside [ratioMin, ratioMax]
 * Cooldown: hedgeCooldownSec between consecutive hedges
 */
#include "../includes/StrategyBase.h"
#include "../includes/IBlock.h"
#include "../strategies/GammaShorting/frontend_params.h"
#include "../strategies/GammaShorting/id.h"
#include "../signal/GammaShorting.h"
#include <cmath>

class GammaShortHedge : public IHedgeBlock {
public:
    explicit GammaShortHedge(const GammaShortSignal& sig)
        : _p(sig.params()), _sig(sig) {}

    int  strategyId() const override { return GAMMA_SHORT_ID; }
    void readParams(StrategyBase&) override {}
    void onSetup(StrategyContext& ctx) override {
        ctx.log("[GS Hedge] ratioMin=" + StrategyBase::str(_p.ratioMin)
                + " ratioMax=" + StrategyBase::str(_p.ratioMax)
                + " cooldown=" + StrategyBase::str(_p.hedgeCooldownSec) + "s");
    }

    // std::vector<std::pair<Signal,SignalMeta>>
    // onTick(SIGNED_LONG /*sym*/, StrategyContext& ctx) override {

    //     SIGNED_LONG ce = _sig.activeCE();
    //     SIGNED_LONG pe = _sig.activePE();
    //     if (!ce || !pe) return {};

    //     ctx.log("gs hedge1");
    //     // Only hedge when in short straddle
    //     if (ctx.netQty(GAMMA_SHORT_ID, ce) >= 0) return {};
    //     ctx.log("gs hedge2");
        
    //     // Cooldown
    //     if (_lastHedgeMs > 0 &&
    //         ctx.nowMs() - _lastHedgeMs < _p.hedgeCooldownSec * 1000LL) return {};
    //     ctx.log("gs hedge3");
        
    //     // Compute spot
    //     double K    = _sig.activeK();   // rupees
    //     double T    = ctx.dteYearsOf(_p.symbolIdCE);
    //     double r    = _p.rate();
    //     double spot = ctx.spotFromParity(ce, pe, K, r, T);
    //     if (spot <= 0) spot = ctx.spotFromFutures(_sig.futSym());
    //     if (spot <= 0 || K <= 0 || T <= 0) return {};
    //     ctx.log("gs hedge4 spot= "+std::to_string(spot)+" K= "+std::to_string(K));
        
    //     // Update IVs on significant price move (> 0.5%)
    //     double cePx = ctx.ltp(ce), pePx = ctx.ltp(pe);
    //     if (cePx > 0 && (_lastCELtp <= 0 ||
    //         std::abs(cePx - _lastCELtp) / _lastCELtp > 0.005)) {
    //             _ivCE = ctx.impliedVol(cePx, spot, K, T, r, true,  _ivCE);
    //             _lastCELtp = cePx;
    //         }
    //     if (pePx > 0 && (_lastPELtp <= 0 ||
    //         std::abs(pePx - _lastPELtp) / _lastPELtp > 0.005)) {
    //             _ivPE = ctx.impliedVol(pePx, spot, K, T, r, false, _ivPE);
    //             _lastPELtp = pePx;
    //         }
            
    //         // Net portfolio Greeks
    //         SIGNED_LONG cqty = -ctx.netQty(GAMMA_SHORT_ID, ce);
    //         SIGNED_LONG pqty = -ctx.netQty(GAMMA_SHORT_ID, pe);
    //         auto pg = ctx.netGreeks({
    //             { cePx, spot, K, T, r, -(double)cqty, true  },
    //             { pePx, spot, K, T, r, -(double)pqty, false }
    //         });
    //     ctx.log("gs hedge5  D = "+ std::to_string(pg.D)+" G = "+std::to_string(pg.G));
    //     if (std::abs(pg.G) < 1e-9) return {};
    //     ctx.log("gs hedge6");
        
    //     double x = pg.D / pg.G;
    //     if (x >= (double)_p.ratioMin && x <= (double)_p.ratioMax) return {};
    //     ctx.log("gs hedge7 x= "+std::to_string(x));
        
    //     // Hedge needed
    //     _lastHedgeMs = ctx.nowMs();
    //     SignalType type = (x > _p.ratioMax)
    //     ? SignalType::FORWARD_HEDGE
    //     : SignalType::REVERSE_HEDGE;
        
    //     char buf[96];
    //     snprintf(buf, sizeof(buf), "D=%.4f G=%.6f x=%.2f", pg.D, pg.G, x);
        
    //     Signal sig;
    //     sig.type       = type;
    //     sig.strategyId = GAMMA_SHORT_ID;
    //     sig.priority   = SIG_PRIORITY_HEDGE;
    //     sig.tsMs       = ctx.nowMs();
    //     sig.value      = x;
    //     sig.reason     = buf;

    //     // STATIC, not exclusive, no batch cap (place all at once)
    //     return {{sig, staticMeta(0)}};
    // }

    // hedge/GammaShorting.h

    std::vector<std::pair<Signal,SignalMeta>>
    onTick(SIGNED_LONG sym, StrategyContext& ctx) override {

        SIGNED_LONG ce = _sig.activeCE();
        SIGNED_LONG pe = _sig.activePE();
        if (!ce || !pe) return {};
        ctx.log("gshedge1");
        if (ctx.netQty(GAMMA_SHORT_ID, ce) >= 0) return {};
        
        // Cooldown
        if (_lastHedgeMs > 0 &&
            ctx.nowMs() - _lastHedgeMs < _p.hedgeCooldownSec * 1000LL) return {};
            
        double K    = _sig.activeK() ;
        double T    = ctx.dteYearsOf(_p.symbolIdCE);
        T*=365.0;
        double r    = _p.rate();
        double spot = ctx.spotFromParity(ce, pe, K, r, T);  
        ctx.log("gshedge2: k= "+std::to_string(K)+" spot= "+std::to_string(spot) +" tte: "+std::to_string(T));
        if (spot <= 0) spot = ctx.spotFromFutures(_sig.futSym());
        if (spot <= 0 || K <= 0 || T <= 0) return {};

        // Update IVs
        double cePx = ctx.ltp(ce), pePx = ctx.ltp(pe);
        if (cePx > 0 && (_lastCELtp <= 0 || std::abs(cePx-_lastCELtp)/_lastCELtp > 0.005))
            { _ivCE = ctx.impliedVol(cePx,spot,K,T,r,true,_ivCE);  _lastCELtp=cePx; }
        if (pePx > 0 && (_lastPELtp <= 0 || std::abs(pePx-_lastPELtp)/_lastPELtp > 0.005))
            { _ivPE = ctx.impliedVol(pePx,spot,K,T,r,false,_ivPE); _lastPELtp=pePx; }

        // Net portfolio Greeks (short straddle: sell CE qty, sell PE qty)
        SIGNED_LONG cqty = -ctx.netQty(GAMMA_SHORT_ID, ce);
        SIGNED_LONG pqty = -ctx.netQty(GAMMA_SHORT_ID, pe);

        auto pg = ctx.netGreeks({
            { cePx, spot, K, T, r, -(double)cqty, true  },
            { pePx, spot, K, T, r, -(double)pqty, false }
        });
        ctx.log("gshedge3 G = "+std::to_string(pg.G)+ " D= "+std::to_string(pg.D));
        if (std::abs(pg.G) < 1e-9) return {};
        ctx.log("gshedge4");
        
        // ── Hedge point: θ / (2Γ) ────────────────────────────────────────────────
        // θ is negative for short gamma (daily decay income)
        // Use abs(θ) since we want the magnitude of the band
        double hedgePoint = std::sqrt(std::abs(pg.Thet) / (2.0 * std::abs(pg.G)));
        // hedgePoint = 0.0;

        char buf[128];
        snprintf(buf, sizeof(buf),
            "D=%.4f G=%.6f T=%.4f hedgePt=%.4f |D|=%.4f",
            pg.D, pg.G, pg.Thet, hedgePoint, std::abs(pg.D));
        ctx.log("gshedge5");
        ctx.log("[GS Hedge] " + std::string(buf));
        
        // Within band — no hedge needed
        if (std::abs(pg.D) <= hedgePoint) return {};
        
        ctx.log("gshedge6");
        // ── Hedge needed ──────────────────────────────────────────────────────────
        _lastHedgeMs = ctx.nowMs();
        SignalType type = (pg.D > 0)
            ? SignalType::FORWARD_HEDGE    // delta positive → sell delta
            : SignalType::REVERSE_HEDGE;   // delta negative → buy delta

        Signal sig;
        sig.type       = type;
        sig.strategyId = GAMMA_SHORT_ID;
        sig.priority   = SIG_PRIORITY_HEDGE;
        sig.tsMs       = ctx.nowMs();
        sig.value      = pg.D;            // current portfolio delta
        sig.reason     = buf;

        return {{sig, staticMeta(0)}};
    }

private:
    const GS::Params&       _p;
    const GammaShortSignal& _sig;
    double  _ivCE=0.20, _ivPE=0.20;
    double  _lastCELtp=0, _lastPELtp=0;
    int64_t _lastHedgeMs=0;
};