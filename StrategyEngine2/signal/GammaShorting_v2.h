#pragma once
/**
 * signal/GammaShorting_v2.h
 *
 * TIME-BASED ENTRY — fires at entryHour:entryMin (default 09:17).
 *
 * At fire time:
 *   1. Compute spot via futures (same as V1).
 *   2. Find ATM strike A = chain strike nearest to spot.
 *   3. Compute straddle price S = CE@A + PE@A.
 *   4. Emit ENTER_STRADDLE with sig.K=A, sig.value=S, sig.spot=spot.
 *
 * Decision block translates this to a STRANGLE:
 *   CE strike = ceil((A + 2*S) / strikeStep) * strikeStep
 *   PE strike = floor((A - 2*S) / strikeStep) * strikeStep
 * and computes delta-weighted quantities from notional.
 *
 * After decision freezes the entry, it calls setActive() so that
 * the hedge and exit blocks immediately see the live leg IDs.
 */
#include "../includes/StrategyBase.h"
#include "../includes/IBlock.h"
#include "../includes/ExpiryUtil.h"
#include "../includes/PositionLogger.h"     // straddle/hedge CSVs (crash recovery)
#include "../strategies/GammaShorting_v2/frontend_params.h"
#include "../strategies/GammaShorting_v2/id.h"
#include <cmath>
#include <map>
#include <vector>
#include <algorithm>
#include <limits>

class GammaShortV2Signal : public ISignalBlock {
public:
    GammaShortV2Signal() = default;
    int strategyId() const override { return GAMMA_SHORT_V2_ID; }

    void readParams(StrategyBase& sb) override {
        GS2::readParams(sb, _p);
        if (!_p.symbolIdCE || !_p.symbolIdPE)
            sb.failInit("GS2: symbolIdCE/symbolIdPE not set");
        if (!_p.strikeStep || !_p.strikesRange)
            sb.failInit("GS2: strikeStep/strikesRange invalid");
        sb.log("[GS2] strangle entry at " + StrategyBase::str(_p.entryHour)
                + ":" + StrategyBase::str(_p.entryMin)
                + " strikeStep=" + StrategyBase::str(_p.strikeStep)
                + " strikesRange=" + StrategyBase::str(_p.strikesRange));
    }

