#pragma once
/**
 * signal/GammaShorting_V5_stocks.h
 *
 * Stock-options variant of GammaShorting_v5 — same zone-based entry, same
 * ask-rest/bid-reactive leg-race fill (see decision/exit/GammaShorting_v5.h
 * for the full writeup; decision/exit/hedge/GammaShorting_V5_stocks.h are
 * otherwise byte-for-byte copies of the V5 originals, just renamed).
 *
 * The ONE real difference from V5: index options (NIFTY etc.) have a single
 * uniform strike gap and lot size across the whole chain, so V5 takes both
 * as frontend params. Every individual STOCK has its own strike gap and lot
 * size, so here both are resolved programmatically instead, once, in
 * onSetup — see _loadStrikeGaps()/_resolveStrikeGap() and the
 * ctx.lotSizeOf(...) call below — and written into _p.strikeStep/_p.lotSize
 * (plain runtime fields on GS5Stocks::Params, not frontend-read — see
 * strategies/GammaShorting_V5_stocks/frontend_params.h). Because decision/
 * exit/hedge hold a reference into this SAME _p instance (via
 * sig.params()), and signal's onSetup always runs before hedge/decision/
 * exit's (StrategyBase::_runSetup), every existing _p.strikeStep/_p.lotSize
 * call site in those three files keeps working completely unchanged.
 */
#include "../includes/StrategyBase.h"
#include "../includes/IBlock.h"
#include "../includes/ExpiryUtil.h"
#include "../strategies/GammaShorting_V5_stocks/frontend_params.h"
#include "../strategies/GammaShorting_V5_stocks/id.h"
#include <cmath>
#include <map>
#include <vector>
#include <algorithm>
#include <fstream>
#include <sstream>


class GammaShortV5StocksSignal : public ISignalBlock {
public:
    GammaShortV5StocksSignal() = default;
    int strategyId() const override { return GAMMA_SHORT_V5_STOCKS_ID; }

    // ── readParams ────────────────────────────────────────────────────────────
    // strikeStep/lotSize are NOT validated here — they aren't resolved yet
    // (that happens in onSetup, once the traded underlying is known). Only
    // the genuine frontend inputs are checked at this stage.
    void readParams(StrategyBase& sb) override {
        GS5Stocks::readParams(sb, _p);
        if (!_p.symbolIdCE || !_p.symbolIdPE)
            sb.failInit("GS5Stocks: symbolIdCE/symbolIdPE not set");
        if (!_p.strikesRange)
            sb.failInit("GS5Stocks: strikesRange invalid");
        sb.log("[GS5Stocks] zone-based entry w/ leg-race fill, strikesRange="
                + StrategyBase::str(_p.strikesRange)
                + " askBidSpreadPct=" + StrategyBase::str(_p.askBidSpreadPct));
    }

