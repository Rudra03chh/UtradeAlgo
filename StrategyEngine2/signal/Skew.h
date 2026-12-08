#pragma once
/**
 * signal/SkewStrategy.h
 *
 * Flow:
 *   1. User enters ONE symbol (entrySymId) on the frontend — any CE/PE
 *      at the target underlying+expiry. We resolve underlying + expiry
 *      + ATM strike from it, then build the full chain (CE+PE per strike).
 *
 *   2. Spot is derived via put-call parity at the chain's ATM strike:
 *        spot = (C - P) + K * e^(-rT)
 *      No separate futures subscription needed.
 *
 *   3. From the CALL side of the chain, compute BSM |delta| for every
 *      strike (using spot from step 2) and select:
 *        50CE : |Δ| nearest to atmDelta      (e.g. 0.50)
 *        W1CE : |Δ| just ABOVE wingDelta      (e.g. 0.27, "27Δ")
 *        W2CE : |Δ| just BELOW wingDelta      (e.g. 0.23, "23Δ")
 *      These 3 are picked so that, with wingQty = qty × lambda, the
 *      position is delta-neutral at entry (checked in decision block).
 *
 *   4. Compute live IVs for all 3 legs. Interpolate the 25Δ IV using the
 *      SAME lambda that makes the position delta-neutral:
 *        lambda      = (d50 - dW2) / (dW1 - dW2)
 *        iv25_interp = lambda × ivW1 + (1-lambda) × ivW2
 *      Compute the skew metric:
 *        observedSkew = iv25_interp - iv50
 *
 *   5. Feed observedSkew into the historical mean/std lookup
 *      (DTE × ATM-IV-bucket weighted-neighbor table).
 *
 *   6. obs >= mean+std → wings RICH  → SELL_SKEW
 *      obs <= mean-std → wings CHEAP → BUY_SKEW
 *      (no z-score — direct band comparison against mean±std)
 */
#include "../includes/StrategyBase.h"
#include "../includes/IBlock.h"
#include "../includes/ExpiryUtil.h"
#include "../includes/IVCurve.h"
#include "../includes/PositionLogger.h"   // PersistedPosition + load() + LogTree
#include "../strategies/Skew/frontend_params.h"
#include "../strategies/Skew/id.h"
#include <cmath>
#include <map>
#include <vector>
#include <algorithm>
#include <fstream>
#include <ctime>
#include <chrono>
#include <deque>
#include <sstream>
#include <utility>

// One strike's CE+PE pair, used for parity-based spot and call delta scan
struct ChainLeg {
    SIGNED_LONG ce = 0;
    SIGNED_LONG pe = 0;
    bool valid() const { return ce > 0 && pe > 0; }
};

class SkewSignal : public ISignalBlock {
public:
    SkewSignal() = default;
    int strategyId() const override { return SKEW_ID; }

    // ── readParams ────────────────────────────────────────────────────────────
    void readParams(StrategyBase& sb) override {
        SK::readParams(sb, _p);
        if (!_p.entrySymId) sb.failInit("SK: entrySymId not set");
        if (!_p.strikesRange || !_p.strikeStep)
            sb.failInit("SK: strikesRange/Step invalid");
        /* sb.log("[SK] wing delta=" + StrategyBase::str(_p.wingDelta())
                + " atm delta=" + StrategyBase::str(_p.atmDelta())); */
        /* sb.log("[sk]: entrysymid: "+std::to_string(_p.entrySymId)+" "+std::to_string(_p.strikesRange)+ " " +_p.underlying+ " "+_p.ivMeanFile); */
    }

    // ── onSetup ───────────────────────────────────────────────────────────────
    // Resolve underlying/expiry from entrySymId, build the full CE+PE chain.
    void onSetup(StrategyContext& ctx) override {
        // Recover the delta-selected legs + frozen entry-mean + _selected FIRST,
        // before anything else — critically, before subscribeOptionRange()
        // below, which starts the flow of market-data ticks. onTick can fire
        // as soon as a subscription is live, and it reads _sym50CE/_selected
        // to decide whether we're already in a position (see _isInPosition);
        // if a tick arrived before this ran, it could see _selected=false and
        // wrongly treat an already-open position as flat. Loading here,
        // before subscription, means by the time any tick can possibly
        // arrive, recovery has already happened. Keyed by instanceId — see
        // _stateFilePath(). See includes/PositionStateLog.h.
        _loadState(ctx);

        if (!_curve.load(_p.ivMeanFile, _p.ivStdFile, _p.ivCountFile, ctx)) {
            /* ctx.log("[SK] WARNING: IV curve not loaded - raw skew fallback"); */
        }

        // Underlying/expiry/anchor strike resolved from the user-entered symbol.
        // underlying is read directly off the option's own static data — no
        // separate frontend field to keep in sync/mistype. The futures spot-
        // proxy contract uses the current LIVE monthly expiry (last Tuesday of
        // the month, rolling to next month once passed), not the traded
        // option's own expiry, since they're different concepts (this month's
        // live future vs. this specific option's contract month).
        std::string underlying = ctx.instrumentNameOf(_p.entrySymId);
        _expiry   = ctx.expOf(_p.entrySymId);
        _futSym   = ctx.subscribeInstrument(
            ctx.futuresStr(underlying, ExpiryUtil::currentMonthlyExpiryYYYYMMDD()));
        // anchorK = future price rounded to nearest strike (centers the chain on
        // the true ATM); fall back to the option strike if the future has no LTP.
        double step = (double)_p.strikeStep;                 // skew strikeStep is in rupees
        double fut  = ctx.spotFromFutures(_futSym);
        _anchorK    = (fut > 0) ? std::round(fut / step) * step
                                : ctx.strikeOf(_p.entrySymId);

        /* ctx.log("[SK] entrySym=" + StrategyBase::str(_p.entrySymId)
                 + " expiry=" + _expiry
                 + " futSym=" + StrategyBase::str(_futSym)
                 + " anchorK=" + StrategyBase::str(_anchorK)
                 + " (fut=" + StrategyBase::str(fut) + ")"); */

        ctx.subscribeOptionRange(underlying, _p.entrySymId,
            _anchorK, (int)_p.strikesRange, (int)_p.strikeStep,
            [this, &ctx](double K, SIGNED_LONG ce, SIGNED_LONG pe) {
                _chain[K] = {ce, pe};
                ctx.buildOrderPool(SKEW_ID, ce, false);
                ctx.buildOrderPool(SKEW_ID, ce, true);
                // TRUE MARKET pool too — squareoff (decision::_squareOff)
                // sends marketOrder=true so the exit sweeps the book instead
                // of an IOC-at-touch that can miss and cancel. Built for
                // every chain CE (not just the eventually-selected 50/W1/W2)
                // since which strikes get selected isn't known yet here.
                ctx.buildOrderPoolMarket(SKEW_ID, ce, false);
                ctx.buildOrderPoolMarket(SKEW_ID, ce, true);
                // PE legs are subscribed for parity-spot only — no order
                // pool needed since this strategy now trades CALLS.
            });

        for(auto it1: _chain) {
            /* ctx.log("{chain} : "+std::to_string(it1.first)); */
        }
        /* ctx.log("[SK] setup done, " + StrategyBase::str((int)_chain.size())
                 + " strikes in chain"); */

        /* ctx.log("[SK] daily skew log -> " + LogTree::dayDir("Skew", std::to_string(_p.instanceId))
                 + "/Skew_logger.csv (appended, one row per "
                 + StrategyBase::str((int)kSkewLogIntervalMs) + "ms)"); */
    }

