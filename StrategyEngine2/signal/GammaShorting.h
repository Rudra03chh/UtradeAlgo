// // #pragma once
// // /**
// //  * signal/GammaShorting.h — Short straddle entry signal
// //  *
// //  * At entryHour:entryMin, sells CE + PE at ATM (or offset) strike.
// //  * Subscribes ± strikesRange strikes in onSetup.
// //  * Builds all order pools upfront.
// //  */
// // #include "../includes/StrategyBase.h"
// // #include "../includes/IBlock.h"
// // #include "../strategies/GammaShorting/frontend_params.h"
// // #include "../strategies/GammaShorting/id.h"
// // #include <map>
// // #include <cmath>

// // class GammaShortSignal : public ISignalBlock {
// // public:
// //     GammaShortSignal() = default;

// //     int strategyId() const override { return GAMMA_SHORT_ID; }

// //     // ── readParams: reads ALL params automatically ────────────────────────────
// //     // Called by StrategyBase::addSignal() — quant does not call this directly.
// //     // Label = "fieldName-GammaShorting" (matches params_txt left-of-=)
// //     void readParams(StrategyBase& sb) override {
// //         GS::readParams(sb, _p);   // one line — auto-reads all 17 fields + account

// //         if (_p.symbolIdCE == 0 || _p.symbolIdPE == 0)
// //             sb.failInit("GammaShort: CE/PE symbol not set");
// //         if (_p.qty <= 0 || _p.lotSize <= 0)
// //             sb.failInit("GammaShort: qty or lotSize is zero");

// //         sb.log("[GS] params loaded"
// //                " CE="  + StrategyBase::str(_p.symbolIdCE) +
// //                " PE="  + StrategyBase::str(_p.symbolIdPE) +
// //                " qty=" + StrategyBase::str(_p.qty)        +
// //                " lot=" + StrategyBase::str(_p.lotSize));
// //     }

// //     // ── onSetup: subscribe symbols + build all order pools ───────────────────
// //     // Called once on first timer tick by StrategyBase.
// //     void onSetup(StrategyContext& ctx) override {
// //         ctx.log("[GS] onSetup: subscribing symbols, building order pools...");
// //         // std::string expiry = ctx.epochToYYYYMMDD(_p.expiryEpoch);
// //         // std::string expiry = ctx.expOf(_p.symbolIdCE);
// //         std::string expiry = "20260630";
// //         ctx.log("[GS] expiry=" + expiry);

// //         // 1. Subscribe NIFTY futures for live spot price
// //         _futSym = ctx.subscribeInstrument(_p.symbolIdFut);
// //         ctx.log("[GS] futures symId=" + StrategyBase::str(_futSym));

// //         // 2. ATM from anchor CE symbol (rough initial ATM)
// //         double anchorK = ctx.strikeOf(_p.symbolIdCE);
// //         ctx.log("[GS] anchor strike from CE symbol=" + StrategyBase::str(anchorK));
// //         // 3. Subscribe ± strikesRange strikes and build 4 pools per strike
// //         int n = 0;
// //         ctx.subscribeOptionRange("NIFTY", expiry,
// //             anchorK, (int)_p.strikesRange, (int)_p.strikeStep,
// //             [this, &ctx, &n](double K, SIGNED_LONG ce, SIGNED_LONG pe) {
// //                 _strikeMap[K] = { ce, pe };

// //                 // 4 pools per strike — key = poolKey(strategyId, sym, side)
// //                 // No collision possible with other strategies or other strikes
// //                 ctx.buildOrderPool(GAMMA_SHORT_ID, ce, false, _p.account);  // SELL CE
// //                 ctx.buildOrderPool(GAMMA_SHORT_ID, ce, true,  _p.account);  // BUY  CE
// //                 ctx.buildOrderPool(GAMMA_SHORT_ID, pe, false, _p.account);  // SELL PE
// //                 ctx.buildOrderPool(GAMMA_SHORT_ID, pe, true,  _p.account);  // BUY  PE
// //                 ++n;
// //             });
// //         for(auto it1: _strikeMap) {
// //             ctx.log("[GS] strikeMap: K=" + StrategyBase::str(it1.first) +
// //                     " CE=" + StrategyBase::str(it1.second.ceId) +
// //                     " PE=" + StrategyBase::str(it1.second.peId));
// //         }
// //         ctx.log("[GS] ready: " + StrategyBase::str(n) + " strikes subscribed, pools built");
// //     }