    // ── onSetup ───────────────────────────────────────────────────────────────
    void onSetup(StrategyContext& ctx) override {
        // No futures subscription — spot is derived via put-call parity
        // at the user-entered anchor strike (_p.symbolIdCE/_p.symbolIdPE).
        std::string exp = ctx.expOf(_p.symbolIdCE);
        ctx.log("gs5stocks exp: "+exp);
        // Underlying name read directly off the user-entered option's own
        // static data — no separate frontend field to keep in sync/mistype.
        std::string underlying = ctx.instrumentNameOf(_p.symbolIdCE);

        // ── Resolve strikeStep (StrikeGaps.csv) and lotSize (SymbolStaticData) ──
        // Both are plain runtime fields on _p (not frontend params — see
        // frontend_params.h) that every decision/exit/hedge call site
        // already expects to just be there. If either can't be resolved,
        // _configFailed latches permanently true and onTick refuses to ever
        // enter — dividing by a zero lotSize downstream (ratio-squareoff
        // lot math) would otherwise be a live crash, not a graceful no-op.
        _p.lotSize = ctx.lotSizeOf(_p.symbolIdCE);
        if (_p.lotSize <= 0) {
            ctx.log("[GS5Stocks] FATAL: lotSizeOf(symbolIdCE=" + StrategyBase::str(_p.symbolIdCE)
                     + ") returned " + StrategyBase::str(_p.lotSize)
                     + " — symbol static data unavailable/invalid. This instance will never enter.");
            _configFailed = true;
        } else {
            // getDriver()'s sb->setLotSize(GAMMA_SHORT_V5_STOCKS_ID, ...) ran
            // BEFORE this onSetup, when _p.lotSize was still its 0 default —
            // correct the framework's own lot-size table now that the real
            // per-underlying value is known. (In practice every OrderReq
            // this strategy emits sets exactQty directly rather than relying
            // on OrderEngine::place's lotMultiple*lotSize fallback, so this
            // mainly keeps StrategyBase's bookkeeping honest rather than
            // fixing a live order-sizing bug — but don't rely on that
            // staying true if this file is ever extended.)
            ctx.setLotSize(GAMMA_SHORT_V5_STOCKS_ID, (int)_p.lotSize);
        }

        double gap = _resolveStrikeGap(underlying);
        if (gap <= 0) {
            ctx.log("[GS5Stocks] FATAL: no StrikeGaps.csv entry for underlying='"
                     + underlying + "' — this instance will never enter.");
            _configFailed = true;
        } else {
            _p.strikeStep = (SIGNED_LONG)gap;
        }

        ctx.log("[GS5Stocks] resolved underlying=" + underlying
                 + " strikeStep=" + StrategyBase::str(_p.strikeStep)
                 + " lotSize=" + StrategyBase::str(_p.lotSize)
                 + (_configFailed ? "  ** CONFIG FAILED **" : ""));

        if (_configFailed) return;   // don't even bother subscribing the chain

        double step    = (double)_p.strikeStep;
        double fut     = ctx.spotFromFutures(_futSym);
        double anchorK = (fut > 0) ? std::round(fut / step) * step
                                   : ctx.strikeOf(_p.symbolIdCE);
        ctx.log("[GS5Stocks] anchorK=" + StrategyBase::str(anchorK)
                 + " (fut=" + StrategyBase::str(fut) + ")");

        ctx.subscribeOptionRange(underlying, _p.symbolIdCE,
            anchorK, (int)_p.strikesRange, (int)(step),
            [this, &ctx](double K, SIGNED_LONG ce, SIGNED_LONG pe) {
                _chain[K] = {ce, pe};
                // Standard IOC pools — used for hedge orders (same as V5).
                ctx.buildOrderPool(GAMMA_SHORT_V5_STOCKS_ID, ce, false);
                ctx.buildOrderPool(GAMMA_SHORT_V5_STOCKS_ID, ce, true);
                ctx.buildOrderPool(GAMMA_SHORT_V5_STOCKS_ID, pe, false);
                ctx.buildOrderPool(GAMMA_SHORT_V5_STOCKS_ID, pe, true);
                // Resting DAY pools (sell side only — entry legs are always
                // short) — used for the initial passive leg of the race.
                ctx.buildOrderPoolDay(GAMMA_SHORT_V5_STOCKS_ID, ce, false);
                ctx.buildOrderPoolDay(GAMMA_SHORT_V5_STOCKS_ID, pe, false);
                // MARKET+IOC pools (sell side only) — used by sendAggressive
                // for the leg-race catch-up, so it sweeps the book for the
                // full requested qty instead of being pinned to the touch.
                ctx.buildOrderPoolMarket(GAMMA_SHORT_V5_STOCKS_ID, ce, false);
                ctx.buildOrderPoolMarket(GAMMA_SHORT_V5_STOCKS_ID, pe, false);
            });
        for(auto it1: _chain) {
            ctx.log("gs5stocks: chain: "+std::to_string(it1.first));
        }
        ctx.log("[GS5Stocks] setup: anchorK=" + StrategyBase::str(anchorK)
                 + " strikes=" + StrategyBase::str((int)_chain.size())
                 + " (spot via parity, no futures)");

        // ── Crash/restart recovery ───────────────────────────────────────────
        std::vector<std::pair<double,StrikePair>> held;
        for (auto& [K, leg] : _chain) {
            bool ceHeld = leg.ceId && ctx.netQty(GAMMA_SHORT_V5_STOCKS_ID, leg.ceId) != 0;
            bool peHeld = leg.peId && ctx.netQty(GAMMA_SHORT_V5_STOCKS_ID, leg.peId) != 0;
            if (ceHeld || peHeld) held.push_back({K, leg});
        }
        std::sort(held.begin(), held.end(),
                  [](auto& a, auto& b){ return a.first < b.first; });

        if (held.size() == 1) {
            double K = held[0].first;
            _activeZone   = GS5Stocks::Params::ZONE_LOW;
            _activeKLow   = K; _activeKHigh = K;
            _activeCELow  = held[0].second.ceId; _activePELow  = held[0].second.peId;
            _activeCEHigh = held[0].second.ceId; _activePEHigh = held[0].second.peId;
            ctx.log("[GS5Stocks] RECOVERED single-strike straddle from persisted state: "
                     "K=" + StrategyBase::str(K)
                     + " CE=" + StrategyBase::str(_activeCELow)
                     + " PE=" + StrategyBase::str(_activePELow));
        } else if (held.size() == 2) {
            double KLow = held[0].first, KHigh = held[1].first;
            _activeZone   = GS5Stocks::Params::ZONE_MID;
            _activeKLow   = KLow; _activeKHigh = KHigh;
            _activeCELow  = held[0].second.ceId; _activePELow  = held[0].second.peId;
            _activeCEHigh = held[1].second.ceId; _activePEHigh = held[1].second.peId;
            ctx.log("[GS5Stocks] RECOVERED zone-mid strangle from persisted state: "
                     "KLow=" + StrategyBase::str(KLow) + " PE=" + StrategyBase::str(_activePELow)
                     + " | KHigh=" + StrategyBase::str(KHigh) + " CE=" + StrategyBase::str(_activeCEHigh));
        } else if (!held.empty()) {
            ctx.log("[GS5Stocks] WARNING: found " + StrategyBase::str((int)held.size())
                     + " held strikes on restart, expected 0, 1, or 2 — "
                     "position may be partially filled or corrupted, "
                     "manual review recommended");
        }
    }