    // ── onTick ────────────────────────────────────────────────────────────────
    std::vector<std::pair<Signal,SignalMeta>>
    onTick(SIGNED_LONG /*sym*/, StrategyContext& ctx) override {

        // Throttle: onTick fires on EVERY tick of EVERY subscribed chain
        // option, so cap the full recompute + skew logging to once per
        // kSkewTickIntervalMs (see member comment). Signal detection is
        // re-validated per entry batch anyway, so this doesn't miss a breach.
        {
            int64_t nowMs = ctx.nowMs();
            if (nowMs - _lastTickMs < kSkewTickIntervalMs) return {};
            _lastTickMs = nowMs;
        }

        double T = ctx.dteYearsOf(_p.entrySymId);
        T*= 365;
        double r = _p.rate();
        if (T <= 0) return {};

        // Spot: future price → nearest strike (ATM) → put-call parity there.
        double spot = atmParitySpot(ctx);
        if (spot <= 0) spot = _spotFromChain(ctx, T, r);   // fallback (anchor strike)
        if (spot <= 0) return {};

        // In-position gate. MUST look at the whole book, not just the 3
        // currently-cached leg symbols: during a squareoff the cached legs'
        // netQty hits 0 while squareoff orders can still be pending/partially
        // filled — and the moment this reported "flat", the old code
        // re-selected NEW legs (strikes having moved), making any leftover
        // qty on the OLD symbols invisible to _isInPosition forever. So:
        //   - any non-flat leg for SKEW_ID, whatever the symbol  -> in position
        //   - any pending order for SKEW_ID (incl. in-flight squareoff
        //     batches and partial-fill remainders)               -> in position
        bool anyOpenLeg = false;
        for (auto& p : ctx.positions(SKEW_ID)) if (p.netQty != 0) { anyOpenLeg = true; break; }
        bool inPos = anyOpenLeg || ctx.hasAnyPending(SKEW_ID);

        // Re-entry arm: after a squareoff, wait until the book has been
        // continuously flat (no legs, no pendings) for kReEntryArmMs before a
        // new entry may fire — "wait until the squareoff is done", plus a
        // settling margin so the exit's dynamic signal fully drains from the
        // queue and confirmations land, instead of re-entering the next tick.
        int64_t nowTickMs = ctx.nowMs();
        if (inPos) _flatSinceMs = 0;
        else if (_flatSinceMs == 0) _flatSinceMs = nowTickMs;
        bool entryArmed = !inPos && _flatSinceMs > 0 &&
                          (nowTickMs - _flatSinceMs) >= kReEntryArmMs;

        /* ctx.log("Skew: spot= "+std::to_string(spot)+" T= "+std::to_string(T)+ " r= "+std::to_string(r)); */

        // Once a position closes (revert/stop-loss/EOD), _selected must be
        // cleared — otherwise the strategy stays permanently locked onto
        // whichever legs the CLOSED trade used (see _selectLegs/_selected:
        // it's only ever set to true, never back to false elsewhere), and
        // can never re-scan the current chain for a fresh entry. Clearing
        // the cached symbols/IVs too so _selectLegs starts genuinely fresh,
        // not carrying over stale state from the trade that just closed.
        if (_selected && !inPos) {
            /* ctx.log("[SK] position flat  -> resetting for fresh leg selection"); */
            _selected  = false;
            _sym50CE = _symW1CE = _symW2CE = 0;
            _sym50A  = _sym50B  = 0;
            _iv50 = _ivW1 = _ivW2 = _iv50A = _iv50B = 0;
            _ltp50 = _ltpW1 = _ltpW2 = _ltp50A = _ltp50B = 0;
            // New run starting fresh -> re-pick the mean/std lookup window
            // at THIS run's start instead of carrying over the just-closed
            // run's frozen (dte, atmPct).
            _meanStdFixed = false;
        }

        // Delta-based leg selection only when flat
        if (!_selected && !inPos) {
            _selectLegs(ctx, spot, T, r);
            if (!_selected) return {};
        }
        if (!_selected) return {};
        
        // Recompute IVs on significant price move (> 0.3%)
        _updateIV(ctx, _symW1CE, spot, T, r, _ivW1, _ltpW1);
        _updateIV(ctx, _symW2CE, spot, T, r, _ivW2, _ltpW2);

        // 50Δ IV: interpolate between the strikes just above/below 0.50 Δ (same
        // scheme as the 25Δ wing IV), instead of using the single nearest-50Δ
        // option. The traded ATM leg (_sym50CE) is unchanged.
        if (_sym50A && _sym50B) {
            _updateIV(ctx, _sym50A, spot, T, r, _iv50A, _ltp50A);
            _updateIV(ctx, _sym50B, spot, T, r, _iv50B, _ltp50B);
            if (_iv50A > 0 && _iv50B > 0) {
                double denom = _d50A - _d50B;
                double lam50 = (std::abs(denom) > 1e-9)
                             ? (_p.atmDelta() - _d50B) / denom : 0.5;
                lam50 = std::min(1.0, std::max(0.0, lam50));
                _iv50 = lam50 * _iv50A + (1.0 - lam50) * _iv50B;
            }
        } else {
            // No bracket available — fall back to the nearest-50Δ option's IV.
            _updateIV(ctx, _sym50CE, spot, T, r, _iv50, _ltp50);
        }

        // ctx.log("sk here3");
        if (_iv50 <= 0 || _ivW1 <= 0 || _ivW2 <= 0) return {};
        // ctx.log("sk here4");
        
        // Interpolated 25Δ IV from the two wing legs, vs ATM
        // IV25 interpolated using the SAME lambda that makes the position
        // delta-neutral: lambda×IVW1 + (1-lambda)×IVW2, not a plain average.
        double lam        = lambda();
        double iv25Interp = lam * _ivW1 + (1.0 - lam) * _ivW2;
        // IV_diff = ATM(50Δ) minus wing(25Δ) — a HIGH value means the 50Δ is
        // rich relative to the wings (so SELL_SKEW below means sell the 50,
        // buy the wings — "Short50Long25"). This is the opposite sign from
        // the earlier (iv25-iv50) convention.
        double obs         = (_iv50 - iv25Interp)*100.0;

        // Freeze the mean/std lookup window (dte, atmIVPercent) the first
        // time it's computable in this run — see _meanStdFixed's member
        // comment. Every subsequent tick in this same run reuses these
        // exact coordinates, so mean/std stop drifting even as the live
        // ATM IV moves; obs itself (compared against mean±std below) stays
        // live/current every tick.
        if (!_meanStdFixed) {
            _fixedDte    = (int)(T);
            _fixedAtmPct = _iv50 * 100.0;
            _meanStdFixed = true;
        }
        int    dte    = _fixedDte;
        double atmPct = _fixedAtmPct;

        // Band check: obs >= mean+std → rich (sell); obs <= mean-std → cheap (buy)
        int band = _curve.loaded()
        ? _curve.bandSignal(obs, dte, atmPct)
        : 0;   // no curve loaded → no signal (was a raw-skew fallback before)
        // band=1;
        _lastObsSkew = obs;
        _lastMean    = _curve.loaded() ? _curve.meanAt(dte, atmPct) : 0.0;
        _lastStd     = _curve.loaded() ? _curve.stdAt(dte, atmPct)  : 0.0;
        _lastBand    = band;
        
        /* ctx.log("[SK] obs=" + StrategyBase::str(_lastObsSkew)
                 + " mean=" + StrategyBase::str(_lastMean)
                 + " std=" + StrategyBase::str(_lastStd)
                 + " band=" + StrategyBase::str(_lastBand)
                 + " spot=" + StrategyBase::str(spot)
                 + " iv50=" + StrategyBase::str(_iv50 * 100) + "%"
                 + " iv25interp=" + StrategyBase::str(iv25Interp * 100) + "%"
                 + " (ivW1=" + StrategyBase::str(_ivW1 * 100)
                 + "% ivW2=" + StrategyBase::str(_ivW2 * 100) + "%)"); */

        {
            int64_t nowLogMs = ctx.nowMs();
            if (nowLogMs - _lastSkewLogMs >= kSkewLogIntervalMs) {
                _lastSkewLogMs = nowLogMs;
                _appendSkewLogRow(ctx, obs, _iv50 * 100.0, iv25Interp * 100.0,
                                   _lastMean, _lastStd);
            }
        }

        if (inPos) return {};   // exit/hedge handled elsewhere
        /* ctx.log("sk inpos ret"); */
        // Flat but not yet armed — squareoff just finished (or is settling);
        // hold off on any new entry until the book has stayed flat for
        // kReEntryArmMs. Prevents the "squareoff then entry the next
        // instant" overlap where the previous close hadn't fully completed.
        if (!entryArmed) return {};
        if (band == 0) return {};   // not beyond mean±std — no signal

        // IV_diff (obs) > mean+std → 50Δ rich  → SELL_SKEW → Short50Long25
        // IV_diff (obs) < mean-std → 50Δ cheap → BUY_SKEW  → Long50Short25
        bool sellSkew = (band > 0);
        SignalType t  = sellSkew ? SignalType::SELL_SKEW : SignalType::BUY_SKEW;

        // Freeze mean_val (x) at the instant the signal fires — the exit
        // block closes on IV_diff reverting back through THIS value, not a
        // live-recomputed mean. It gets persisted (along with the position)
        // on the first entry fill via the exit block's onFill → persistState.
        _entryMeanX = _lastMean;

        char buf[160];
        snprintf(buf, sizeof(buf),
                 "obs=%.4f mean=%.4f std=%.4f K50=%.0f(50Δ) KW1=%.0f(%.0fΔ) KW2=%.0f(%.0fΔ)",
                 obs, _lastMean, _lastStd, _K50, _KW1, _dW1*100, _KW2, _dW2*100);

        /* ctx.log("sk price: "+std::to_string(_ltp50) + " "+std::to_string(_ltpW1)+ " "+ std::to_string(_ltpW2)); */

        Signal sig;
        sig.type       = t;
        sig.strategyId = SKEW_ID;
        sig.priority   = SIG_PRIORITY_ENTRY;
        sig.tsMs       = ctx.nowMs();
        sig.value      = obs;
        sig.reason     = buf;

        // DYNAMIC + EXCLUSIVE: decision states the full per-leg target and
        // StrategyBase slices each leg into batchLots*lotSize per execution
        // step (trackTarget). The validator re-checks the band before every
        // batch, so a mid-entry reversion stops adding to the position.
        SkewSignal* self = this;
        auto meta = dynamicExclusive(
            [self, sellSkew](StrategyContext&) {
                if (sellSkew) return self->_lastObsSkew >= self->_lastMean + self->_lastStd;
                else           return self->_lastObsSkew <= self->_lastMean - self->_lastStd;
            }, (int)_p.batchLots);

        /* ctx.log("[SK] " + std::string(signalName(t)) + " queued — " + buf); */
        ctx.snapshotOrder(SKEW_ID, spot, 0.0, 0.0, 0.0, 0.0, signalName(t));
        return {{sig, meta}};
    }