// //     // ── onTick: entry signal ──────────────────────────────────────────────────
// //     std::vector<OrderReq> onTick(SIGNED_LONG sym, StrategyContext& ctx) override {

// //         // Gate 1: entry time (fires once per day)
// //         // if (!ctx.pastTime((int)_p.entryHour, (int)_p.entryMin)) return {};

// //         // Gate 2: already in position
// //         // if (ctx.netQty(GAMMA_SHORT_ID, _p.symbolIdCE) != 0) return {};
// //         SIGNED_LONG checkSym = (_activeCE > 0) ? _activeCE : _p.symbolIdCE;
// //         if (ctx.netQty(GAMMA_SHORT_ID, checkSym) != 0) return {};

// //         // Gate 3: live spot must be available
// //         double spot = ctx.spotFromFutures(_futSym);
// //         if (spot <= 0) return {};

// //         // Find target strike
// //         double atm    = std::round(spot / _p.strikeStep) * _p.strikeStep;
// //         double target = atm + _p.strikesFromAtm * _p.strikeStep;
// //         target *= 100.0;
// //         target = 2375000.0;

// //         auto it = _strikeMap.find(target);
// //         if (it == _strikeMap.end() || !it->second.valid()) {
// //             ctx.log("[GS] no strike for target=" + StrategyBase::str(target));
// //             return {};
// //         }

// //         SIGNED_LONG ce = it->second.ceId;
// //         SIGNED_LONG pe = it->second.peId;

// //         if (ctx.getBid(ce) <= 0 || ctx.getBid(pe) <= 0) return {};

// //         // Cache for hedge / exit blocks
// //         _activeCE = ce;
// //         _activePE = pe;
// //         _activeK  = target / 100.0;

// //         ctx.log("[GS] ENTRY target=" + StrategyBase::str(target) +
// //                 " CE=" + StrategyBase::str(ce) +
// //                 " PE=" + StrategyBase::str(pe) +
// //                 " spot=" + StrategyBase::str(spot));

// //         // SELL 1 lot CE + SELL 1 lot PE
// //         // limitPx=0        → OrderEngine auto-uses best bid
// //         // waitForFill=true → skip if same symbol has a pending order
// //         return {
// //             { GAMMA_SHORT_ID, ce, -1, 0, 0, true, "entry_ce", PRIORITY_SIGNAL },
// //             { GAMMA_SHORT_ID, pe, -1, 0, 0, true, "entry_pe", PRIORITY_SIGNAL },
// //         };
// //     }

// //     // ── Accessors used by hedge + exit blocks ─────────────────────────────────
// //     SIGNED_LONG       activeCE()  const { return _activeCE; }
// //     SIGNED_LONG       activePE()  const { return _activePE; }
// //     double            activeK()   const { return _activeK;  }
// //     SIGNED_LONG       futSym()    const { return _futSym;   }
// //     SIGNED_LONG       lotSize()   const { return _p.lotSize; }
// //     const GS::Params& params()    const { return _p; }

// // private:
// //     GS::Params  _p;
// //     SIGNED_LONG _futSym   = 0;
// //     SIGNED_LONG _activeCE = 0;
// //     SIGNED_LONG _activePE = 0;
// //     double      _activeK  = 0.0;
// //     std::map<double, StrikePair> _strikeMap;
// // };


