#pragma once
/**
 * signal/GammaShorting.h
 *
 * ZONE-BASED ENTRY (gamma-maximizing strike snap):
 *
 *   At signal time, find K_low/K_high = the two strikes immediately
 *   straddling spot (K_low < spot, K_high = K_low + strikeStep).
 *   Split [K_low, K_high] into 4 equal parts:
 *
 *     spot <  K_low + 0.25*gap   → ZONE_LOW  : SELL CE@K_low,  SELL PE@K_low
 *     spot in [0.25,0.75]*gap    → ZONE_MID  : SELL PE@K_low,  SELL CE@K_high
 *     spot >  K_low + 0.75*gap   → ZONE_HIGH : SELL CE@K_high, SELL PE@K_high
 *
 *   K_low/K_high are recomputed FRESH at every entry from current spot —
 *   never fixed/configured. ZONE_MID's "active strike" for parity-spot
 *   anchoring purposes is K_low (the lower of the two strikes used).
 *
 * ENTER_STRADDLE — STATIC + EXCLUSIVE
 *   Emitted when flat AND spot available AND the active entryMode's
 *   condition is satisfied:
 *     entryMode=0 (TIME_ONLY)  : pastTime(entryHour, entryMin)
 *     entryMode=1 (PRICE_ONLY) : spot crosses entryPriceX100
 *                                (entryPriceAbove=1 → spot>=price, else <=)
 *   Frozen orders depend on the resolved zone (see decision block).
 *   Validator: still flat + no pending when dequeued; for PRICE_ONLY,
 *   also re-checks the price condition still holds at dequeue time.
 *
 * Spot is derived via put-call parity at the user-entered anchor strike
 * (_p.symbolIdCE/_p.symbolIdPE) — no futures involved.
 */
#include "../includes/StrategyBase.h"
#include "../includes/IBlock.h"
#include "../includes/ExpiryUtil.h"
#include "../includes/PositionLogger.h"     // position.txt (display) + straddle/hedge CSVs (recovery)
#include "../strategies/GammaShorting_v1/frontend_params.h"
#include "../strategies/GammaShorting_v1/id.h"
#include <cmath>
#include <map>
#include <vector>
#include <algorithm>


class GammaShortSignal : public ISignalBlock {
public:
    GammaShortSignal() = default;
    int strategyId() const override { return GAMMA_SHORT_V1_ID; }

    // ── readParams ────────────────────────────────────────────────────────────
    void readParams(StrategyBase& sb) override {
        GS::readParams(sb, _p);
        if (!_p.symbolIdCE || !_p.symbolIdPE)
            sb.failInit("GS: symbolIdCE/symbolIdPE not set");
        if (!_p.strikeStep || !_p.strikesRange)
            sb.failInit("GS: strikeStep/strikesRange invalid");
        sb.log("[GS] zone-based entry, strikeStep=" + StrategyBase::str(_p.strikeStep)
                + " strikesRange=" + StrategyBase::str(_p.strikesRange));
    }