    // ── Accessors ─────────────────────────────────────────────────────────────
    SIGNED_LONG sym50CE()    const { return _sym50CE;   }
    SIGNED_LONG symW1CE()    const { return _symW1CE;   }
    SIGNED_LONG symW2CE()    const { return _symW2CE;   }
    double      K50()        const { return _K50;       }
    double      KW1()        const { return _KW1;       }
    double      KW2()        const { return _KW2;       }
    double      iv50()       const { return _iv50;      }
    double      ivW1()       const { return _ivW1;      }
    double      ivW2()       const { return _ivW2;      }
    double      d50()        const { return _d50;       }
    double      dW1()        const { return _dW1;       }
    double      dW2()        const { return _dW2;       }
    double      lastObsSkew() const { return _lastObsSkew; }
    double      lastMean()    const { return _lastMean;    }
    double      lastStd()     const { return _lastStd;     }
    int         lastBand()    const { return _lastBand;    }
    bool        isSelected() const { return _selected;  }

    // mean_val (x) FROZEN at the moment a SELL_SKEW/BUY_SKEW signal actually
    // fires — read by the exit block, which closes on IV_diff reverting back
    // through THIS value, not the live/current mean (which keeps drifting
    // over the life of the trade as DTE/ATM-IV change).
    double      entryMeanX()  const { return _entryMeanX; }