// #pragma once
// /**
//  * signal/GammaShorting.h — Short straddle entry signal
//  *
//  * Emits Signal{ENTER_STRADDLE} when:
//  *   - pastTime(entryHour, entryMin)
//  *   - no existing position (flat gate)
//  *   - live spot is available
//  *
//  * Does NOT decide qty, strike selection, or order direction.
//  * That is the decision block's responsibility.
//  */
// #include "../includes/StrategyBase.h"
// #include "../includes/IBlock.h"
// #include "../strategies/GammaShorting/frontend_params.h"
// #include "../strategies/GammaShorting/id.h"
// #include <map>
// #include <cmath>

// class GammaShortSignal : public ISignalBlock {
// public:
//     GammaShortSignal() = default;

//     int strategyId() const override { return GAMMA_SHORT_ID; }

//     void readParams(StrategyBase& sb) override {
//         GS::readParams(sb, _p);

//         if (_p.symbolIdCE == 0 || _p.symbolIdPE == 0)
//             sb.failInit("GammaShort: CE/PE symbol not set");
//         if (_p.qty <= 0 || _p.lotSize <= 0)
//             sb.failInit("GammaShort: qty/lotSize invalid");

//         sb.log("[GS] params: CE=" + StrategyBase::str(_p.symbolIdCE)
//                + " qty=" + StrategyBase::str(_p.qty));
//     }

//     void onSetup(StrategyContext& ctx) override {
//         std::string expiry = ctx.expOf(_p.symbolIdCE);
//         expiry = "20260630";
//         ctx.log("[GC] expiry: "+expiry);

//         _futSym = ctx.subscribeInstrument(ctx.futuresStr("NIFTY", expiry));
//         ctx.log("[GS] futures symId=" + StrategyBase::str(_futSym));

//         double anchorK = ctx.strikeOf(_p.symbolIdCE);  // rupees
//         _anchorK = anchorK;
//         ctx.log("[GC] anchor: "+std::to_string(anchorK));

//         ctx.subscribeOptionRange("NIFTY", _p.symbolIdCE,
//             anchorK, (int)_p.strikesRange, (int)_p.strikeStep,
//             [this, &ctx](double K, SIGNED_LONG ce, SIGNED_LONG pe) {
//                 _strikeMap[K] = {ce, pe};
//                 ctx.buildOrderPool(GAMMA_SHORT_ID, ce, false);
//                 ctx.buildOrderPool(GAMMA_SHORT_ID, ce, true);
//                 ctx.buildOrderPool(GAMMA_SHORT_ID, pe, false);
//                 ctx.buildOrderPool(GAMMA_SHORT_ID, pe, true);
//             });

//         for(auto it1: _strikeMap) ctx.log("{strike map GS} : "+ std::to_string(it1.first));
//         ctx.log("[GS] ready: " + StrategyBase::str((int)_strikeMap.size())
//                 + " strikes");
//     }

//     // ── Emit signal, not order ────────────────────────────────────────────────
//     std::vector<Signal> onTick(SIGNED_LONG sym, StrategyContext& ctx) override {

//         // if (!ctx.pastTime((int)_p.entryHour, (int)_p.entryMin)) return {};

//         // Flat gate — check active CE if known, else anchor
//         SIGNED_LONG checkSym = _activeCE > 0 ? _activeCE : _p.symbolIdCE;
//         if (ctx.netQty(GAMMA_SHORT_ID, checkSym) != 0) return {};

//         double spot = ctx.spotFromFutures(_futSym);
//         if (spot <= 0) return {};

//         double atm    = std::round(spot / _p.strikeStep) * _p.strikeStep;
//         double target = atm + _p.strikesFromAtm * _p.strikeStep;
//         target = 2410000.0;

//         auto it = _strikeMap.find(target);
//         if (it == _strikeMap.end() || !it->second.valid()) {
//             ctx.log("[GS] no strike for target=" + StrategyBase::str(target));
//             return {};
//         }

//         target/=100;

//         // Cache active CE/PE for decision + hedge blocks
//         _activeCE = it->second.ceId;
//         _activePE = it->second.peId;
//         _activeK  = target;