    // ── onSetup ───────────────────────────────────────────────────────────────
    void onSetup(StrategyContext& ctx) override {
        // ONE stable file per calendar day: <base>/GS1/<YYYYMMDD>/position.txt.
        // Owned HERE (not by exit/hedge) because this is the block that holds
        // all the recovery-relevant state (_activeZone/_activeKLow/_activeCE*/
        // _activePE*) and is the one every other block already references via
        // a const GammaShortSignal& — see posLogger() below, used by exit
        // for the human-readable position table + params.
        // Does NOT truncate an existing file — see PositionLogger::initDaily.
        if (!_posLog.initDaily("GS1")) {
            ctx.log("[GS] WARNING: cannot create today's GS1 log dir");
        } else {
            ctx.log("[GS] position log -> " + _posLog.path());
        }
        // The ACTUAL persistence this strategy relies on for restart
        // recovery: two plain CSVs, straddle legs and hedge legs each in
        // their own file — nothing else (no META/target-qty/zone tracking
        // persisted anywhere; target qty is recomputed fresh from notional/
        // qty on every restart — see the recovery block below).
        _straddleCsv.init("GS1", "straddle_position.csv");
        _hedgeCsv.init("GS1", "hedge_position.csv");
        if (_straddleCsv.inited()) ctx.log("[GS] straddle position csv -> " + _straddleCsv.path());
        if (_hedgeCsv.inited())    ctx.log("[GS] hedge position csv -> "    + _hedgeCsv.path());

        // No futures subscription — spot is derived via put-call parity
        // at the user-entered anchor strike (_p.symbolIdCE/_p.symbolIdPE),
        // which is always subscribed (it's the center of the chain range
        // below) regardless of whatever strike(s) eventually get traded.
        // Use the traded option's own expiry for the future — for monthly NIFTY
        // the option and future share the expiry, so this always resolves the
        // right contract (no hardcoded date that goes stale on/after expiry).
        std::string exp = ctx.expOf(_p.symbolIdCE);
        // Underlying name read directly off the user-entered option's own
        // static data — no separate frontend field to keep in sync/mistype.
        std::string underlying = ctx.instrumentNameOf(_p.symbolIdCE);
        _futSym = ctx.subscribeInstrument(ctx.futuresStr(underlying, ExpiryUtil::currentMonthlyExpiryYYYYMMDD()));
        // anchorK = future price rounded to the nearest strike (centers the
        // chain on the true ATM). Falls back to the user option's strike if the
        // future has no LTP yet at setup time.
        double step    = (double)_p.strikeStep;
        double fut     = ctx.spotFromFutures(_futSym);
        double anchorK = (fut > 0) ? std::round(fut / step) * step
                                   : ctx.strikeOf(_p.symbolIdCE);
        
        ctx.log("Future value "+StrategyBase::str(fut));

        ctx.subscribeOptionRange(underlying, _p.symbolIdCE,
            anchorK, (int)_p.strikesRange, (int)(step),
            [this, &ctx](double K, SIGNED_LONG ce, SIGNED_LONG pe) {
                _chain[K] = {ce, pe};
                ctx.buildOrderPool(GAMMA_SHORT_V1_ID, ce, false);
                ctx.buildOrderPool(GAMMA_SHORT_V1_ID, ce, true);
                ctx.buildOrderPool(GAMMA_SHORT_V1_ID, pe, false);
                ctx.buildOrderPool(GAMMA_SHORT_V1_ID, pe, true);
            });
        for(auto it1: _chain) {
            ctx.log("gs: chain: "+std::to_string(it1.first));
        }
        ctx.log("[GS] setup: anchorK=" + StrategyBase::str(anchorK)
                 + " strikes=" + StrategyBase::str((int)_chain.size())
                 + " (spot via parity, no futures)");

        // Build two-leg combo pools so each CE+PE batch pair is sent as a
        // single OrderWrapperAPI::newOrder(rs, p1, q1, p2, q2) call.
        // Straddle pairs (CE@K + PE@K):
        for (auto& [K, pair] : _chain) {
            if (!pair.valid()) continue;
            ctx.buildBurstPool(GAMMA_SHORT_V1_ID, pair.ceId, false, pair.peId, false);
            ctx.buildBurstPool(GAMMA_SHORT_V1_ID, pair.ceId, true,  pair.peId, true);
        }
        // Strangle pairs (CE@K_high + PE@K_low, for ZONE_MID):
        for (auto it2 = _chain.begin(); it2 != _chain.end(); ++it2) {
            auto nx = std::next(it2);
            if (nx == _chain.end()) continue;
            ctx.buildBurstPool(GAMMA_SHORT_V1_ID, nx->second.ceId, false, it2->second.peId, false);
            ctx.buildBurstPool(GAMMA_SHORT_V1_ID, nx->second.ceId, true,  it2->second.peId, true);
        }

        // ── Crash/restart recovery ───────────────────────────────────────────
        // PositionManager's OWN crash-recovery file (positions_<sid>.csv) is
        // NOT reliable — it's only ever written by StrategyBase::onFilled's
        // _savePos(sid) call, which is commented out engine-wide, so
        // ctx.netQty()/PM.positions() start every restart completely EMPTY
        // regardless of what's actually held on the exchange. The straddle/
        // hedge CSVs below (written on every fill — see exit block's
        // onFill/onTimer) are the ONLY persistence this strategy keeps —
        // just "what's actually held", nothing else. Read them back FIRST
        // and inject every row into PositionManager via ctx.injectPosition,
        // so everything downstream (this recovery scan's ctx.netQty() calls,
        // AND exit/GammaShorting_v1.h's onTick/onTimer `pos` parameter that
        // squareoff/stop-loss/EOD all gate on) sees the real position.
        SIGNED_LONG recoveredHedgeCE = 0, recoveredHedgePE = 0;
        SIGNED_LONG straddleQtyHeld  = 0;   // sum of |qty| across recovered straddle legs
        {
            std::vector<LegRow> straddleRows, hedgeRows;
            if (_straddleCsv.inited() && LegPositionCsv::load(_straddleCsv.path(), straddleRows)) {
                for (auto& r : straddleRows) {
                    ctx.injectPosition(GAMMA_SHORT_V1_ID, r.sym, r.qty, r.avgPx);
                    straddleQtyHeld += std::abs(r.qty);
                }
                if (!straddleRows.empty())
                    ctx.log("[GS] RECOVERED " + StrategyBase::str((int)straddleRows.size())
                             + " straddle leg(s) from " + _straddleCsv.path()
                             + " totalQty=" + StrategyBase::str(straddleQtyHeld));
            }
            if (_hedgeCsv.inited() && LegPositionCsv::load(_hedgeCsv.path(), hedgeRows)) {
                for (auto& r : hedgeRows) {
                    ctx.injectPosition(GAMMA_SHORT_V1_ID, r.sym, r.qty, r.avgPx);
                    // Symbol identifies CE vs PE by side — recorded so the
                    // strike scan below can exclude both hedge legs from
                    // the straddle strike bucketing.
                    if (r.right == "CE") recoveredHedgeCE = r.sym;
                    else if (r.right == "PE") recoveredHedgePE = r.sym;
                }
                if (!hedgeRows.empty())
                    ctx.log("[GS] RECOVERED " + StrategyBase::str((int)hedgeRows.size())
                             + " hedge leg(s) from " + _hedgeCsv.path());
            }
        }

        // Scan the chain for whichever strikes have non-zero held positions,
        // EXCLUDING any symbol tagged as the hedge leg above, and reconstruct
        // the active straddle zone + legs from what's left.
        std::vector<std::pair<double,StrikePair>> held;
        for (auto& [K, leg] : _chain) {
            bool ceHeld = leg.ceId && leg.ceId != recoveredHedgeCE
                          && ctx.netQty(GAMMA_SHORT_V1_ID, leg.ceId) != 0;
            bool peHeld = leg.peId && leg.peId != recoveredHedgePE
                          && ctx.netQty(GAMMA_SHORT_V1_ID, leg.peId) != 0;
            if (ceHeld || peHeld) held.push_back({K, leg});
        }
        std::sort(held.begin(), held.end(),
                  [](auto& a, auto& b){ return a.first < b.first; });

        if (held.size() == 1) {
            // ZONE_LOW or ZONE_HIGH: a single strike holding both CE+PE
            double K = held[0].first;
            _activeZone   = GS::Params::ZONE_LOW;   // ZONE_LOW/HIGH are
                                                      // structurally identical
                                                      // (straddle at one strike)
                                                      // for exit/hedge purposes
            _activeKLow   = K; _activeKHigh = K;
            _activeCELow  = held[0].second.ceId; _activePELow  = held[0].second.peId;
            _activeCEHigh = held[0].second.ceId; _activePEHigh = held[0].second.peId;
            ctx.log("[GS] RECOVERED single-strike straddle from persisted state: "
                     "K=" + StrategyBase::str(K)
                     + " CE=" + StrategyBase::str(_activeCELow)
                     + " PE=" + StrategyBase::str(_activePELow));
        } else if (held.size() == 2) {
            // ZONE_MID: PE@K_low + CE@K_high
            double KLow = held[0].first, KHigh = held[1].first;
            _activeZone   = GS::Params::ZONE_MID;
            _activeKLow   = KLow; _activeKHigh = KHigh;
            _activeCELow  = held[0].second.ceId; _activePELow  = held[0].second.peId;
            _activeCEHigh = held[1].second.ceId; _activePEHigh = held[1].second.peId;
            ctx.log("[GS] RECOVERED zone-mid strangle from persisted state: "
                     "KLow=" + StrategyBase::str(KLow) + " PE=" + StrategyBase::str(_activePELow)
                     + " | KHigh=" + StrategyBase::str(KHigh) + " CE=" + StrategyBase::str(_activeCEHigh));
        } else if (!held.empty()) {
            ctx.log("[GS] WARNING: found " + StrategyBase::str((int)held.size())
                     + " held straddle strikes on restart (hedge leg already excluded), "
                     "expected 0, 1, or 2 — position may be partially filled or "
                     "corrupted, manual review recommended");
        }

        // ── Resume an incomplete straddle build ───────────────────────────────
        // held.size() 1 or 2 above only tells us WHICH strikes are held, not
        // whether the build reached its full target qty. Target is NOT
        // persisted anywhere — recomputed fresh here from the CURRENT
        // notional/qty frontend params, the exact same formula decision/
        // GammaShorting_v1.h's onExecute uses for a live ENTER_STRADDLE
        // (notional>0 -> round(notional/spot/lotSize)*lotSize, else flat
        // qty). This deliberately means a notional/qty change made on the
        // frontend between the stop and this restart is honored immediately
        // — the resumed build targets the NEW qty, not whatever was
        // intended when the position was originally opened.
        if (!held.empty()) {
            double spotNow = atmParitySpot(ctx);
            if (spotNow <= 0) spotNow = _activeKLow;   // fallback: the recovered strike itself
            SIGNED_LONG target;
            if (_p.notional > 0 && spotNow > 0) {
                target = ((SIGNED_LONG)((double)_p.notional / spotNow / (double)_p.lotSize))
                         * _p.lotSize;
            } else {
                target = _p.qty;
            }
            if (target > straddleQtyHeld) {
                _resuming   = true;    // onTick: re-emit ENTER_STRADDLE for the
                                        // RECOVERED zone/strike, bypassing the
                                        // normal flat-gate (see onTick below) —
                                        // don't recompute zone from current spot,
                                        // that could pick a DIFFERENT strike than
                                        // what's already partially built.
                _hasEntered = false;
                ctx.log("[GS] RESUMING straddle build: target=" + StrategyBase::str(target)
                         + " held=" + StrategyBase::str(straddleQtyHeld)
                         + " remaining=" + StrategyBase::str(target - straddleQtyHeld));
            } else {
                // Already at or past target — don't re-enter.
                _hasEntered = true;
            }
        }
    }