    void onSetup(StrategyContext& ctx) override {
        std::string exp = ctx.expOf(_p.symbolIdCE);
        ctx.log("[GS2] exp: " + exp);
        // Underlying name read directly off the user-entered option's own
        // static data — no separate frontend field to keep in sync/mistype.
        std::string underlying = ctx.instrumentNameOf(_p.symbolIdCE);
        _futSym = ctx.subscribeInstrument(ctx.futuresStr(underlying, ExpiryUtil::currentMonthlyExpiryYYYYMMDD()));
        // anchorK = future price rounded to the nearest strike (centers the
        // chain on the true ATM); fall back to the option strike if the future
        // has no LTP yet at setup time.
        double step    = (double)_p.strikeStep;
        double fut     = ctx.spotFromFutures(_futSym);
        double anchorK = (fut > 0) ? std::round(fut / step) * step
                                   : ctx.strikeOf(_p.symbolIdCE);

        ctx.subscribeOptionRange(underlying, _p.symbolIdCE,
            anchorK, (int)_p.strikesRange, (int)(step),
            [this, &ctx](double K, SIGNED_LONG ce, SIGNED_LONG pe) {
                _chain[K] = {ce, pe};
                ctx.buildOrderPool(GAMMA_SHORT_V2_ID, ce, false);
                ctx.buildOrderPool(GAMMA_SHORT_V2_ID, ce, true);
                ctx.buildOrderPool(GAMMA_SHORT_V2_ID, pe, false);
                ctx.buildOrderPool(GAMMA_SHORT_V2_ID, pe, true);
            });

        // ── Crash/restart recovery ───────────────────────────────────────────
        // PositionManager's OWN crash-recovery file is not reliable (see
        // GammaShortSignal::onSetup in signal/GammaShorting_v1.h for the full
        // rationale) — straddle_position.csv/hedge_position.csv, written on
        // every fill by the exit block, are the ONLY persistence this
        // strategy keeps. Read them back FIRST and inject every row into
        // PositionManager via ctx.injectPosition, so everything downstream
        // (this recovery scan's ctx.netQty() calls, AND exit block's onTick/
        // onTimer `pos` parameter) sees the real position.
        _straddleCsv.init("GS2", "straddle_position.csv");
        _hedgeCsv.init("GS2", "hedge_position.csv");
        if (_straddleCsv.inited()) ctx.log("[GS2] straddle position csv -> " + _straddleCsv.path());
        if (_hedgeCsv.inited())    ctx.log("[GS2] hedge position csv -> "    + _hedgeCsv.path());

        SIGNED_LONG recoveredHedgeCE = 0, recoveredHedgePE = 0;
        {
            std::vector<LegRow> straddleRows, hedgeRows;
            if (_straddleCsv.inited() && LegPositionCsv::load(_straddleCsv.path(), straddleRows)) {
                for (auto& r : straddleRows)
                    ctx.injectPosition(GAMMA_SHORT_V2_ID, r.sym, r.qty, r.avgPx);
                if (!straddleRows.empty())
                    ctx.log("[GS2] RECOVERED " + StrategyBase::str((int)straddleRows.size())
                             + " straddle leg(s) from " + _straddleCsv.path());
            }
            if (_hedgeCsv.inited() && LegPositionCsv::load(_hedgeCsv.path(), hedgeRows)) {
                for (auto& r : hedgeRows) {
                    ctx.injectPosition(GAMMA_SHORT_V2_ID, r.sym, r.qty, r.avgPx);
                    if (r.right == "CE") recoveredHedgeCE = r.sym;
                    else if (r.right == "PE") recoveredHedgePE = r.sym;
                }
                if (!hedgeRows.empty())
                    ctx.log("[GS2] RECOVERED " + StrategyBase::str((int)hedgeRows.size())
                             + " hedge leg(s) from " + _hedgeCsv.path());
            }
        }

        // Find the held straddle strike(s): highest-strike short CE (OTM
        // call) and lowest-strike short PE (OTM put), EXCLUDING any symbol
        // tagged as the hedge leg above — same convention as V1.
        double highCEK = 0;  SIGNED_LONG highCE = 0;
        double lowPEK  = std::numeric_limits<double>::max(); SIGNED_LONG lowPE = 0;
        SIGNED_LONG ceQtyHeld = 0, peQtyHeld = 0;
        bool found = false;
        for (auto& [K, leg] : _chain) {
            if (leg.ceId && leg.ceId != recoveredHedgeCE &&
                ctx.netQty(GAMMA_SHORT_V2_ID, leg.ceId) < 0) {
                if (K > highCEK) {
                    highCEK = K; highCE = leg.ceId;
                    ceQtyHeld = std::abs(ctx.netQty(GAMMA_SHORT_V2_ID, leg.ceId));
                }
                found = true;
            }
            if (leg.peId && leg.peId != recoveredHedgePE &&
                ctx.netQty(GAMMA_SHORT_V2_ID, leg.peId) < 0) {
                if (K < lowPEK) {
                    lowPEK = K; lowPE = leg.peId;
                    peQtyHeld = std::abs(ctx.netQty(GAMMA_SHORT_V2_ID, leg.peId));
                }
                found = true;
            }
        }
        if (found) {
            _activeCE = highCE; _activeCEStrike = highCEK;
            _activePE = lowPE;  _activePEStrike = (lowPE ? lowPEK : 0.0);
            _hasEntered = true;
            ctx.log("[GS2] RECOVERED: ceK=" + StrategyBase::str(_activeCEStrike)
                     + " ce=" + StrategyBase::str(_activeCE)
                     + " peK=" + StrategyBase::str(_activePEStrike)
                     + " pe=" + StrategyBase::str(_activePE));

            // ── Resume an incomplete strangle build ──────────────────────────
            // Target qty is NOT persisted — recomputed fresh here from the
            // CURRENT notional/spot, the same delta-weighted formula
            // decision/GammaShorting_v2.h's onExecute uses for a live entry.
            // A notional change made on the frontend between the stop and
            // this restart is honored immediately.
            double spotNow = atmParitySpot(ctx);
            if (spotNow <= 0) spotNow = _activeCEStrike > 0 ? _activeCEStrike : _activePEStrike;
            if (spotNow > 0) {
                double T = ctx.dteYearsOf(_p.symbolIdCE) * 365.0;
                double r = _p.rate();
                double deltaCE = 0.16, deltaPE = 0.16;
                double ltpCE = ctx.ltp(_activeCE), ltpPE = ctx.ltp(_activePE);
                if (ltpCE > 0 && T > 0) {
                    OptionLeg l = {ltpCE, spotNow, _activeCEStrike, T, r, 1.0, true};
                    auto g = ctx.netGreeks({l});
                    if (std::abs(g.D) > 1e-6) deltaCE = std::abs(g.D);
                }
                if (ltpPE > 0 && T > 0) {
                    OptionLeg l = {ltpPE, spotNow, _activePEStrike, T, r, 1.0, false};
                    auto g = ctx.netGreeks({l});
                    if (std::abs(g.D) > 1e-6) deltaPE = std::abs(g.D);
                }
                SIGNED_LONG xLots = (SIGNED_LONG)((double)_p.notional / spotNow / (double)_p.lotSize);
                SIGNED_LONG targetCE, targetPE;
                if (deltaCE > deltaPE) {
                    targetPE = xLots * _p.lotSize;
                    targetCE = (SIGNED_LONG)(xLots * deltaPE / deltaCE) * _p.lotSize;
                } else {
                    targetCE = xLots * _p.lotSize;
                    targetPE = (SIGNED_LONG)(xLots * deltaCE / deltaPE) * _p.lotSize;
                }
                if ((targetCE > ceQtyHeld || targetPE > peQtyHeld) &&
                    targetCE > 0 && targetPE > 0) {
                    _resuming    = true;
                    _hasEntered  = false;
                    _resumeSpot  = spotNow;
                    ctx.log("[GS2] RESUMING strangle build: targetCE=" + StrategyBase::str(targetCE)
                             + " heldCE=" + StrategyBase::str(ceQtyHeld)
                             + " targetPE=" + StrategyBase::str(targetPE)
                             + " heldPE=" + StrategyBase::str(peQtyHeld));
                }
            }
        }
    }