    // The ONE persistence/recovery file for this instance:
    // Skew/<instanceId>/position.txt — the SAME file PositionLogger (exit
    // block's _posLog) writes. Position table, leg-mapping meta and PnL
    // accumulators all live here; loaded before anything else runs (see
    // onSetup -> _loadState) so a restart always resumes from the last
    // known overall position of this instance.
    std::string stateFilePath() const {
        std::string dir = LogTree::instanceDir("Skew", std::to_string(_p.instanceId));
        if (dir.empty()) dir = LogTree::base();   // mkdir failed -> fall back to base
        return dir + "/position.txt";
    }

    // Leg-selection state the position table alone can't express — WHICH leg
    // is the ATM/wing (needed for greeks + the revert exit) and the
    // entry-time-frozen mean. The exit block merges this with its own PnL
    // accumulators and writes it as the META block of position.txt
    // (PositionLogger::updateMeta) after every fill.
    std::map<std::string, std::string> stateMeta() const {
        return {
            {"sym50CE",    std::to_string(_sym50CE)},
            {"symW1CE",    std::to_string(_symW1CE)},
            {"symW2CE",    std::to_string(_symW2CE)},
            {"K50",        std::to_string(_K50)},
            {"KW1",        std::to_string(_KW1)},
            {"KW2",        std::to_string(_KW2)},
            {"d50",        std::to_string(_d50)},
            {"dW1",        std::to_string(_dW1)},
            {"dW2",        std::to_string(_dW2)},
            {"entryMeanX", std::to_string(_entryMeanX)},
        };
    }

    // Solved automatically from the selected legs' deltas — NOT a user input.
    //
    // lambda is the linear-interpolation weight between W1 and W2 that
    // reproduces the 50Δ leg's delta exactly:
    //   d50  =  lambda × dW1  +  (1 - lambda) × dW2
    //   →  lambda = (d50 - dW2) / (dW1 - dW2)
    //
    // The wing total quantity is split:
    //   qtyW1 = lambda       × wingTotalQty
    //   qtyW2 = (1 - lambda) × wingTotalQty
    // so that the combined wing delta exposure matches the 50Δ leg,
    // making the 3-leg position delta-neutral by construction.
    double lambda() const {
        double denom = _dW1 - _dW2;
        if (std::abs(denom) < 1e-9) return 0.5;   // degenerate — split evenly
        double lam = (_d50 - (2.0*_dW2)) / (2.0*denom);
        // double lam = (_d50- _dW2)/denom;
        // Clamp to [0,1] — d50 should lie between dW2 and dW1 by selection
        // construction, but guard against numerical edge cases.
        return std::min(1.0, std::max(0.0, lam));
    }