    // ── onTick ────────────────────────────────────────────────────────────────
    std::vector<std::pair<Signal,SignalMeta>>
    onTick(SIGNED_LONG sym, StrategyContext& ctx) override {
        if (_hasEntered) return {};

        // ── Resume path: restart recovered a PARTIALLY built straddle ───────
        // (see onSetup) — re-emit ENTER_STRADDLE for the RECOVERED zone/
        // strike directly, skipping the normal flat-gate below (the position
        // is deliberately non-flat here — that's the whole point of a
        // resume) and skipping fresh zone/spot recomputation (current spot
        // may have drifted onto a different zone/strike than what's already
        // partially built; recomputing would start a SECOND straddle instead
        // of finishing the first). One-shot: _resuming is cleared right after
        // emitting, same as a normal entry's _hasEntered latch — decision
        // block's trackTarget=true then drives the remaining qty to
        // completion batch by batch without any further signal-block
        // involvement.
        if (_resuming) {
            _resuming   = false;
            _hasEntered = true;
            // If squareoff is already toggled ON by the time this fires
            // (e.g. the frontend re-sent it as 1 on the new session's
            // startup, matching a squareoff that was in flight when the
            // process died), don't resume building — let the exit block
            // close whatever partial position was actually recovered
            // instead. Without this, a resume would race the squareoff
            // exit (see exit/GammaShorting_v1.h's own checkbox check) and,
            // while EXIT's higher priority still wins the race, it would
            // needlessly place another entry batch first.
            if (_p.squareoffGSv1 == 1) {
                ctx.log("[GS] RESUME skipped — squareoff already toggled ON at restart");
                return {};
            }
            Signal sig;
            sig.type       = SignalType::ENTER_STRADDLE;
            sig.strategyId = GAMMA_SHORT_V1_ID;
            sig.priority   = SIG_PRIORITY_ENTRY;
            sig.tsMs       = ctx.nowMs();
            sig.value      = (double)_activeZone;
            sig.K          = _activeKLow;
            sig.spot       = atmParitySpot(ctx);   // best-effort; decision falls
                                                    // back to KLow if <= 0
            sig.reason     = "resume incomplete straddle build after restart";
            ctx.log("[GS] RESUME ENTER_STRADDLE zone=" + StrategyBase::str(_activeZone)
                     + " KLow=" + StrategyBase::str(_activeKLow));
            ctx.snapshotOrder(GAMMA_SHORT_V1_ID, sig.spot, 0.0, 0.0, 0.0, 0.0,
                              "ENTER_STRADDLE_RESUME");
            return {{sig, dynamicMeta((int)_p.entrySliceLots)}};
        }

        // Squareoff gate: if the frontend toggle is already ON (e.g. set
        // BEFORE the algo was even started, or left on from a prior session)
        // never open a new straddle. Without this, the toggle only meant
        // "close what's open" — exit/GammaShorting_v1.h's own squareoff
        // check lives behind `if (pos.empty()) return {};`, so on a fresh
        // start (no position yet) it's structurally unreachable and this
        // block would happily enter anyway, past entryHour:entryMin, with
        // squareoff sitting there ignored. Checked every tick (not just
        // once) so toggling it on WHILE waiting to enter also blocks entry
        // immediately, same as it would mid-build (see emergencySquareOff-
        // equivalent handling in the other GS variants).
        if (_p.squareoffGSv1 == 1) return {};

        // Flat gate: check net position AND pending orders — checked first.
        // "Flat" anchor symbol is whichever strike is currently active, or
        // the user's configured anchor if nothing is active yet.
        if (!ctx.pastTime((int)_p.entryHour, (int)_p.entryMin)) return {};
        SIGNED_LONG chk = _activeCELow > 0 ? _activeCELow : _p.symbolIdCE;
        if (ctx.netQty(GAMMA_SHORT_V1_ID, chk) != 0)     return {};
        if (ctx.hasPending(GAMMA_SHORT_V1_ID, chk))        return {};

        // Spot: future price → nearest subscribed strike (ATM) → put-call
        // parity at that strike's CE/PE.
        double spot = atmParitySpot(ctx);
        // Fallback: parity at the user anchor pair (e.g. future has no LTP, or
        // the ATM strike isn't in the chain yet).
        if (spot <= 0) {
            double anchorK = ctx.strikeOf(_p.symbolIdCE);
            double T0      = ctx.dteYearsOf(_p.symbolIdCE);
            spot = ctx.spotFromParity(_p.symbolIdCE, _p.symbolIdPE, anchorK, _p.rate(), T0);
            if (spot > 0)
                ctx.log("[GS]: spot via anchor parity (no future/ATM) = " + StrategyBase::str(spot));
        }
        if (spot <= 0) {
            ctx.log("[GS] spot=0 diagnostics: ceMid=" + StrategyBase::str(ctx.mid(_p.symbolIdCE))
                     + " peMid=" + StrategyBase::str(ctx.mid(_p.symbolIdPE)));
            return {};
        }

        // ── Resolve K_low/K_high bracketing spot, fresh from current spot ────
        double KLow=0, KHigh=0;
        if (!_bracketStrikes(spot, KLow, KHigh)) {
            ctx.log("[GS] no bracketing strikes found for spot=" + StrategyBase::str(spot));
            return {};
        }

        auto itLow  = _chain.find(KLow);
        auto itHigh = _chain.find(KHigh);
        if (itLow == _chain.end() || itHigh == _chain.end()) return {};
        if (!itLow->second.valid() || !itHigh->second.valid()) return {};

        // ── Zone classification ───────────────────────────────────────────────
        double gap = KHigh - KLow;
        double q1  = KLow + 0.25 * gap;
        double q3  = KLow + 0.75 * gap;

        int zone;
        if      (spot < q1) zone = GS::Params::ZONE_LOW;
        else if (spot > q3) zone = GS::Params::ZONE_HIGH;
        else                 zone = GS::Params::ZONE_MID;

        char buf[160];
        snprintf(buf, sizeof(buf),
                 "spot=%.2f KLow=%.0f KHigh=%.0f q1=%.2f q3=%.2f zone=%s",
                 spot, KLow, KHigh, q1, q3,
                 zone==GS::Params::ZONE_LOW ? "LOW" :
                 zone==GS::Params::ZONE_HIGH ? "HIGH" : "MID");

        Signal sig;
        sig.type       = SignalType::ENTER_STRADDLE;
        sig.strategyId = GAMMA_SHORT_V1_ID;
        sig.priority   = SIG_PRIORITY_ENTRY;
        sig.tsMs       = ctx.nowMs();
        sig.value      = (double)zone;
        sig.K          = KLow;
        sig.spot       = spot;           // decision uses this for notional-based qty
        sig.reason     = buf;

        // EXCLUSIVE: still flat + no pending when dequeued. For PRICE_ONLY
        // mode, also re-check the price condition still holds — if spot
        // moves back away from the threshold before the order actually
        // places, the stale signal is discarded instead of firing at a
        // price the user no longer intended.
        // SIGNED_LONG ceSnap   = itLow->second.ceId;
        // GammaShortSignal* self = this;
        // auto meta = staticExclusive(
        //     [ceSnap, modeSnap, self](StrategyContext& ctx) {
        //         bool flatOk = ctx.netQty(GAMMA_SHORT_V1_ID, ceSnap) == 0 &&
        //                       !ctx.hasPending(GAMMA_SHORT_V1_ID, ceSnap);
        //         if (!flatOk) return false;
        //         return true;
        //     });
        ctx.log("[GS] ENTER_STRADDLE queued " + std::string(buf));
        // Snapshot "at order time" context (portfolio is flat before an
        // entry, so greeks/PO are legitimately 0) — read back by exit's
        // onFill so the [TRADE] log shows the state that justified the
        // order, not a fresh recompute at (possibly much later) fill time.
        ctx.snapshotOrder(GAMMA_SHORT_V1_ID, spot, 0.0, 0.0, 0.0, 0.0, "ENTER_STRADDLE");
        _hasEntered = true;
        // dynamicMeta(entrySliceLots): StrategyBase uses this as batchLots cap.
        // _resolveQty computes remaining = totalQty - |PM.netQty| each batch
        // and caps to min(entrySliceLots * lotSize, remaining).
        // Each batch: OrderEngine sends CE+PE as one two-leg combo newOrder call.
        // Sequential: next batch placed only after current batch fully fills.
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
    const GS::Params& params()       const { return _p; }
    const std::map<double,StrikePair>& chain() const { return _chain; }

    // ── Daily position log (owned here — see onSetup) ────────────────────────
    // hedge/decision/exit all reference this signal block already (const&),
    // so they read/write the ONE shared daily file through these instead of
    // each holding their own PositionLogger (which would clobber each
    // other's blocks — see the ownership decision in onSetup's comment).
    PositionLogger&       posLogger()       { return _posLog; }
    const PositionLogger& posLogger() const { return _posLog; }

    // ── Split position CSVs (owned here — see onSetup) ───────────────────────
    // Splits the full `pos` vector (straddle + hedge mixed, as PositionManager
    // returns it) by whether each symbol is one of the four active straddle
    // legs (_activeCE/PE Low/High) or not, and writes each half to its own
    // CSV. Called from exit block's onFill/onTimer (same call sites that used
    // to only call posLogger().updatePosition()) — see exit/GammaShorting_v1.h.
    void saveLegPositions(const std::vector<Position>& pos, StrategyContext& ctx) {
        if (!_straddleCsv.inited() && !_hedgeCsv.inited()) return;
        std::vector<LegRow> straddleRows, hedgeRows;
        for (auto& p : pos) {
            if (p.netQty == 0) continue;
            bool isStraddle = (p.sym == _activeCELow || p.sym == _activePELow ||
                               p.sym == _activeCEHigh || p.sym == _activePEHigh);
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

    // Spot via ITERATIVE put-call parity — no future needed:
    //   1. Start at the frontend-configured anchor strike (symbolIdCE/PE),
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
        double step = (double)_p.strikeStep;
        if (step <= 0) return 0.0;
        double T = ctx.dteYearsOf(_p.symbolIdCE);   // YEARS
        double r = _p.rate();

        double      K  = ctx.strikeOf(_p.symbolIdCE);
        ctx.log("Strike K "+StrategyBase::str(K));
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

    // Called by the decision block right after it freezes the entry
    // orders, so the signal block's "active" state is updated immediately
    // (not just on the next onTick after a fill) — needed because exit/
    // hedge blocks may tick before the next signal-block evaluation.
    void setActive(int zone, double KLow, double KHigh,
                   SIGNED_LONG ceLow, SIGNED_LONG peLow,
                   SIGNED_LONG ceHigh, SIGNED_LONG peHigh) {
        _activeZone = zone; _activeKLow = KLow; _activeKHigh = KHigh;
        _activeCELow = ceLow; _activePELow = peLow;
        _activeCEHigh = ceHigh; _activePEHigh = peHigh;
    }

private:
    GS::Params  _p;
    GS::Params  _stagedP;   // synchronous snapshot from onCMDModifyStrategy
    StrategyBase* _sbForLog = nullptr;   // see stageModifiedParams/applyStagedParams

    // Frontend MODIFY (see IBlock.h / StrategyBase::onCMDModifyStrategy):
    // stage synchronously from whatever _up currently points to (the
    // caller temporarily swaps it to the incoming modify-params object),
    // apply is just a cheap struct-copy on the next timer tick.
    void stageModifiedParams(StrategyBase& sb) override {
        GS::readParams(sb, _stagedP);
        sb.log("[GS1 modify] STAGED squareoffGSv1="
               + StrategyBase::str((int)_stagedP.squareoffGSv1)
               + " (raw sizeof=" + StrategyBase::str((int)sizeof(_stagedP.squareoffGSv1)) + ")");
        // applyStagedParams() (below) takes no arguments — IBlock.h's
        // interface — so it has no StrategyBase& of its own to log through.
        // Stash it here: stageModifiedParams DOES receive one, and unlike
        // np/_up (the short-lived modify-params object, never held past this
        // call — see onCMDModifyStrategy's own comment on that), sb IS the
        // long-lived engine object itself, safe to hold a pointer to across
        // the gap until the next tick calls applyStagedParams().
        _sbForLog = &sb;
    }
    // Called on the NEXT timer tick after a frontend modify (see
    // StrategyBase::_applyModify). This is the actual verification point for
    // "did my modify take effect": logModifyDiff prints exactly which fields
    // changed (before -> after) so a partial modify (frontend only sending
    // some fields — see readParam's silent no-op on a missing key) is
    // visible per-field in the debug log, not just an opaque "applied" line.
    // Then the full current param set (post-modify) is dumped into the daily
    // position.txt's PARAMS block via posLogger — same file/mechanism
    // restart recovery already reads, so "what were the params at the time
    // of this modification" survives on disk, not just in the log.
    void applyStagedParams() override {
        if (_sbForLog) GS::logModifyDiff(*_sbForLog, _p, _stagedP);
        _p = _stagedP;
        if (_posLog.inited()) {
            _posLog.logParams(GS::paramLine(_p));
        }
    }
    std::map<double, StrikePair> _chain;
    PositionLogger _posLog;   // human-readable position.txt (params/position/pnl
                               // display) — via posLogger(), see onSetup.
    LegPositionCsv _straddleCsv;   // straddle_position.csv — straddle legs only
    LegPositionCsv _hedgeCsv;      // hedge_position.csv — hedge leg(s) only
    bool _hasEntered = false;
    bool _resuming   = false;   // set in onSetup when restart recovers a
                                 // partially-built straddle — see onTick
    SIGNED_LONG _futSym   = 0;
    int         _activeZone   = GS::Params::ZONE_LOW;
    double      _activeKLow   = 0.0;
    double      _activeKHigh  = 0.0;
    SIGNED_LONG _activeCELow  = 0;
    SIGNED_LONG _activePELow  = 0;
    SIGNED_LONG _activeCEHigh = 0;
    SIGNED_LONG _activePEHigh = 0;

    // Finds the two adjacent chain strikes such that KLow <= spot < KHigh
    // (or the closest available pair if spot is outside the subscribed
    // range entirely). Returns false if the chain has fewer than 2 strikes.
    bool _bracketStrikes(double spot, double& KLow, double& KHigh) const {
        if (_chain.size() < 2) return false;
        double prevK = -1;
        for (auto& [K, leg] : _chain) {
            if (K > spot) {
                if (prevK < 0) { KLow = K; KHigh = K; return true; }  // spot below entire range
                KLow = prevK; KHigh = K;
                return true;
            }
            prevK = K;
        }
        // spot at or above the entire range — use the topmost two strikes
        auto it = _chain.rbegin();
        KHigh = it->first; ++it;
        if (it == _chain.rend()) return false;
        KLow = it->first;
        return true;
    }
};