    std::vector<std::pair<Signal, SignalMeta>>
    onTick(SIGNED_LONG /*sym*/, StrategyContext& ctx) override {
        if (_hasEntered) return {};

        // ── Resume path: restart recovered a PARTIALLY built strangle ───────
        // (see onSetup) — re-emit ENTER_STRADDLE for the RECOVERED strike
        // pair directly, bypassing the normal ATM/spot recomputation below
        // (current spot may have drifted, which would pick DIFFERENT CE/PE
        // strikes than what's already partially built). One-shot: _resuming
        // is cleared right after emitting — decision block's trackTarget=true
        // then drives the remaining qty to completion batch by batch.
        if (_resuming) {
            _resuming    = false;
            _hasEntered  = true;
            _wasResumed  = true;   // decision's onExecute: trade _activeCE/PE
                                    // directly, skip re-deriving ceK/peK
            Signal sig;
            sig.type       = SignalType::ENTER_STRADDLE;
            sig.strategyId = GAMMA_SHORT_V2_ID;
            sig.priority   = SIG_PRIORITY_ENTRY;
            sig.tsMs       = ctx.nowMs();
            sig.K          = _activeCEStrike;   // informational only on resume
            sig.value      = 0.0;
            sig.spot       = _resumeSpot;
            sig.reason     = "resume incomplete strangle build after restart";
            ctx.log("[GS2] RESUME ENTER_STRANGLE ceK=" + StrategyBase::str(_activeCEStrike)
                     + " peK=" + StrategyBase::str(_activePEStrike));
            ctx.snapshotOrder(GAMMA_SHORT_V2_ID, _resumeSpot, 0.0, 0.0, 0.0, 0.0,
                              "ENTER_STRADDLE_RESUME");
            return {{sig, dynamicMeta((int)_p.batchLots)}};
        }

        SIGNED_LONG chk = _activeCE > 0 ? _activeCE : _p.symbolIdCE;
        if (ctx.netQty(GAMMA_SHORT_V2_ID, chk) != 0) return {};
        if (ctx.hasPending(GAMMA_SHORT_V2_ID, chk))   return {};

        // Spot: future price → nearest strike (ATM) → put-call parity there.
        double spot = atmParitySpot(ctx);
        if (spot <= 0) spot = ctx.spotFromFutures(_futSym);   // fallback
        if (spot <= 0) return {};

        // ATM = nearest chain strike to spot
        double A = _nearestStrike(spot);
        auto itATM = _chain.find(A);
        if (itATM == _chain.end() || !itATM->second.valid()) return {};

        double ltpCE = ctx.ltp(itATM->second.ceId);
        double ltpPE = ctx.ltp(itATM->second.peId);
        if (ltpCE <= 0 || ltpPE <= 0) return {};
        double S = ltpCE + ltpPE;

        char buf[128];
        snprintf(buf, sizeof(buf), "spot=%.2f ATM=%.0f S=%.2f", spot, A, S);

        Signal sig;
        sig.type       = SignalType::ENTER_STRADDLE;
        sig.strategyId = GAMMA_SHORT_V2_ID;
        sig.priority   = SIG_PRIORITY_ENTRY;
        sig.tsMs       = ctx.nowMs();
        sig.K          = A;
        sig.value      = S;
        sig.spot       = spot;
        sig.reason     = buf;

        auto meta = dynamicMeta((int)_p.batchLots);

        ctx.log("[GS2] ENTER_STRANGLE queued " + std::string(buf));
        ctx.snapshotOrder(GAMMA_SHORT_V2_ID, spot, 0.0, 0.0, 0.0, 0.0, "ENTER_STRANGLE");
        _hasEntered = true;
        return {{sig, meta}};
    }

