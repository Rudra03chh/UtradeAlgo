#pragma once
/**
 * signal/GammaShorting_v5.h
 *
 * Same zone-based entry as V1 (see signal/GammaShorting_v1.h for the full
 * zone-selection writeup) — the only difference from V1 is HOW each entry
 * leg gets filled once the decision block freezes CE/PE for the resolved
 * zone. See decision/GammaShorting_v5.h:
 *
 *   The ASK-role leg(s) open as resting SELL LIMIT orders (DAY validity),
 *   priced off the askBidSpreadPct dial (see GS5::Params::restingPx) instead
 *   of firing IOC. A BID-role leg (asymmetric case) is withheld entirely.
 *   The moment a resting leg gets ANY fill (full or partial), exit's onFill
 *   (_syncLegRace) brings the OTHER leg to parity via a MARKET order for
 *   exactly the matched qty — so the laggard is forced to catch up instead
 *   of racing independently. See decision/ and exit/GammaShorting_v5.h.
 *
 * Hedge (hedge/GammaShorting_v5.h) and exit's exit-side logic (EOD /
 * stop-loss / time-value squareoff) are identical to V1.
 */
#include "../includes/StrategyBase.h"
#include "../includes/IBlock.h"
#include "../includes/ExpiryUtil.h"
#include "../strategies/GammaShorting_v5/frontend_params.h"
#include "../strategies/GammaShorting_v5/id.h"
#include <cmath>
#include <map>
#include <vector>
#include <algorithm>


class GammaShortV5Signal : public ISignalBlock {
public:
    GammaShortV5Signal() = default;
    int strategyId() const override { return GAMMA_SHORT_V5_ID; }

    // ── readParams ────────────────────────────────────────────────────────────
    void readParams(StrategyBase& sb) override {
        GS5::readParams(sb, _p);
        if (!_p.symbolIdCE || !_p.symbolIdPE)
            sb.failInit("GS5: symbolIdCE/symbolIdPE not set");
        if (!_p.strikeStep || !_p.strikesRange)
            sb.failInit("GS5: strikeStep/strikesRange invalid");
        sb.log("[GS5] zone-based entry w/ leg-race fill, strikeStep=" + StrategyBase::str(_p.strikeStep)
                + " strikesRange=" + StrategyBase::str(_p.strikesRange)
                + " askBidSpreadPct=" + StrategyBase::str(_p.askBidSpreadPct));
    }

