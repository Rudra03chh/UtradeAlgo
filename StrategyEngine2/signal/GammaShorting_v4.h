#pragma once
/**
 * signal/GammaShorting_v4.h
 *
 * ZONE-BASED ENTRY — identical threshold logic to V1 (25%/75% of strike gap):
 *   K_low <= spot < K_high  (adjacent chain strikes bracketing spot)
 *   gap = K_high - K_low
 *
 *   spot <  K_low + 0.25*gap  → ZONE_LOW  : SELL CE+PE @ K_low
 *   spot in [0.25, 0.75]*gap  → ZONE_MID  : SELL PE@K_low + CE@K_high
 *   spot >  K_low + 0.75*gap  → ZONE_HIGH : SELL CE+PE @ K_high
 *
 * Differs from V1 in:
 *   1. Spot via futures (not parity).
 *   2. sig.spot carried on the signal so decision can compute notional/fwd qty.
 *   3. clearActiveStrike() — called by the decision block when the hedge's
 *      REPOSITION signal has fully closed the old position and is about to
 *      rebuild at the new ATM; forces the next setActive() to take effect.
 *      The decision block owns the whole close+rebuild sequence for
 *      REPOSITION, so this signal block's own entry gate never re-fires
 *      independently mid-reposition (see decision/GammaShorting_v4.h).
 *
 * ENTER_STRADDLE signal:
 *   sig.value = zone (0=LOW, 1=MID, 2=HIGH)
 *   sig.K     = K_low
 *   sig.spot  = spot at fire time  ← used by decision for notional/fwd sizing
 */
#include "../includes/StrategyBase.h"
#include "../includes/IBlock.h"
#include "../includes/ExpiryUtil.h"
#include "../strategies/GammaShorting_v4/frontend_params.h"
#include "../strategies/GammaShorting_v4/id.h"
#include <cmath>
#include <map>
#include <vector>
#include <algorithm>
#include <limits>

class GammaShortV4Signal : public ISignalBlock {
public:
    GammaShortV4Signal() = default;
    int strategyId() const override { return GAMMA_SHORT_V4_ID; }

    void readParams(StrategyBase& sb) override {
        GS4::readParams(sb, _p);
        if (!_p.symbolIdCE || !_p.symbolIdPE)
            sb.failInit("GS4: symbolIdCE/symbolIdPE not set");
        if (!_p.strikeStep || !_p.strikesRange)
            sb.failInit("GS4: strikeStep/strikesRange invalid");
        sb.log("[GS4] zone entry at " + StrategyBase::str(_p.entryHour)
                + ":" + StrategyBase::str(_p.entryMin)
                + " strikeStep=" + StrategyBase::str(_p.strikeStep));
    }