    // Accessors used by hedge, decision, exit blocks
    SIGNED_LONG activeCE()       const { return _activeCE; }
    SIGNED_LONG activePE()       const { return _activePE; }
    double activeCEStrike()      const { return _activeCEStrike; }
    double activePEStrike()      const { return _activePEStrike; }
    const GS2::Params& params()  const { return _p; }
    const std::map<double, StrikePair>& chain() const { return _chain; }

    // Spot via the ATM strike located from the FUTURE price:
    //   future LTP → nearest subscribed strike (ATM) → (C - P) + K * e^(-rT).
    // Future only locates ATM; spot is read off the option mids where parity is
    // most accurate. T in YEARS (dteYearsOf) for the e^(-rT) discount.
    double atmParitySpot(StrategyContext& ctx) const {
        double step = (double)_p.strikeStep;
        if (step <= 0) return 0.0;
        double T = ctx.dteYearsOf(_p.symbolIdCE);   // YEARS
        double r = _p.rate();

        double      K  = ctx.strikeOf(_p.symbolIdCE);
        SIGNED_LONG ce = _p.symbolIdCE, pe = _p.symbolIdPE;
        if (!ce || !pe || K <= 0) return 0.0;



        double spot = ctx.spotFromParity(ce, pe, K, r, T);
        if (spot <= 0) return 0.0;

        for (int iter = 0; iter < 2; ++iter) {
            double newK = std::round(spot / step) * step;
            auto it = _chain.find(newK);
            if (it == _chain.end() || !it->second.valid()) break;  // keep last good spot
            K = newK; ce = it->second.ceId; pe = it->second.peId;
            double s = ctx.spotFromParity(ce, pe, K, r, T);
            if (s <= 0) break;  // keep last good spot
            spot = s;
        }
        return spot;
    }