    const SK::Params& params()  const { return _p; }
    SIGNED_LONG       lotSize() const { return _p.lotSize; }

    // Spot accessor — used by hedge/decision blocks (parity-based, no futures)
    double currentSpot(StrategyContext& ctx) const {
        double s = atmParitySpot(ctx);
        if (s > 0) return s;
        double T = ctx.dteYearsOf(_p.entrySymId);
        T*=365;
        return const_cast<SkewSignal*>(this)->_spotFromChain(ctx, T, _p.rate());
    }

    // Spot via the ATM strike located from the FUTURE price:
    //   future LTP → nearest subscribed strike (ATM) → (C - P) + K * e^(-rT).
    // Future only locates ATM; spot is read off the option mids. T in YEARS.
    // Spot via ITERATIVE put-call parity — no future needed:
    //   1. Start at the frontend-configured anchor strike (entrySymId),
    //      compute spot = (C - P) + K * e^(-rT) there.
    //   2. Round that spot to the nearest tradable strike (strikeStep) and
    //      look up CE/PE at that strike from the subscribed chain.
    //   3. Recompute spot at the new strike.
    //   4. Repeat step 2-3 once more (2 relocations total), so the strike
    //      used revamps toward the true ATM strike even when the
    //      frontend anchor strike has drifted away from it.
    // If a relocation ever fails to find a valid strike/quote, the last
    // successfully computed spot is kept (no future-price dependency at all).
    double atmParitySpot(StrategyContext& ctx) const {
        double step = (double)_p.strikeStep;   // skew strikeStep is already in rupees
        if (step <= 0) return 0.0;
        double T = ctx.dteYearsOf(_p.entrySymId);   // YEARS

        double r = _p.rate();

        double K = ctx.strikeOf(_p.entrySymId);
        if (K <= 0) return 0.0;
        auto it0 = _chain.find(K);
        if (it0 == _chain.end() || !it0->second.valid()) return 0.0;
        SIGNED_LONG ce = it0->second.ce, pe = it0->second.pe;

        double spot = ctx.spotFromParity(ce, pe, K, r, T);
        if (spot <= 0) return 0.0;

        for (int iter = 0; iter < 2; ++iter) {
            double newK = std::round(spot / step) * step;
            auto it = _chain.find(newK);
            if (it == _chain.end() || !it->second.valid()) break;  // keep last good spot
            K = newK; ce = it->second.ce; pe = it->second.pe;
            double s = ctx.spotFromParity(ce, pe, K, r, T);
            if (s <= 0) break;  // keep last good spot
            spot = s;
        }
        return spot;
    }

private:
    SK::Params   _p;
    SK::Params  _stagedP;   // synchronous snapshot from onCMDModifyStrategy

    // Frontend MODIFY (see IBlock.h / StrategyBase::onCMDModifyStrategy):
    // stage synchronously from whatever _up currently points to (the
    // caller temporarily swaps it to the incoming modify-params object),
    // apply is just a cheap struct-copy on the next timer tick.
    void stageModifiedParams(StrategyBase& sb) override { SK::readParams(sb, _stagedP); }
    void applyStagedParams() override { _p = _stagedP; }
    IVCurve      _curve;
    std::string  _expiry;
    SIGNED_LONG  _futSym  = 0;
    double       _anchorK = 0;
    std::map<double, ChainLeg> _chain;   // K → {ce, pe}

    bool        _selected = false;
    SIGNED_LONG _sym50CE=0, _symW1CE=0, _symW2CE=0;
    double      _K50=0, _KW1=0, _KW2=0;
    double      _d50=0, _dW1=0, _dW2=0;
    double      _iv50=0, _ivW1=0, _ivW2=0;
    double      _ltp50=0, _ltpW1=0, _ltpW2=0;
    // 50Δ bracket (strikes just above/below 0.50 Δ) — used only to interpolate
    // the 50Δ IV; the traded ATM leg remains _sym50CE (nearest to 0.50).
    SIGNED_LONG _sym50A=0, _sym50B=0;
    double      _K50A=0, _K50B=0, _d50A=0, _d50B=0;
    double      _iv50A=0, _iv50B=0, _ltp50A=0, _ltp50B=0;
    double      _lastObsSkew=0, _lastMean=0, _lastStd=0;
    int         _lastBand=0;
    double      _entryMeanX=0;   // mean_val frozen when a signal actually fired

    // The (dte, atmIVPercent) lookup coordinates feeding the mean/std curve
    // are frozen at the START of each run (the first tick after going flat
    // and starting to scan for a fresh entry — see the "position flat"
    // reset in onTick, which clears _meanStdFixed alongside _selected) and
    // held constant for the rest of that run. Without this, mean/std would
    // silently drift every tick as the live ATM IV moves (dte itself rarely
    // changes intraday, but atmIVPercent does), making the entry band and
    // the logged mean/std a moving target instead of the fixed reference
    // they're meant to be. obs (the observed skew) still updates live every
    // tick — only the (dte, atmPct) window used to look UP mean/std is
    // fixed, via _curve.bandSignal/meanAt/stdAt(_fixedDte, _fixedAtmPct)
    // instead of the live values.
    bool        _meanStdFixed = false;
    int         _fixedDte = 0;
    double      _fixedAtmPct = 0.0;

    // Cache for spot — recomputed each tick from parity at the anchor strike
    double      _lastSpot = 0;

    // onTick throttle: this block ignores WHICH symbol ticked, so it fires on
    // every tick of every subscribed chain option (~160 syms). Without a
    // throttle it recomputes IVs + logs a row hundreds of times/sec on
    // near-identical data. Run the full recompute at most once per
    // kSkewTickIntervalMs — ample for a multi-day mean-reversion signal.
    static constexpr int64_t kSkewTickIntervalMs = 10;
    int64_t _lastTickMs = 0;