    void onSetup(StrategyContext& ctx) override {
        std::string exp = ctx.expOf(_p.symbolIdCE);
        ctx.log("[GS4] exp: " + exp);
        // Underlying name read directly off the user-entered option's own
        // static data — no separate frontend field to keep in sync/mistype.
        std::string underlying = ctx.instrumentNameOf(_p.symbolIdCE);
        _futSym = ctx.subscribeInstrument(ctx.futuresStr(underlying, ExpiryUtil::currentMonthlyExpiryYYYYMMDD()));
        ctx.log("[GS4] futSym=" + StrategyBase::str(_futSym) + " exp=" + exp);
        // anchorK = future price rounded to the nearest strike (centers the
        // chain on the true ATM); fall back to the option strike if the future
        // has no LTP yet at setup time.
        double step    = (double)_p.strikeStep;
        double fut     = ctx.spotFromFutures(_futSym);
        double anchorK = (fut > 0) ? std::round(fut / step) * step
                                   : ctx.strikeOf(_p.symbolIdCE);
        ctx.log("[GS4] anchorK=" + StrategyBase::str(anchorK)
                 + " (fut=" + StrategyBase::str(fut) + ")");

        ctx.subscribeOptionRange(underlying, _p.symbolIdCE,
            anchorK, (int)_p.strikesRange, (int)(step),
            [this, &ctx](double K, SIGNED_LONG ce, SIGNED_LONG pe) {
                _chain[K] = {ce, pe};
                ctx.buildOrderPool(GAMMA_SHORT_V4_ID, ce, false);
                ctx.buildOrderPool(GAMMA_SHORT_V4_ID, ce, true);
                ctx.buildOrderPool(GAMMA_SHORT_V4_ID, pe, false);
                ctx.buildOrderPool(GAMMA_SHORT_V4_ID, pe, true);
            });
        ctx.log("[GS4] setup: anchorK=" + StrategyBase::str(anchorK)
                 + " strikes=" + StrategyBase::str((int)_chain.size()));

        // Recovery: find held strikes and reconstruct active state
        std::vector<std::pair<double, StrikePair>> held;
        for (auto& [K, leg] : _chain) {
            bool ceHeld = leg.ceId && ctx.netQty(GAMMA_SHORT_V4_ID, leg.ceId) != 0;
            bool peHeld = leg.peId && ctx.netQty(GAMMA_SHORT_V4_ID, leg.peId) != 0;
            if (ceHeld || peHeld) held.push_back({K, leg});
        }
        std::sort(held.begin(), held.end(),
                  [](auto& a, auto& b) { return a.first < b.first; });

        if (held.size() == 1) {
            double K = held[0].first;
            _activeZone = GS4::Params::ZONE_LOW;
            _activeKLow = _activeKHigh = K;
            _activeCELow = _activeCEHigh = held[0].second.ceId;
            _activePELow = _activePEHigh = held[0].second.peId;
            _hasEntered = true;
            ctx.log("[GS4] RECOVERED straddle K=" + StrategyBase::str(K));
        } else if (held.size() == 2) {
            _activeZone = GS4::Params::ZONE_MID;
            _activeKLow  = held[0].first; _activeKHigh  = held[1].first;
            _activeCELow  = held[0].second.ceId; _activePELow  = held[0].second.peId;
            _activeCEHigh = held[1].second.ceId; _activePEHigh = held[1].second.peId;
            _hasEntered = true;
            ctx.log("[GS4] RECOVERED strangle KLow=" + StrategyBase::str(_activeKLow)
                     + " KHigh=" + StrategyBase::str(_activeKHigh));
        }
    }

    std::vector<std::pair<Signal, SignalMeta>>
    onTick(SIGNED_LONG /*sym*/, StrategyContext& ctx) override {
        if (_hasEntered && !_allowReentry) return {};

        // First entry requires time check; reentry fires immediately when flat
        if (!_allowReentry && !ctx.timeReached((int)_p.entryHour, (int)_p.entryMin))
            return {};

        // Flat gate: check on anchor (or active CE if set)
        SIGNED_LONG chk = _activeCELow > 0 ? _activeCELow : _p.symbolIdCE;
        if (ctx.netQty(GAMMA_SHORT_V4_ID, chk) != 0) return {};
        if (ctx.hasPending(GAMMA_SHORT_V4_ID, chk))   return {};

        // Spot: future price → nearest strike (ATM) → put-call parity there.
        double spot = atmParitySpot(ctx);
        if (spot <= 0) spot = ctx.spotFromFutures(_futSym);   // fallback
        if (spot <= 0) return {};

        double KLow = 0, KHigh = 0;
        if (!_bracketStrikes(spot, KLow, KHigh)) {
            ctx.log("[GS4] no bracketing strikes for spot=" + StrategyBase::str(spot));
            return {};
        }

        auto itLow  = _chain.find(KLow);
        auto itHigh = _chain.find(KHigh);
        if (itLow == _chain.end() || !itLow->second.valid()) return {};
        if (itHigh == _chain.end() || !itHigh->second.valid()) return {};

        double gap = KHigh - KLow;
        double q1  = KLow + 0.25 * gap;
        double q3  = KLow + 0.75 * gap;

        int zone;
        if      (spot < q1) zone = GS4::Params::ZONE_LOW;
        else if (spot > q3) zone = GS4::Params::ZONE_HIGH;
        else                 zone = GS4::Params::ZONE_MID;

        const char* zoneName = zone == GS4::Params::ZONE_LOW  ? "LOW"  :
                               zone == GS4::Params::ZONE_HIGH ? "HIGH" : "MID";
        char buf[160];
        snprintf(buf, sizeof(buf),
                 "spot=%.2f KLow=%.0f KHigh=%.0f zone=%s%s",
                 spot, KLow, KHigh, zoneName,
                 _allowReentry ? " [REENTRY]" : "");

        Signal sig;
        sig.type       = SignalType::ENTER_STRADDLE;
        sig.strategyId = GAMMA_SHORT_V4_ID;
        sig.priority   = SIG_PRIORITY_ENTRY;
        sig.tsMs       = ctx.nowMs();
        sig.value      = (double)zone;
        sig.K          = KLow;
        sig.spot       = spot;
        sig.reason     = buf;

        auto meta = dynamicMeta((int)_p.batchLots);

        ctx.log("[GS4] ENTER_STRADDLE queued " + std::string(buf));
        ctx.snapshotOrder(GAMMA_SHORT_V4_ID, spot, 0.0, 0.0, 0.0, 0.0, "ENTER_STRADDLE");
        _hasEntered    = true;
        _allowReentry  = false;
        return {{sig, meta}};
    }