//         char reason[128];
//         snprintf(reason, sizeof(reason),
//                  "spot=%.2f atm=%.0f target=%.0f CE=%lld PE=%lld",
//                  spot, atm, target,
//                  (long long)_activeCE, (long long)_activePE);

//         ctx.log("[GS] SIGNAL ENTER_STRADDLE " + std::string(reason));

//         return { Signal::entry(GAMMA_SHORT_ID, SignalType::ENTER_STRADDLE,
//                                spot, reason) };
//     }

//     // ── Accessors for decision + hedge + exit blocks ──────────────────────────
//     SIGNED_LONG       activeCE()  const { return _activeCE; }
//     SIGNED_LONG       activePE()  const { return _activePE; }
//     double            activeK()   const { return _activeK;  }
//     SIGNED_LONG       futSym()    const { return _futSym;   }
//     SIGNED_LONG       lotSize()   const { return _p.lotSize; }
//     const GS::Params& params()    const { return _p; }

//     const std::map<double, StrikePair>& strikeMap() const { return _strikeMap; }

// private:
//     GS::Params   _p;
//     SIGNED_LONG  _futSym   = 0;
//     SIGNED_LONG  _activeCE = 0;
//     SIGNED_LONG  _activePE = 0;
//     double       _activeK  = 0.0;
//     double       _anchorK  = 0.0;
//     std::map<double, StrikePair> _strikeMap;
// };


#pragma once
/**
 * signal/GammaShorting.h
 *
 * ENTER_STRADDLE — STATIC + EXCLUSIVE
 *   Emitted when: pastTime(entryHour, entryMin) AND flat AND spot available
 *   Frozen orders: SELL CE qty, SELL PE qty (price at execution time)
 *   Validator: still flat + no pending when dequeued
 */
#include "../includes/StrategyBase.h"
#include "../includes/IBlock.h"
#include "../strategies/GammaShorting/frontend_params.h"
#include "../strategies/GammaShorting/id.h"
#include <cmath>
#include <map>

class GammaShortSignal : public ISignalBlock {
public:
    GammaShortSignal() = default;
    int strategyId() const override { return GAMMA_SHORT_ID; }

    // ── readParams ────────────────────────────────────────────────────────────
    void readParams(StrategyBase& sb) override {
        GS::readParams(sb, _p);
        if (!_p.symbolIdCE || !_p.symbolIdPE)
            sb.failInit("GS: CE/PE symId not set");
        if (_p.qty <= 0 || _p.lotSize <= 0)
            sb.failInit("GS: qty/lotSize invalid");
    }

    // ── onSetup ───────────────────────────────────────────────────────────────
    void onSetup(StrategyContext& ctx) override {
        std::string exp = ctx.expOf(_p.symbolIdCE);
        _futSym = ctx.subscribeInstrument(ctx.futuresStr("NIFTY", "20260630"));

        double anchorK = ctx.strikeOf(_p.symbolIdCE);
        ctx.log("[GS]: "+std::to_string(anchorK));

        ctx.subscribeOptionRange("NIFTY", _p.symbolIdCE,
            anchorK, (int)_p.strikesRange, (int)(_p.strikeStep),
            [this, &ctx](double K, SIGNED_LONG ce, SIGNED_LONG pe) {
                _chain[K] = {ce, pe};
                ctx.buildOrderPool(GAMMA_SHORT_ID, ce, false);
                ctx.buildOrderPool(GAMMA_SHORT_ID, ce, true);
                ctx.buildOrderPool(GAMMA_SHORT_ID, pe, false);
                ctx.buildOrderPool(GAMMA_SHORT_ID, pe, true);
            });
        
        for(auto it1: _chain) {
            ctx.log("gs: chain: "+std::to_string(it1.first));
        }
        // ctx.log("[GS] setup: fut=" + StrategyBase::str(_futSym)
        //         + " strikes=" + StrategyBase::str((int)_chain.size()));
        ctx.log("{GS} strikes: "+StrategyBase::str((int)_chain.size()));
    }