    // ── onSetup ───────────────────────────────────────────────────────────────
    void onSetup(StrategyContext& ctx) override {
        // No futures subscription — spot is derived via put-call parity
        // at the user-entered anchor strike (_p.symbolIdCE/_p.symbolIdPE).
        std::string exp = ctx.expOf(_p.symbolIdCE);
        ctx.log("gs5 exp: "+exp);
        // Underlying name read directly off the user-entered option's own
        // static data — no separate frontend field to keep in sync/mistype.
        std::string underlying = ctx.instrumentNameOf(_p.symbolIdCE);
        _futSym = ctx.subscribeInstrument(ctx.futuresStr(underlying, ExpiryUtil::currentMonthlyExpiryYYYYMMDD()));
        ctx.log("[GS5] futSym=" + StrategyBase::str(_futSym) + " exp=" + exp);
        double step    = (double)_p.strikeStep;
        double fut     = ctx.spotFromFutures(_futSym);
        double anchorK = (fut > 0) ? std::round(fut / step) * step
                                   : ctx.strikeOf(_p.symbolIdCE);
        ctx.log("[GS5] anchorK=" + StrategyBase::str(anchorK)
                 + " (fut=" + StrategyBase::str(fut) + ")");

        ctx.subscribeOptionRange(underlying, _p.symbolIdCE,
            anchorK, (int)_p.strikesRange, (int)(step),
            [this, &ctx](double K, SIGNED_LONG ce, SIGNED_LONG pe) {
                _chain[K] = {ce, pe};
                // Standard IOC pools — used for hedge orders (same as V1).
                ctx.buildOrderPool(GAMMA_SHORT_V5_ID, ce, false);
                ctx.buildOrderPool(GAMMA_SHORT_V5_ID, ce, true);
                ctx.buildOrderPool(GAMMA_SHORT_V5_ID, pe, false);
                ctx.buildOrderPool(GAMMA_SHORT_V5_ID, pe, true);
                // Resting DAY pools (sell side only — entry legs are always
                // short) — used for the initial passive leg of the race.
                ctx.buildOrderPoolDay(GAMMA_SHORT_V5_ID, ce, false);
                ctx.buildOrderPoolDay(GAMMA_SHORT_V5_ID, pe, false);
                // MARKET+IOC pools (sell side only) — used by sendAggressive
                // for the leg-race catch-up, so it sweeps the book for the
                // full requested qty instead of being pinned to the touch.
                ctx.buildOrderPoolMarket(GAMMA_SHORT_V5_ID, ce, false);
                ctx.buildOrderPoolMarket(GAMMA_SHORT_V5_ID, pe, false);
            });
        for(auto it1: _chain) {
            ctx.log("gs5: chain: "+std::to_string(it1.first));
        }
        ctx.log("[GS5] setup: anchorK=" + StrategyBase::str(anchorK)
                 + " strikes=" + StrategyBase::str((int)_chain.size())
                 + " (spot via parity, no futures)");

        // ── Crash/restart recovery ───────────────────────────────────────────
        std::vector<std::pair<double,StrikePair>> held;
        for (auto& [K, leg] : _chain) {
            bool ceHeld = leg.ceId && ctx.netQty(GAMMA_SHORT_V5_ID, leg.ceId) != 0;
            bool peHeld = leg.peId && ctx.netQty(GAMMA_SHORT_V5_ID, leg.peId) != 0;
            if (ceHeld || peHeld) held.push_back({K, leg});
        }
        std::sort(held.begin(), held.end(),
                  [](auto& a, auto& b){ return a.first < b.first; });

        if (held.size() == 1) {
            double K = held[0].first;
            _activeZone   = GS5::Params::ZONE_LOW;
            _activeKLow   = K; _activeKHigh = K;
            _activeCELow  = held[0].second.ceId; _activePELow  = held[0].second.peId;
            _activeCEHigh = held[0].second.ceId; _activePEHigh = held[0].second.peId;
            ctx.log("[GS5] RECOVERED single-strike straddle from persisted state: "
                     "K=" + StrategyBase::str(K)
                     + " CE=" + StrategyBase::str(_activeCELow)
                     + " PE=" + StrategyBase::str(_activePELow));
        } else if (held.size() == 2) {
            double KLow = held[0].first, KHigh = held[1].first;
            _activeZone   = GS5::Params::ZONE_MID;
            _activeKLow   = KLow; _activeKHigh = KHigh;
            _activeCELow  = held[0].second.ceId; _activePELow  = held[0].second.peId;
            _activeCEHigh = held[1].second.ceId; _activePEHigh = held[1].second.peId;
            ctx.log("[GS5] RECOVERED zone-mid strangle from persisted state: "
                     "KLow=" + StrategyBase::str(KLow) + " PE=" + StrategyBase::str(_activePELow)
                     + " | KHigh=" + StrategyBase::str(KHigh) + " CE=" + StrategyBase::str(_activeCEHigh));
        } else if (!held.empty()) {
            ctx.log("[GS5] WARNING: found " + StrategyBase::str((int)held.size())
                     + " held strikes on restart, expected 0, 1, or 2 — "
                     "position may be partially filled or corrupted, "
                     "manual review recommended");
        }
    }