    // Called by decision block immediately after freezing entry orders
    // so hedge/exit see the live legs before their next onTick.
    void setActive(double ceK, SIGNED_LONG ceId, double peK, SIGNED_LONG peId) {
        _activeCEStrike = ceK; _activeCE = ceId;
        _activePEStrike = peK; _activePE = peId;
    }

    // True while onSetup's recovery scan has pinned a recovered strike pair
    // but the strangle build isn't yet complete — decision's onExecute uses
    // this to skip re-deriving ceK/peK from sig.K/sig.value (which would pick
    // strikes from a fresh ATM/S computation, not the ones already partially
    // built) and instead trade the ALREADY-SET _activeCE/_activePE directly.
    bool wasResumed() const { return _wasResumed; }
    void clearResumed()     { _wasResumed = false; }

    // ── Split position CSVs (owned here — see onSetup) ───────────────────────
    // Splits the full `pos` vector (strangle + hedge mixed, as PositionManager
    // returns it) by whether each symbol is the active CE/PE leg or not, and
    // writes each half to its own CSV. Called from exit block's onFill/onTimer.
    void saveLegPositions(const std::vector<Position>& pos, StrategyContext& ctx) {
        if (!_straddleCsv.inited() && !_hedgeCsv.inited()) return;
        std::vector<LegRow> straddleRows, hedgeRows;
        for (auto& p : pos) {
            if (p.netQty == 0) continue;
            bool isStraddle = (p.sym == _activeCE || p.sym == _activePE);
            LegRow r;
            r.sym    = p.sym;
            r.right  = ctx.optionRightOf(p.sym);
            r.strike = ctx.strikeOf(p.sym);
            r.qty    = p.netQty;
            r.avgPx  = p.avgEntryPx;
            (isStraddle ? straddleRows : hedgeRows).push_back(r);
        }
        if (_straddleCsv.inited()) _straddleCsv.save(straddleRows);
        if (_hedgeCsv.inited())    _hedgeCsv.save(hedgeRows);
    }

private:
    GS2::Params  _p;
    GS2::Params  _stagedP;   // synchronous snapshot from onCMDModifyStrategy

    // Frontend MODIFY (see IBlock.h / StrategyBase::onCMDModifyStrategy):
    // stage synchronously from whatever _up currently points to (the
    // caller temporarily swaps it to the incoming modify-params object),
    // apply is just a cheap struct-copy on the next timer tick.
    void stageModifiedParams(StrategyBase& sb) override { GS2::readParams(sb, _stagedP); }
    void applyStagedParams() override { _p = _stagedP; }
    std::map<double, StrikePair> _chain;
    bool        _hasEntered    = false;
    SIGNED_LONG _futSym        = 0;
    SIGNED_LONG _activeCE      = 0;
    SIGNED_LONG _activePE      = 0;
    double      _activeCEStrike = 0.0;
    double      _activePEStrike = 0.0;
    LegPositionCsv _straddleCsv;   // straddle_position.csv — straddle legs only
    LegPositionCsv _hedgeCsv;      // hedge_position.csv — hedge leg(s) only
    bool        _resuming   = false;   // set in onSetup when restart recovers a
                                         // partially-built strangle — see onTick
    double      _resumeSpot = 0.0;
    bool        _wasResumed = false;   // see wasResumed()/clearResumed()

    double _nearestStrike(double spot) const {
        double best = std::numeric_limits<double>::max();
        double nearest = 0;
        for (auto& [K, leg] : _chain) {
            double d = std::abs(K - spot);
            if (d < best) { best = d; nearest = K; }
        }
        return nearest;
    }
};