    // ── onTick ────────────────────────────────────────────────────────────────
    std::vector<std::pair<Signal,SignalMeta>>
    onTick(SIGNED_LONG sym, StrategyContext& ctx) override {
        if (_configFailed) return {};   // strikeStep/lotSize never resolved — see onSetup
        if (_hasEntered) return {};
        if (!ctx.pastTime((int)_p.entryHour, (int)_p.entryMin)) return {};
        SIGNED_LONG chk = _activeCELow > 0 ? _activeCELow : _p.symbolIdCE;
        if (ctx.netQty(GAMMA_SHORT_V5_STOCKS_ID, chk) != 0)     return {};
        if (ctx.hasPending(GAMMA_SHORT_V5_STOCKS_ID, chk))        return {};

        double spot = atmParitySpot(ctx);
        if (spot <= 0) {
            double anchorK = ctx.strikeOf(_p.symbolIdCE);
            double T0      = ctx.dteYearsOf(_p.symbolIdCE);
            spot = ctx.spotFromParity(_p.symbolIdCE, _p.symbolIdPE, anchorK, _p.rate(), T0);
            if (spot > 0)
                ctx.log("[GS5Stocks]: spot via anchor parity (no future/ATM) = " + StrategyBase::str(spot));
        }
        if (spot <= 0) {
            ctx.log("[GS5Stocks] spot=0 diagnostics: ceMid=" + StrategyBase::str(ctx.mid(_p.symbolIdCE))
                     + " peMid=" + StrategyBase::str(ctx.mid(_p.symbolIdPE)));
            return {};
        }
        ctx.log("gs5stocks spot= "+std::to_string(spot));

        double KLow=0, KHigh=0;
        if (!_bracketStrikes(spot, KLow, KHigh)) {
            ctx.log("[GS5Stocks] no bracketing strikes found for spot=" + StrategyBase::str(spot));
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
        if      (spot < q1) zone = GS5Stocks::Params::ZONE_LOW;
        else if (spot > q3) zone = GS5Stocks::Params::ZONE_HIGH;
        else                 zone = GS5Stocks::Params::ZONE_MID;

        char buf[160];
        snprintf(buf, sizeof(buf),
                 "spot=%.2f KLow=%.0f KHigh=%.0f q1=%.2f q3=%.2f zone=%s",
                 spot, KLow, KHigh, q1, q3,
                 zone==GS5Stocks::Params::ZONE_LOW ? "LOW" :
                 zone==GS5Stocks::Params::ZONE_HIGH ? "HIGH" : "MID");

        Signal sig;
        sig.type       = SignalType::ENTER_STRADDLE;
        sig.strategyId = GAMMA_SHORT_V5_STOCKS_ID;
        sig.priority   = SIG_PRIORITY_ENTRY;
        sig.tsMs       = ctx.nowMs();
        sig.value      = (double)zone;
        sig.K          = KLow;
        sig.spot       = spot;
        sig.reason     = buf;

        ctx.log("[GS5Stocks] ENTER_STRADDLE queued  " + std::string(buf));
        ctx.snapshotOrder(GAMMA_SHORT_V5_STOCKS_ID, spot, 0.0, 0.0, 0.0, 0.0, "ENTER_STRADDLE");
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
    const GS5Stocks::Params& params()      const { return _p; }
    const std::map<double,StrikePair>& chain() const { return _chain; }

    // The actual traded pair for the currently active zone — ZONE_MID trades
    // CE@KHigh + PE@KLow (an asymmetric strangle), ZONE_LOW/HIGH trade both
    // legs at the same strike. Mirrors decision's own zone switch exactly —
    // kept here so exit's leg-race sync doesn't have to duplicate it.
    SIGNED_LONG activeTradeCE() const {
        return (_activeZone == GS5Stocks::Params::ZONE_MID ||
                _activeZone == GS5Stocks::Params::ZONE_HIGH) ? _activeCEHigh : _activeCELow;
    }
    SIGNED_LONG activeTradePE() const {
        return (_activeZone == GS5Stocks::Params::ZONE_HIGH) ? _activePEHigh : _activePELow;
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
    GS5Stocks::Params  _p;
    GS5Stocks::Params  _stagedP;   // synchronous snapshot from onCMDModifyStrategy
    bool _configFailed = false;    // strikeStep or lotSize couldn't be resolved in onSetup

    // Frontend MODIFY (see IBlock.h / StrategyBase::onCMDModifyStrategy):
    // stage synchronously from whatever _up currently points to (the
    // caller temporarily swaps it to the incoming modify-params object),
    // apply is just a cheap struct-copy on the next timer tick. strikeStep/
    // lotSize are NOT frontend fields, so GS5Stocks::readParams never
    // touches them — the staged copy inherits whatever _p currently has via
    // the struct-copy in applyStagedParams, so a live MODIFY can't
    // accidentally reset them to 0.
    void stageModifiedParams(StrategyBase& sb) override {
        _stagedP.strikeStep = _p.strikeStep;
        _stagedP.lotSize    = _p.lotSize;
        GS5Stocks::readParams(sb, _stagedP);
    }
    void applyStagedParams() override { _p = _stagedP; }
    std::map<double, StrikePair> _chain;
    bool _hasEntered = false;
    SIGNED_LONG _futSym   = 0;
    int         _activeZone   = GS5Stocks::Params::ZONE_LOW;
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

    // StrikeGaps.csv: symbol,instrument,min_strike_gap — loaded once
    // (process-lifetime cache, same lazy-static pattern as
    // TradingCalendar's holiday list). Path is relative to the process's
    // cwd — see strategies/GammaShorting_V5_stocks/StrikeGaps.csv (source
    // tree location; regenerate via tools/get_strike_gap_stocks.py).
    static std::map<std::string, double>& _strikeGapTable() {
        static std::map<std::string, double> table;
        static bool loaded = false;
        if (!loaded) {
            loaded = true;
            std::ifstream f("./configs_bg/StrikeGaps.csv");
            if (!f) {
                fprintf(stderr, "[GS5Stocks] cannot open StrikeGaps.csv — "
                                "every underlying will fail to resolve a strike gap\n");
                return table;
            }
            std::string line;
            bool headerSkipped = false;
            int count = 0;
            while (std::getline(f, line)) {
                if (!line.empty() && line.back() == '\r') line.pop_back();
                if (line.empty()) continue;
                if (!headerSkipped) { headerSkipped = true; continue; }
                std::stringstream ss(line);
                std::string symbol, instrument, gapStr;
                if (!std::getline(ss, symbol, ',')) continue;
                if (!std::getline(ss, instrument, ',')) continue;
                if (!std::getline(ss, gapStr, ',')) continue;
                try {
                    table[symbol] = std::stod(gapStr);
                    ++count;
                } catch (...) { continue; }
            }
            fprintf(stderr, "[GS5Stocks] loaded %d strike gaps from StrikeGaps.csv\n", count);
        }
        return table;
    }

    // Returns 0 if `underlying` has no entry (caller treats that as fatal —
    // see onSetup).
    double _resolveStrikeGap(const std::string& underlying) const {
        auto& table = _strikeGapTable();
        auto it = table.find(underlying);
        return (it == table.end()) ? 0.0 : it->second;
    }
};