    // ── onTick ────────────────────────────────────────────────────────────────
    std::vector<std::pair<Signal,SignalMeta>>
    onTick(SIGNED_LONG sym, StrategyContext& ctx) override {
        if (_hasEntered) return {};
        if (!ctx.pastTime((int)_p.entryHour, (int)_p.entryMin)) return {};
        SIGNED_LONG chk = _activeCELow > 0 ? _activeCELow : _p.symbolIdCE;
        if (ctx.netQty(GAMMA_SHORT_V5_ID, chk) != 0)     return {};
        if (ctx.hasPending(GAMMA_SHORT_V5_ID, chk))        return {};

        double spot = atmParitySpot(ctx);
        if (spot <= 0) {
            double anchorK = ctx.strikeOf(_p.symbolIdCE);
            double T0      = ctx.dteYearsOf(_p.symbolIdCE);
            spot = ctx.spotFromParity(_p.symbolIdCE, _p.symbolIdPE, anchorK, _p.rate(), T0);
            if (spot > 0)
                ctx.log("[GS5]: spot via anchor parity (no future/ATM) = " + StrategyBase::str(spot));
        }
        if (spot <= 0) {
            ctx.log("[GS5] spot=0 diagnostics: ceMid=" + StrategyBase::str(ctx.mid(_p.symbolIdCE))
                     + " peMid=" + StrategyBase::str(ctx.mid(_p.symbolIdPE)));
            return {};
        }
        ctx.log("gs5 spot= "+std::to_string(spot));

        double KLow=0, KHigh=0;
        if (!_bracketStrikes(spot, KLow, KHigh)) {
            ctx.log("[GS5] no bracketing strikes found for spot=" + StrategyBase::str(spot));
            return {};
        }

        auto itLow  = _chain.find(KLow);
        auto itHigh = _chain.find(KHigh);
        if (itLow == _chain.end() || itHigh == _chain.end()) return {};
        if (!itLow->second.valid() || !itHigh->second.valid()) return {};

        double gap = KHigh - KLow;
        double q1  = KLow + 0.25 * gap;
        double q3  = KLow + 0.75 * gap;

        int zone;
        if      (spot < q1) zone = GS5::Params::ZONE_LOW;
        else if (spot > q3) zone = GS5::Params::ZONE_HIGH;
        else                 zone = GS5::Params::ZONE_MID;

        char buf[160];
        snprintf(buf, sizeof(buf),
                 "spot=%.2f KLow=%.0f KHigh=%.0f q1=%.2f q3=%.2f zone=%s",
                 spot, KLow, KHigh, q1, q3,
                 zone==GS5::Params::ZONE_LOW ? "LOW" :
                 zone==GS5::Params::ZONE_HIGH ? "HIGH" : "MID");

        Signal sig;
        sig.type       = SignalType::ENTER_STRADDLE;
        sig.strategyId = GAMMA_SHORT_V5_ID;
        sig.priority   = SIG_PRIORITY_ENTRY;
        sig.tsMs       = ctx.nowMs();
        sig.value      = (double)zone;
        sig.K          = KLow;
        sig.spot       = spot;
        sig.reason     = buf;

        ctx.log("[GS5] ENTER_STRADDLE queued  " + std::string(buf));
        ctx.snapshotOrder(GAMMA_SHORT_V5_ID, spot, 0.0, 0.0, 0.0, 0.0, "ENTER_STRADDLE");
        _hasEntered = true;
        return {{sig, dynamicMeta((int)_p.entrySliceLots)}};
    }

    // ── Accessors (used by hedge, decision, exit blocks) ──────────────────────
    int               activeZone()   const { return _activeZone;   }
    double            activeKLow()   const { return _activeKLow;   }
    double            activeKHigh()  const { return _activeKHigh;  }
    SIGNED_LONG       activeCELow()  const { return _activeCELow;  }
    SIGNED_LONG       activePELow()  const { return _activePELow;  }
    SIGNED_LONG       activeCEHigh() const { return _activeCEHigh; }
    SIGNED_LONG       activePEHigh() const { return _activePEHigh; }
    SIGNED_LONG       lotSize()      const { return _p.lotSize; }
    const GS5::Params& params()      const { return _p; }
    const std::map<double,StrikePair>& chain() const { return _chain; }