    // ── onTick ────────────────────────────────────────────────────────────────
    std::vector<std::pair<Signal,SignalMeta>>
    onTick(SIGNED_LONG /*sym*/, StrategyContext& ctx) override {
        ctx.log("gs1");
        
        // if (!ctx.pastTime((int)_p.entryHour, (int)_p.entryMin)) return {};
        switch(_p.ordermode) {
            // case 0: if (!ctx.pastTime((int)_p.entryHour, (int)_p.entryMin)) return {};
        }



        ctx.log("gs2");
        
        // Flat gate: check net position AND pending orders
        SIGNED_LONG chk = _activeCE > 0 ? _activeCE : _p.symbolIdCE;
        ctx.log("gssig: chk= "+std::to_string(chk));
        if (ctx.netQty(GAMMA_SHORT_ID, chk) != 0)     return {};
        if (ctx.hasPending(GAMMA_SHORT_ID, chk))        return {};
        
        double spot = ctx.spotFromFutures(_futSym);
        // double anchorK = ctx.strikeOf(_p.symbolIdCE);
        // double T0 = ctx.dteYearsOf(_p.symbolIdCE);
        // ctx.log("gs00 anchorK= "+std::to_string(anchorK));
        // double spot = ctx.spotFromParity(_p.symbolIdCE, _p.symbolIdPE, anchorK, _p.rate(), T0);
        ctx.log("gs3 spot= "+std::to_string(spot));
        if (spot <= 0) return {};
        
        // Find target strike
        double atm    = std::round(spot / (double)(_p.strikeStep)) * (double)(_p.strikeStep);
        double target = atm + _p.strikesFromAtm * (double)(_p.strikeStep);
        // target = 24150.0;
        ctx.log("gs4 atm= "+std::to_string(atm)+" target= "+std::to_string(target));
        
        auto it = _chain.find(target);
        if (it == _chain.end() || !it->second.valid()) {
            ctx.log("[GS] no chain entry for K=" + StrategyBase::str(target));
            return {};
        }
        
        _activeCE = it->second.ceId;
        _activePE = it->second.peId;
        _activeK  = target;
        
        Signal sig;
        sig.type       = SignalType::ENTER_STRADDLE;
        sig.strategyId = GAMMA_SHORT_ID;
        sig.priority   = SIG_PRIORITY_ENTRY;
        sig.tsMs       = ctx.nowMs();
        sig.spot       = spot;
        
        char buf[80];
        snprintf(buf, sizeof(buf), "spot=%.2f K=%.0f CE=%lld PE=%lld",
        spot, target, (long long)_activeCE, (long long)_activePE);
        sig.reason = buf;
    
        // EXCLUSIVE: still flat + no pending when dequeued
        SIGNED_LONG ceSnap = _activeCE;
        auto meta = staticExclusive(
            [ceSnap](StrategyContext& ctx) {
                return ctx.netQty(GAMMA_SHORT_ID, ceSnap) == 0 &&
                       !ctx.hasPending(GAMMA_SHORT_ID, ceSnap);
            });

        ctx.log("[GS] ENTER_STRADDLE queued " + std::string(buf));
        return {{sig, meta}};
    }

    // ── Accessors (used by hedge, decision, exit blocks) ──────────────────────
    SIGNED_LONG       activeCE()  const { return _activeCE; }
    SIGNED_LONG       activePE()  const { return _activePE; }
    double            activeK()   const { return _activeK;  }
    SIGNED_LONG       futSym()    const { return _futSym;   }
    SIGNED_LONG       lotSize()   const { return _p.lotSize; }
    const GS::Params& params()    const { return _p; }
    const std::map<double,StrikePair>& chain() const { return _chain; }

private:
    GS::Params  _p;
    SIGNED_LONG _futSym   = 0;
    SIGNED_LONG _activeCE = 0;
    SIGNED_LONG _activePE = 0;
    double      _activeK  = 0.0;
    std::map<double, StrikePair> _chain;
};