    // ── Accessors ─────────────────────────────────────────────────────────────
    int               activeZone()   const { return _activeZone;   }
    double            activeKLow()   const { return _activeKLow;   }
    double            activeKHigh()  const { return _activeKHigh;  }
    SIGNED_LONG       activeCELow()  const { return _activeCELow;  }
    SIGNED_LONG       activePELow()  const { return _activePELow;  }
    SIGNED_LONG       activeCEHigh() const { return _activeCEHigh; }
    SIGNED_LONG       activePEHigh() const { return _activePEHigh; }
    const GS4::Params& params()      const { return _p; }

    // Spot via the ATM strike located from the FUTURE price:
    //   future LTP → nearest subscribed strike (ATM) → (C - P) + K * e^(-rT).
    // Future only locates ATM; spot is read off the option mids. T in YEARS.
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
    const std::map<double, StrikePair>& chain() const { return _chain; }

    void setActive(int zone, double KLow, double KHigh,
                   SIGNED_LONG ceLow, SIGNED_LONG peLow,
                   SIGNED_LONG ceHigh, SIGNED_LONG peHigh) {
        _activeZone = zone; _activeKLow = KLow; _activeKHigh = KHigh;
        _activeCELow = ceLow; _activePELow = peLow;
        _activeCEHigh = ceHigh; _activePEHigh = peHigh;
    }

    // Called by the decision block at the reposition phase-1→phase-2
    // transition (all legs closed, about to rebuild at the new ATM). Only
    // clears the cached active-strike pointers so the next setActive() call
    // takes effect — deliberately does NOT touch _hasEntered/_allowReentry:
    // the whole close+rebuild sequence is driven by decision's REPOSITION
    // handling, so this signal block's own entry gate must stay closed the
    // entire time (no competing ENTER_STRADDLE fire mid-reposition).
    void clearActiveStrike() {
        _activeCELow = _activePELow = _activeCEHigh = _activePEHigh = 0;
        _activeKLow  = _activeKHigh = 0.0;
    }

private:
    GS4::Params  _p;
    GS4::Params  _stagedP;   // synchronous snapshot from onCMDModifyStrategy

    // Frontend MODIFY (see IBlock.h / StrategyBase::onCMDModifyStrategy):
    // stage synchronously from whatever _up currently points to (the
    // caller temporarily swaps it to the incoming modify-params object),
    // apply is just a cheap struct-copy on the next timer tick.
    void stageModifiedParams(StrategyBase& sb) override { GS4::readParams(sb, _stagedP); }
    void applyStagedParams() override { _p = _stagedP; }
    std::map<double, StrikePair> _chain;
    bool        _hasEntered    = false;
    bool        _allowReentry  = false;
    SIGNED_LONG _futSym        = 0;
    int         _activeZone    = GS4::Params::ZONE_LOW;
    double      _activeKLow    = 0.0;
    double      _activeKHigh   = 0.0;
    SIGNED_LONG _activeCELow   = 0;
    SIGNED_LONG _activePELow   = 0;
    SIGNED_LONG _activeCEHigh  = 0;
    SIGNED_LONG _activePEHigh  = 0;

    bool _bracketStrikes(double spot, double& KLow, double& KHigh) const {
        if (_chain.size() < 2) return false;
        double prevK = -1;
        for (auto& [K, leg] : _chain) {
            if (K > spot) {
                if (prevK < 0) { KLow = KHigh = K; return true; }
                KLow = prevK; KHigh = K;
                return true;
            }
            prevK = K;
        }
        auto it = _chain.rbegin();
        KHigh = it->first; ++it;
        if (it == _chain.rend()) return false;
        KLow = it->first;
        return true;
    }
};