    // Re-entry arm (see onTick): timestamp when the book was first observed
    // fully flat (no open legs, no pending orders). 0 while in position /
    // squareoff in flight. A new entry may only fire after the book has been
    // continuously flat for kReEntryArmMs.
    static constexpr int64_t kReEntryArmMs = 5000;   // 5s settle after squareoff
    int64_t _flatSinceMs = 0;

    // Skew_logger.csv row-write throttle — separate from kSkewTickIntervalMs
    // (which governs the recompute cadence): only APPEND a row once per
    // kSkewLogIntervalMs, even if the recompute above runs more often.
    static constexpr int64_t kSkewLogIntervalMs = 500;   // 0.5s, per spec
    int64_t _lastSkewLogMs = 0;

    // Skew-metric log — Skew/<instanceId>/Skew_logger.csv, right alongside
    // position.txt (same instance-level directory, not a per-day one) — ALL
    // of this instance's skew-metric history, forever, same cumulative
    // pattern as exit/Skew.h's trades.csv. Rows are APPENDED (never
    // truncated) at kSkewLogIntervalMs resolution; the header is written
    // once, the first time the file is created. A "date" column (below)
    // identifies which day each row belongs to, since the file itself is no
    // longer scoped to one calendar day.
    void _appendSkewLogRow(StrategyContext& ctx, double obs, double iv50,
                           double iv25interp, double mean, double stdev) {
        std::string dir = LogTree::instanceDir("Skew", std::to_string(_p.instanceId));
        if (dir.empty()) {
            /* ctx.log("[SK] WARNING: cannot create Skew instance dir for Skew_logger.csv"); */
            return;
        }
        std::string path = dir + "/Skew_logger.csv";
        struct stat st;
        bool exists = (::stat(path.c_str(), &st) == 0 && st.st_size > 0);

        std::ofstream f(path, std::ios::out | std::ios::app);
        if (!f.is_open()) {
            /* ctx.log("[SK] WARNING: cannot open " + path); */
            return;
        }
        if (!exists) f << "date,timestamp,obs,iv50,iv25interp,mean,std\n";
        f << _wallClockDate() << "," << _wallClockNow() << "," << obs << "," << iv50 << ","
          << iv25interp << "," << mean << "," << stdev << "\n";
    }

private:
    // Wall-clock "YYYYMMDD" — Skew_logger.csv is now one cumulative file
    // spanning many days (see _appendSkewLogRow), so the timestamp column
    // (HH:MM:SS.mmm only) alone can no longer identify which day a row
    // belongs to.
    static std::string _wallClockDate() {
        time_t tt = std::chrono::system_clock::to_time_t(std::chrono::system_clock::now());
        struct tm* lt = localtime(&tt);
        char buf[16];
        snprintf(buf, sizeof(buf), "%04d%02d%02d", 1900 + lt->tm_year, 1 + lt->tm_mon, lt->tm_mday);
        return buf;
    }

    // Wall-clock "HH:MM:SS.mmm" for the per-tick skew log — ctx.nowMs() is
    // backed by steady_clock (monotonic time since an arbitrary reference
    // point, e.g. boot — NOT calendar time), so it never looked like a real
    // time; this reads the actual system clock instead.
    static std::string _wallClockNow() {
        using namespace std::chrono;
        auto now  = system_clock::now();
        auto ms   = duration_cast<milliseconds>(now.time_since_epoch()).count() % 1000;
        time_t tt = system_clock::to_time_t(now);
        struct tm* lt = localtime(&tt);
        char buf[16];
        snprintf(buf, sizeof(buf), "%02d:%02d:%02d.%03d",
                 lt->tm_hour, lt->tm_min, lt->tm_sec, (int)ms);
        return buf;
    }