    // The actual traded pair for the currently active zone — ZONE_MID trades
    // CE@KHigh + PE@KLow (an asymmetric strangle), ZONE_LOW/HIGH trade both
    // legs at the same strike. Mirrors decision's own zone switch exactly —
    // kept here so exit's leg-race sync doesn't have to duplicate it.
    SIGNED_LONG activeTradeCE() const {
        return (_activeZone == GS5::Params::ZONE_MID ||
                _activeZone == GS5::Params::ZONE_HIGH) ? _activeCEHigh : _activeCELow;
    }
    SIGNED_LONG activeTradePE() const {
        return (_activeZone == GS5::Params::ZONE_HIGH) ? _activePEHigh : _activePELow;
    }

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
            if (it == _chain.end() || !it->second.valid()) break;
            K = newK; ce = it->second.ceId; pe = it->second.peId;
            double s = ctx.spotFromParity(ce, pe, K, r, T);
            if (s <= 0) break;
            spot = s;
        }
        return spot;
    }

    // Called by decision right after it freezes the entry orders.
    void setActive(int zone, double KLow, double KHigh,
                   SIGNED_LONG ceLow, SIGNED_LONG peLow,
                   SIGNED_LONG ceHigh, SIGNED_LONG peHigh) {
        _activeZone = zone; _activeKLow = KLow; _activeKHigh = KHigh;
        _activeCELow = ceLow; _activePELow = peLow;
        _activeCEHigh = ceHigh; _activePEHigh = peHigh;
    }

    // Per-leg entry target (lots), as resolved by decision for THIS entry —
    // notional/spot/lotSize-derived, so exit can't just recompute it itself
    // from a fresh live spot (spot drift since entry would make that
    // recomputed number diverge from what decision actually targeted,
    // risking a false "done" read). Decision calls setEntryTargetQty(...)
    // once per ENTER_STRADDLE batch (same totalQty every batch of the same
    // signal); exit's _chaseRestingPrice reads it via entryTargetQty() to
    // know when a leg has already reached its target and any qty still
    // resting on it is stray, not wanted exposure — see that function's
    // comment for the full story.
    void setEntryTargetQty(SIGNED_LONG q) { _entryTargetQty = q; }
    SIGNED_LONG entryTargetQty() const { return _entryTargetQty; }

private:
    GS5::Params  _p;
    GS5::Params  _stagedP;   // synchronous snapshot from onCMDModifyStrategy

    // Frontend MODIFY (see IBlock.h / StrategyBase::onCMDModifyStrategy):
    // stage synchronously from whatever _up currently points to (the
    // caller temporarily swaps it to the incoming modify-params object),
    // apply is just a cheap struct-copy on the next timer tick.
    void stageModifiedParams(StrategyBase& sb) override { GS5::readParams(sb, _stagedP); }
    void applyStagedParams() override { _p = _stagedP; }
    std::map<double, StrikePair> _chain;
    bool _hasEntered = false;
    SIGNED_LONG _futSym   = 0;
    int         _activeZone   = GS5::Params::ZONE_LOW;
    double      _activeKLow   = 0.0;
    double      _activeKHigh  = 0.0;
    SIGNED_LONG _activeCELow  = 0;
    SIGNED_LONG _activePELow  = 0;
    SIGNED_LONG _activeCEHigh = 0;
    SIGNED_LONG _activePEHigh = 0;
    SIGNED_LONG _entryTargetQty = 0;

    bool _bracketStrikes(double spot, double& KLow, double& KHigh) const {
        if (_chain.size() < 2) return false;
        double prevK = -1;
        for (auto& [K, leg] : _chain) {
            if (K > spot) {
                if (prevK < 0) { KLow = K; KHigh = K; return true; }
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