    // ── Overnight-restart recovery (from position.txt) ────────────────
    // Called once at onSetup. Reads the SAME file the exit block's
    // PositionLogger writes (position table + META block) — no separate
    // state file. The file is rewritten on every fill, so a cleanly-closed
    // trade leaves the table empty/flat and this correctly starts fresh. Any
    // non-flat stored leg means the last run still had the position open
    // (e.g. left running overnight, then restarted) — restore the legs +
    // frozen entry-mean so the trade resumes exactly where it left off.
    // NOTE: must run BEFORE the exit block's _posLog.init() (which truncates
    // the file) — guaranteed because StrategyBase::_runSetup calls signal
    // blocks' onSetup before exit blocks'.
    void _loadState(StrategyContext& ctx) {
        std::vector<PersistedPosition> legs;
        std::map<std::string, std::string> meta;
        PositionLogger::load(stateFilePath(), legs, meta);
        if (legs.empty() && meta.empty()) return;

        if (legs.empty()) {
            /* ctx.log("[SK] state file found but stored position is flat"
                     " — ignoring (trade already closed, fresh start)"); */
            return;
        }

        SIGNED_LONG s50 = (SIGNED_LONG)PositionStateLog::getI(meta, "sym50CE");
        SIGNED_LONG sW1 = (SIGNED_LONG)PositionStateLog::getI(meta, "symW1CE");
        SIGNED_LONG sW2 = (SIGNED_LONG)PositionStateLog::getI(meta, "symW2CE");
        if (!s50 || !sW1 || !sW2) {
            /* ctx.log("[SK] state file has open position but no leg mapping"
                     " — cannot recover selection"); */
            return;
        }

        _sym50CE = s50; _symW1CE = sW1; _symW2CE = sW2;
        _K50 = PositionStateLog::getD(meta, "K50");
        _KW1 = PositionStateLog::getD(meta, "KW1");
        _KW2 = PositionStateLog::getD(meta, "KW2");
        _d50 = PositionStateLog::getD(meta, "d50");
        _dW1 = PositionStateLog::getD(meta, "dW1");
        _dW2 = PositionStateLog::getD(meta, "dW2");
        _entryMeanX = PositionStateLog::getD(meta, "entryMeanX");
        _selected = true;

        // Seed the PositionManager itself from the recovered leg table — a
        // fresh process's PositionManager otherwise starts every symbol at
        // netQty=0 no matter what this file says, so ctx.positions(SKEW_ID)
        // would report "flat" immediately after recovery. That false-flat
        // reading is exactly what used to make onTick's
        // "_selected && !inPos -> resetting for fresh leg selection" branch
        // fire right after a successful recovery: it saw _selected=true
        // (just restored above) but inPos=false (PositionManager still
        // empty), concluded the book was flat, wiped the recovered
        // selection, and started scanning for a brand-new entry — silently
        // abandoning the still-open position instead of resuming it. Must
        // run before subscribeOptionRange() (below, in onSetup) starts the
        // flow of ticks, so injection is visible before the first onTick.
        for (auto& p : legs) {
            ctx.injectPosition(SKEW_ID, (SIGNED_LONG)p.sym,
                                (SIGNED_LONG)p.netQty, p.avgPx);
            /* ctx.log("[SK] recovered leg sym=" + StrategyBase::str((SIGNED_LONG)p.sym)
                     + " net=" + StrategyBase::str((SIGNED_LONG)p.netQty)
                     + " avgPx=" + StrategyBase::str(p.avgPx)
                     + "  [injected into PositionManager]"); */
        }

        /* ctx.log("[SK] RECOVERED position from " + stateFilePath()
                 + " legs=" + StrategyBase::str((int)legs.size())
                 + " sym50CE=" + StrategyBase::str(_sym50CE)
                 + " K50=" + StrategyBase::str(_K50)
                 + " entryMeanX=" + StrategyBase::str(_entryMeanX)); */
    }

    // ── Spot via put-call parity at the chain's ATM-most strike ───────────────
    // spot = (C - P) + K * e^(-rT)
    double _spotFromChain(StrategyContext& ctx, double T, double r) {
        // Use the strike closest to _anchorK that has valid CE+PE prices
        double bestDiff = 1e18; ChainLeg bestLeg; double bestK = 0;
        for (auto& [K, leg] : _chain) {
            if (!leg.valid()) continue;
            double diff = std::abs(K - _anchorK);
            if (diff < bestDiff) { bestDiff = diff; bestLeg = leg; bestK = K; }
        }
        if (bestK == 0) return _lastSpot;   // nothing usable yet — reuse last

        double C = ctx.mid(bestLeg.ce);
        double P = ctx.mid(bestLeg.pe);
        if (C <= 0 || P <= 0) return _lastSpot;

        /* ctx.log("spot calc: c="+std::to_string(C)+" p= "+std::to_string(P)+ " k= "+std::to_string(bestK)); */

        double spot = (C - P) + bestK * std::exp(-r * T);
        /* ctx.log("spot in func: "+std::to_string(spot)); */
        if (spot > 0) _lastSpot = spot;
        return _lastSpot;
    }

    // ── Main selection logic ──────────────────────────────────────────────────
    void _selectLegs(StrategyContext& ctx, double spot, double T, double r) {

        struct KDelta { double K; SIGNED_LONG sym; double absDelta; };
        std::vector<KDelta> kd;
        kd.reserve(_chain.size());

        int scanned = 0, noPx = 0, noIv = 0;
        for (auto& [K, leg] : _chain) {
            if (!leg.ce) continue;
            ++scanned;
            double px = ctx.ltp(leg.ce);
            if (px <= 0) { ++noPx; continue; }
            double iv = ctx.impliedVol(px, spot, K, T, r, true, 0.18);
            if (iv <= 0) { ++noIv; continue; }
            double d = std::abs(ctx.computeGreeks(spot, K, T, r, iv, true).delta);
            kd.push_back({K, leg.ce, d});
        }
        if (kd.empty()) {
            /* ctx.log("[SK] selectLegs: no usable strikes — scanned=" + StrategyBase::str(scanned)
                     + " noPx=" + StrategyBase::str(noPx)
                     + " noIv=" + StrategyBase::str(noIv)
                     + " T=" + StrategyBase::str(T)
                     + " spot=" + StrategyBase::str(spot)); */
            return;
        }

        std::sort(kd.begin(), kd.end(), [](const KDelta& a, const KDelta& b){
            return a.K < b.K;
        });

        double tgtWing = _p.wingDelta();
        double tgtAtm  = _p.atmDelta();

        SIGNED_LONG s50=0; double k50=0, d50=0; double best50=1e9;
        for (auto& x : kd) {
            double diff = std::abs(x.absDelta - tgtAtm);
            if (diff < best50) { best50=diff; s50=x.sym; k50=x.K; d50=x.absDelta; }
        }

        // 50Δ bracket — the two strikes straddling tgtAtm (just-below: first
        // |Δ| < tgtAtm; just-above: the previous strike). Used ONLY to
        // interpolate the 50Δ IV; the traded leg stays s50 (nearest to 50Δ).
        SIGNED_LONG s50A=0, s50B=0; double k50A=0, k50B=0, d50A=0, d50B=0;
        for (int i = 0; i < (int)kd.size(); ++i) {
            if (kd[i].absDelta < tgtAtm) {
                s50B = kd[i].sym; k50B = kd[i].K; d50B = kd[i].absDelta;       // just below 0.50
                if (i > 0) { s50A = kd[i-1].sym; k50A = kd[i-1].K; d50A = kd[i-1].absDelta; }  // just above
                break;
            }
        }

        SIGNED_LONG sW1=0, sW2=0;
        double kW1=0, kW2=0, dW1=0, dW2=0;

        // CALLS: |Δ| DECREASES as strike rises (opposite of puts). Scanning the
        // chain in ascending-strike order, find the first strike whose |Δ| has
        // dropped BELOW the wing target — that one is the "just below" wing (W2,
        // ~23Δ, further OTM) and the previous strike is "just above" (W1, ~27Δ).
        for (int i = 0; i < (int)kd.size(); ++i) {
            if (kd[i].absDelta < tgtWing) {
                sW2 = kd[i].sym; kW2 = kd[i].K; dW2 = kd[i].absDelta;
                if (i > 0) { sW1 = kd[i-1].sym; kW1 = kd[i-1].K; dW1 = kd[i-1].absDelta; }
                break;
            }
        }

        if (!s50 || !sW1 || !sW2) {
            fprintf(stderr, "[SK] selection failed: s50=%lld sW1=%lld sW2=%lld\n",
                    (long long)s50, (long long)sW1, (long long)sW2);
            /* ctx.log("[SK] selectLegs FAILED: s50=" + StrategyBase::str(s50)
                     + " sW1=" + StrategyBase::str(sW1)
                     + " sW2=" + StrategyBase::str(sW2)
                     + " (need all three nonzero — tgtAtm=" + StrategyBase::str(tgtAtm)
                     + " tgtWing=" + StrategyBase::str(tgtWing)
                     + " kd.size()=" + StrategyBase::str((int)kd.size())
                     + " deltaRange=[" + StrategyBase::str(kd.front().absDelta)
                     + "," + StrategyBase::str(kd.back().absDelta) + "])"); */
            return;
        }
        if (sW1 == s50 || sW2 == s50 || sW1 == sW2) {
            fprintf(stderr, "[SK] selection failed: duplicate symbols\n");
            /* ctx.log("[SK] selectLegs FAILED: duplicate symbols s50=" + StrategyBase::str(s50)
                     + " sW1=" + StrategyBase::str(sW1)
                     + " sW2=" + StrategyBase::str(sW2)); */
            return;
        }

        if (s50!=_sym50CE || sW1!=_symW1CE || sW2!=_symW2CE) {
            _sym50CE=s50; _K50=k50; _d50=d50;
            _symW1CE=sW1; _KW1=kW1; _dW1=dW1;
            _symW2CE=sW2; _KW2=kW2; _dW2=dW2;
            _sym50A=s50A; _K50A=k50A; _d50A=d50A;   // 50Δ bracket (IV interp only)
            _sym50B=s50B; _K50B=k50B; _d50B=d50B;
            _iv50=_ivW1=_ivW2=0;
            _iv50A=_iv50B=0; _ltp50A=_ltp50B=0;
            _ltp50=_ltpW1=_ltpW2=0;

            fprintf(stderr,
                "[SK] selected:\n"
                "  50CE : sym=%lld  K=%.0f  |Δ|=%.4f  (target=%.2f)\n"
                "  W1CE : sym=%lld  K=%.0f  |Δ|=%.4f  (just above %.2f)\n"
                "  W2CE : sym=%lld  K=%.0f  |Δ|=%.4f  (just below %.2f)\n",
                (long long)_sym50CE, _K50, _d50, tgtAtm,
                (long long)_symW1CE, _KW1, _dW1, tgtWing,
                (long long)_symW2CE, _KW2, _dW2, tgtWing);
        }
        _selected = true;

        // Build the true 3-leg combo pools for the selected 50CE/W1CE/W2CE set,
        // in the SAME leg order the decision block emits them (50, W1, W2), for
        // BOTH entry directions — so the entry goes out as ONE OrderWrapperAPI
        // newOrder instead of 3 separate orders. Squareoff still uses the
        // single-leg pools (built in onSetup) and is unaffected.
        //   SELL_SKEW ("Short50Long25"): SELL 50, BUY  W1, BUY  W2
        //   BUY_SKEW  ("Long50Short25"): BUY  50, SELL W1, SELL W2
        ctx.buildBurstPool3(SKEW_ID, _sym50CE, false, _symW1CE, true,  _symW2CE, true);
        ctx.buildBurstPool3(SKEW_ID, _sym50CE, true,  _symW1CE, false, _symW2CE, false);
    }

    bool _isInPosition(StrategyContext& ctx) const {
        if (!_sym50CE) return false;
        return ctx.netQty(SKEW_ID, _sym50CE) != 0 ||
               ctx.netQty(SKEW_ID, _symW1CE) != 0 ||
               ctx.netQty(SKEW_ID, _symW2CE) != 0;
    }

    void _updateIV(StrategyContext& ctx, SIGNED_LONG sym,
                   double spot, double T, double r,
                   double& iv, double& cached) {
        if (!sym) return;
        /* ctx.log("sl T up: "+std::to_string(T)); */
        T=T/365.0;
        double K  = ctx.strikeOf(sym);
        /* ctx.log("update iv:"+std::to_string(K)); */
        double px = ctx.ltp(sym);
        if (px <= 0 || K <= 0) return;
        // if (cached <= 0 || std::abs(px - cached) / cached > 0.003) {
            // iv     = ctx.impliedVol(px, spot, K, T, r, true, iv>0?iv:0.2);
            iv     = ctx.impliedVol(px, spot, K, T, r, true, 0.2);   // CALL IV
            cached = px;
        // }
    }
};