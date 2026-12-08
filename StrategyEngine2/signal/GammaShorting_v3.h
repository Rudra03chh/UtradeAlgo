#pragma once
/**
 * signal/GammaShorting_v3.h
 *
 * TRANCHE-BASED ENTRY — up to numTranches (default 6) staggered fires.
 *
 * Fire times: trancheStartHour:trancheStartMin + n * trancheIntervalMin
 *   Default: 09:30, 10:30, 11:30, 12:30, 13:30, 14:30
 *
 * At each tranche fire, emits ENTER_STRADDLE with:
 *   sig.value = tranche index (1-based)
 *   sig.K     = current ATM strike
 *   sig.spot  = spot at fire time
 *
 * Tranche 1 locks in spotAtTranche1, which fixes the total quantity derived
 * from notional across all tranches.
 *
 * qty_to_achieve(n) = qty * n / numTranches
 * tranche_qty(n) = qty_to_achieve(n) - qty_to_achieve(n-1)
 * Each row sells its own tranche_qty at its frozen ATM. Hedge BUYs are kept
 * in a separate virtual book and never reduce or refill tranche progress.
 *
 * TIMER-DRIVEN FIRING (not tick-only): tranche due-time checks run from
 * onTimer() (StrategyBase::onTimerEvent, every ~2s, independent of market
 * ticks) as well as onTick(). Tick-only firing previously meant a tranche
 * could fire late/drift (e.g. due at 11:30 but not actually fired until
 * 11:55 or 12:40) whenever ticks were sparse around the scheduled time —
 * onTimer is the reliable backstop; onTick just lets a live tick fire it
 * a little sooner than the next timer pass.
 *
 * PER-TRANCHE PERSISTENCE (tranche_position.csv, one row per tranche —
 * see includes/PositionLogger.h's TranchePositionCsv/TrancheRow):
 *   Each tranche's scheduled time, frozen strike/target qty, and
 *   last-known filled qty per leg are recorded on every fill. On restart,
 *   this is the ONLY way to tell "tranche 2 finished" apart from "tranche
 *   2 never started" — PositionManager itself starts empty on every
 *   restart (see StrategyBase's dead _savePos/_loadPos path), so without
 *   this file a restart has no per-tranche state to resume from at all.
 *
 * RESTART BEHAVIOUR: walk tranches 1..numTranches in order. Any tranche
 * whose scheduled time has already passed and whose persisted qty is
 * short of its target is resumed (using its FROZEN strike/target from the
 * CSV — never recomputed from current spot, so a resume can't jump to a
 * different strike than what's already partially built). Only once every
 * past-due tranche is caught up does the strategy wait for the next
 * still-future tranche's scheduled time. This matches the live-running
 * catch-up behaviour (multiple overdue tranches fire back-to-back), just
 * made restart-safe.
 */
#include "../includes/StrategyBase.h"
#include "../includes/IBlock.h"
#include "../includes/ExpiryUtil.h"
#include "../includes/PositionLogger.h"   // TranchePositionCsv/TrancheRow, HedgeCloseLog — see above
#include "../includes/ExitHelpers.h"      // wallClockNow() — used by recordHedgeClose
#include "../strategies/GammaShorting_v3/frontend_params.h"
#include "../strategies/GammaShorting_v3/id.h"
#include <cmath>
#include <map>
#include <vector>
#include <algorithm>
#include <limits>

class GammaShortV3Signal : public ISignalBlock {
public:
    GammaShortV3Signal() = default;
    int strategyId() const override { return GAMMA_SHORT_V3_ID; }

    void readParams(StrategyBase& sb) override {
        GS3::readParams(sb, _p);
        if (!_p.symbolIdCE || !_p.symbolIdPE)
            sb.failInit("GS3: symbolIdCE/symbolIdPE not set");
        if (!_p.strikeStep || !_p.strikesRange)
            sb.failInit("GS3: strikeStep/strikesRange invalid");
        if (_p.numTranches <= 0 || _p.numTranches > 20)
            sb.failInit("GS3: numTranches must be 1-20");
        sb.log("[GS3] " + StrategyBase::str(_p.numTranches) + " tranches"
                + " start=" + StrategyBase::str(_p.trancheStartHour)
                + ":" + StrategyBase::str(_p.trancheStartMin)
                + " interval=" + StrategyBase::str(_p.trancheIntervalMin) + "min");
    }

    void onSetup(StrategyContext& ctx) override {
        std::string exp = ctx.expOf(_p.symbolIdCE);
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
                ctx.buildOrderPool(GAMMA_SHORT_V3_ID, ce, false);
                ctx.buildOrderPool(GAMMA_SHORT_V3_ID, ce, true);
                ctx.buildOrderPool(GAMMA_SHORT_V3_ID, pe, false);
                ctx.buildOrderPool(GAMMA_SHORT_V3_ID, pe, true);
            });

        // ONE stable file per calendar day: GS3/<YYYYMMDD>/tranche_position.csv
        if (!_trancheCsv.init("GS3", "tranche_position.csv")) {
            ctx.log("[GS3] WARNING: cannot create today's tranche_position.csv");
        } else {
            ctx.log("[GS3] tranche position csv -> " + _trancheCsv.path());
        }
        // Separate, APPEND-ONLY log of hedge close events — see
        // includes/PositionLogger.h's HedgeCloseLog comment for why this is
        // not a live-position snapshot like V1's hedge_position.csv (V3's
        // hedge only ever reduces a tranche leg, never opens a new symbol).
        if (!_hedgeLog.init("GS3", "hedge_position.csv")) {
            ctx.log("[GS3] WARNING: cannot create today's hedge_position.csv");
        } else {
            ctx.log("[GS3] hedge close log -> " + _hedgeLog.path());
        }

        // ── Crash/restart recovery ───────────────────────────────────────────
        // Read back whatever tranches were persisted, inject their legs into
        // PositionManager (its own state does not survive a restart — see
        // GammaShortSignal::onSetup in signal/GammaShorting_v1.h for the full
        // explanation of why _savePos/_loadPos can't be relied on), and
        // rebuild _tranches/_spotAtTranche1 EXACTLY from what was persisted
        // rather than approximating from current spot.
        //
        // Tranche rows are the gross SHORT book; hedge rows are the separate
        // BUY book. Rebuild both independently, then inject their signed net
        // once per symbol into PositionManager. Later entries use per-tranche
        // fill progress, never this net, so a prior hedge is not refilled.
        {
            std::vector<HedgeCloseRow> hedgeRows;
            if (_hedgeLog.inited() && HedgeCloseLog::load(_hedgeLog.path(), hedgeRows)) {
                for (auto& hr : hedgeRows) {
                    SIGNED_LONG oldQty = _hedgeQtyBySym[hr.sym];
                    double oldAvg = _hedgeAvgBySym[hr.sym];
                    _hedgeQtyBySym[hr.sym] += hr.qtyClosed;
                    // Once any historical hedge quantity has no price, its
                    // full-book average is unknowable. Keep zero rather than
                    // diluting a later fill price across that old quantity.
                    if (oldQty > 0 && oldAvg <= 0.0) {
                        _hedgeAvgBySym[hr.sym] = 0.0;
                    } else if (hr.hedgeAvgPx > 0.0) {
                        _hedgeAvgBySym[hr.sym] = hr.hedgeAvgPx;
                    } else if (hr.fillPx > 0.0) {
                        _hedgeAvgBySym[hr.sym] =
                            (oldAvg * oldQty + hr.fillPx * hr.qtyClosed) /
                            (double)(oldQty + hr.qtyClosed);
                    } else {
                        _hedgeAvgBySym[hr.sym] = 0.0;
                    }
                }
            }
        }
        std::vector<TrancheRow> rows;
        if (_trancheCsv.inited() && TranchePositionCsv::load(_trancheCsv.path(), rows)) {
            std::map<SIGNED_LONG, SIGNED_LONG> grossQtyBySym;
            std::map<SIGNED_LONG, SIGNED_LONG> pricedGrossQtyBySym;
            std::map<SIGNED_LONG, double>      grossValueBySym;
            std::map<SIGNED_LONG, SIGNED_LONG> legacyCumBySym;
            bool repairedCsv = false;
            SIGNED_LONG previousTarget = 0;
            for (auto& r : rows) {
                // Only old files lack trancheQty. A zero trancheQty in the
                // new format is legitimate after lot-size rounding.
                if (r.legacyCumulative) {
                    r.trancheQty = std::max<SIGNED_LONG>(0, r.targetQty - previousTarget);
                    repairedCsv = true;
                }
                previousTarget = std::max(previousTarget, r.targetQty);

                // Migrate the former cumulative-per-symbol counters into one
                // contribution per tranche. Valid legacy rows 195,390 become
                // 195,195. A corrupted 780,0 file remains a gross 780 total,
                // so recovery never sends still more orders merely to make the
                // row layout look tidy.
                if (r.legacyCumulative) {
                    if (r.ceSym) {
                        SIGNED_LONG raw = r.ceFilledQty;
                        SIGNED_LONG prev = legacyCumBySym[r.ceSym];
                        r.ceFilledQty = raw > prev ? raw - prev : 0;
                        legacyCumBySym[r.ceSym] = std::max(prev, raw);
                    }
                    if (r.peSym) {
                        SIGNED_LONG raw = r.peFilledQty;
                        SIGNED_LONG prev = legacyCumBySym[r.peSym];
                        r.peFilledQty = raw > prev ? raw - prev : 0;
                        legacyCumBySym[r.peSym] = std::max(prev, raw);
                    }
                    repairedCsv = true;
                }

                if (r.ceSym && r.ceFilledQty > 0) {
                    grossQtyBySym[r.ceSym] += r.ceFilledQty;
                    if (r.ceAvgPx > 0.0) {
                        pricedGrossQtyBySym[r.ceSym] += r.ceFilledQty;
                        grossValueBySym[r.ceSym] += r.ceAvgPx * r.ceFilledQty;
                    }
                }
                if (r.peSym && r.peFilledQty > 0) {
                    grossQtyBySym[r.peSym] += r.peFilledQty;
                    if (r.peAvgPx > 0.0) {
                        pricedGrossQtyBySym[r.peSym] += r.peFilledQty;
                        grossValueBySym[r.peSym] += r.peAvgPx * r.peFilledQty;
                    }
                }
                _tranches.push_back(r);
            }

            // Complete rows from their own fills. For a migrated legacy row,
            // also accept the old cumulative book already having reached that
            // row's historical target (repairs the observed 780/0 layout).
            for (auto& r : _tranches) {
                bool ownDone = r.trancheQty > 0 &&
                    r.ceFilledQty >= r.trancheQty && r.peFilledQty >= r.trancheQty;
                bool zeroAllocation = r.trancheQty == 0;
                bool legacyBookDone = r.legacyCumulative && r.targetQty > 0 &&
                    grossQtyBySym[r.ceSym] >= r.targetQty &&
                    grossQtyBySym[r.peSym] >= r.targetQty;
                if (!r.complete && (zeroAllocation || ownDone || legacyBookDone)) {
                    r.complete = true;
                    repairedCsv = true;
                }
                r.legacyCumulative = false;
            }

            // Actual broker/Greek book = hedge BUY qty - tranche SELL qty.
            // Keep the two virtual books separate for PnL, but PositionManager
            // needs their net because orders and Greeks operate on real risk.
            std::map<SIGNED_LONG, SIGNED_LONG> netBySym;
            for (auto& [sym, qty] : grossQtyBySym) netBySym[sym] -= qty;
            for (auto& [sym, qty] : _hedgeQtyBySym) netBySym[sym] += qty;
            for (auto& [sym, net] : netBySym) {
                double avgPx = 0.0;
                if (net < 0 && grossQtyBySym[sym] > 0 &&
                    pricedGrossQtyBySym[sym] == grossQtyBySym[sym])
                    avgPx = grossValueBySym[sym] / grossQtyBySym[sym];
                else if (net > 0)
                    avgPx = _hedgeAvgBySym[sym];
                ctx.injectPosition(GAMMA_SHORT_V3_ID, sym, net, avgPx);
            }
            if (repairedCsv && _trancheCsv.inited())
                _trancheCsv.save(_tranches);
            if (!rows.empty()) {
                // spotAtTranche1 is derivable from tranche 1's frozen strike
                // only approximately (strike snaps to strikeStep) — but we
                // don't actually need spotAtTranche1 itself once tranche
                // targetQty values are already frozen in the CSV; baseQty is
                // only used to COMPUTE a fresh target. Recompute a
                // best-effort spotAtTranche1 from current spot ONLY for the
                // (rare) case a brand-new tranche's target still needs
                // deriving after restart with no prior tranche 1 row.
                for (auto& r : _tranches) {
                    if (r.trancheId == 1 && r.strike > 0) {
                        _spotAtTranche1 = r.strike;   // best available anchor
                        break;
                    }
                }
                ctx.log("[GS3] RECOVERED " + StrategyBase::str((int)_tranches.size())
                         + " tranche row(s) from " + _trancheCsv.path());
                for (auto& r : _tranches) {
                    ctx.log("[GS3] RECOVERED tranche=" + StrategyBase::str(r.trancheId)
                             + " sched=" + StrategyBase::str(r.schedHour) + ":" + StrategyBase::str(r.schedMin)
                             + " target=" + StrategyBase::str(r.targetQty)
                             + " strike=" + StrategyBase::str(r.strike)
                             + " ceFilled=" + StrategyBase::str(r.ceFilledQty)
                             + " peFilled=" + StrategyBase::str(r.peFilledQty)
                             + " ceAvg=" + std::to_string(r.ceAvgPx)
                             + " peAvg=" + std::to_string(r.peAvgPx)
                             + " complete=" + StrategyBase::str((int)r.complete));
                }
            }
        }

        // Old-format files have quantities but no fill prices. Recovery still
        // restores their net risk correctly, but an accurate persisted-book
        // stop-loss cannot be calculated until all open quantities have a
        // known basis. Make that safety limitation visible rather than silent.
        bool missingCostBasis = false;
        for (auto& r : _tranches) {
            if ((r.ceFilledQty > 0 && r.ceAvgPx <= 0.0) ||
                (r.peFilledQty > 0 && r.peAvgPx <= 0.0)) {
                missingCostBasis = true;
                break;
            }
        }
        if (!missingCostBasis) {
            for (auto& [sym, qty] : _hedgeQtyBySym) {
                if (qty > 0 && _hedgeAvgBySym[sym] <= 0.0) {
                    missingCostBasis = true;
                    break;
                }
            }
        }
        if (missingCostBasis) {
            ctx.log("[GS3] WARNING: legacy persisted quantity has no average price; "
                    "separated-book PnL/stop-loss is unavailable for that legacy book");
        }
    }

    std::vector<std::pair<Signal, SignalMeta>>
    onTick(SIGNED_LONG /*sym*/, StrategyContext& ctx) override {
        return _checkTranches(ctx);
    }

    // Reliable backstop trigger — see file header. Runs the SAME tranche-walk
    // logic as onTick so a scheduled fire can't be delayed/dropped just
    // because no market tick happened to land at/after its due time.
    std::vector<std::pair<Signal, SignalMeta>>
    onTimer(StrategyContext& ctx) override {
        return _checkTranches(ctx);
    }

    // Called by the exit block ONLY for an ENTRY fill. Entry signals execute
    // serially, so the first incomplete tranche is the tranche currently
    // receiving fills. Do NOT locate it by symbol: consecutive tranches may
    // intentionally reuse the same ATM CE/PE symbols. The order tag tells the
    // caller whether this is the CE or PE leg.
    //
    // Each fill belongs to the first incomplete tranche and updates that
    // tranche's own weighted SELL average. Completion depends only on this
    // row reaching trancheQty; live netQty is deliberately irrelevant because
    // it already includes hedge buys from the separate hedge book.
    void recordEntryFill(bool isCe, SIGNED_LONG fillQty, SIGNED_LONG fillPxPaise,
                         StrategyContext& ctx) {
        if (_tranches.empty()) return;
        double fillPx = fillPxPaise / 100.0;
        for (auto& r : _tranches) {
            if (r.complete) continue;
            if (isCe) {
                SIGNED_LONG oldQty = r.ceFilledQty;
                if (oldQty == 0 || r.ceAvgPx > 0.0)
                    r.ceAvgPx = (r.ceAvgPx * oldQty + fillPx * fillQty) /
                                (double)(oldQty + fillQty);
                r.ceFilledQty += fillQty;
            } else {
                SIGNED_LONG oldQty = r.peFilledQty;
                if (oldQty == 0 || r.peAvgPx > 0.0)
                    r.peAvgPx = (r.peAvgPx * oldQty + fillPx * fillQty) /
                                (double)(oldQty + fillQty);
                r.peFilledQty += fillQty;
            }
            if (r.trancheQty > 0 &&
                r.ceFilledQty >= r.trancheQty && r.peFilledQty >= r.trancheQty) {
                r.complete = true;
            }
            break;   // only one tranche can be active at a time
        }
        if (_trancheCsv.inited()) _trancheCsv.save(_tranches);
    }

    // Called by the exit block ONLY for a hedge-close fill (fi.tag ==
    // "gs3_hedge_close_ce"/"gs3_hedge_close_pe"). Appends one row to the
    // separate append-only hedge_position.csv (see includes/
    // PositionLogger.h's HedgeCloseLog) — deliberately does NOT touch
    // tranche_position.csv/_tranches at all, so a hedge close is never
    // mistaken for "this tranche wasn't fully entered" on restart.
    void recordHedgeClose(SIGNED_LONG sym, SIGNED_LONG fillQty,
                          SIGNED_LONG fillPxPaise, StrategyContext& ctx) {
        double fillPx = fillPxPaise / 100.0;
        SIGNED_LONG oldQty = _hedgeQtyBySym[sym];
        double oldAvg = _hedgeAvgBySym[sym];
        _hedgeQtyBySym[sym] += fillQty;
        if (oldQty == 0 || oldAvg > 0.0) {
            _hedgeAvgBySym[sym] = (oldAvg * oldQty + fillPx * fillQty) /
                                  (double)(oldQty + fillQty);
        } else {
            _hedgeAvgBySym[sym] = 0.0;
        }

        int trancheId = 0;
        for (auto it = _tranches.rbegin(); it != _tranches.rend(); ++it) {
            if (sym == it->ceSym || sym == it->peSym) {
                trancheId = it->trancheId;
                break;
            }
        }
        HedgeCloseRow row;
        row.timestamp       = ExitHelpers::wallClockNow();
        row.trancheId       = trancheId;
        row.sym             = sym;
        row.right           = ctx.optionRightOf(sym);
        row.strike          = ctx.strikeOf(sym);
        row.qtyClosed       = fillQty;
        row.resultingNetQty = ctx.netQty(GAMMA_SHORT_V3_ID, sym);
        row.resultingDelta  = 0.0;   // caller may overload this later if needed
        row.fillPx          = fillPx;
        row.hedgeAvgPx      = _hedgeAvgBySym[sym];
        if (_hedgeLog.inited()) _hedgeLog.append(row);
    }

    // Accessors
    double             spotAtTranche1() const { return _spotAtTranche1; }
    int                tranchesFired()  const { return (int)_tranches.size(); }
    const GS3::Params& params()         const { return _p; }
    const std::map<double, StrikePair>& chain() const { return _chain; }

    // Remaining gross SELL quantity for one leg of this independent tranche.
    // Hedge buys are intentionally absent from this calculation.
    SIGNED_LONG entryRemainingForTranche(int trancheId, bool isCe) const {
        for (auto& r : _tranches) {
            if (r.trancheId != trancheId) continue;
            SIGNED_LONG filled = isCe ? r.ceFilledQty : r.peFilledQty;
            return std::max<SIGNED_LONG>(0, r.trancheQty - filled);
        }
        return 0;
    }

    // Mark-to-market PnL of the two separate persisted books:
    //   tranche shorts: (sellAvg - mid) * qty
    //   hedge buys:     (mid - buyAvg)  * qty
    // Returns false if a required legacy average or market mark is missing;
    // callers must not fire a stop-loss from an invented cost basis.
    bool combinedPositionPnl(StrategyContext& ctx, double& pnl) const {
        pnl = 0.0;
        for (auto& r : _tranches) {
            if (r.ceFilledQty > 0) {
                double mark = ctx.mid(r.ceSym);
                if (r.ceAvgPx <= 0.0 || mark <= 0.0) return false;
                pnl += (r.ceAvgPx - mark) * r.ceFilledQty;
            }
            if (r.peFilledQty > 0) {
                double mark = ctx.mid(r.peSym);
                if (r.peAvgPx <= 0.0 || mark <= 0.0) return false;
                pnl += (r.peAvgPx - mark) * r.peFilledQty;
            }
        }
        for (auto& [sym, qty] : _hedgeQtyBySym) {
            if (qty <= 0) continue;
            double mark = ctx.mid(sym);
            auto it = _hedgeAvgBySym.find(sym);
            if (it == _hedgeAvgBySym.end() || it->second <= 0.0 || mark <= 0.0)
                return false;
            pnl += (mark - it->second) * qty;
        }
        return true;
    }

    // Spot via the ATM strike located from the FUTURE price:
    //   future LTP → nearest subscribed strike (ATM) → (C - P) + K * e^(-rT).
    // Future only locates ATM; spot is read off the option mids. T in YEARS.
    double atmParitySpot(StrategyContext& ctx) const {
        double step = (double)_p.strikeStep;
        if (step <= 0) {
            ctx.log("[GS3] atmParitySpot: strikeStep<=0, aborting");
            return 0.0;
        }
        double T = ctx.dteYearsOf(_p.symbolIdCE);   // YEARS
        double r = _p.rate();

        double      K  = ctx.strikeOf(_p.symbolIdCE);
        SIGNED_LONG ce = _p.symbolIdCE, pe = _p.symbolIdPE;
        ctx.log("[GS3] atmParitySpot: anchor K=" + StrategyBase::str(K)
                 + " ce=" + StrategyBase::str(ce) + " pe=" + StrategyBase::str(pe)
                 + " T=" + std::to_string(T) + " r=" + std::to_string(r)
                 + " ceMid=" + StrategyBase::str(ctx.mid(ce)) + " peMid=" + StrategyBase::str(ctx.mid(pe)));
        if (!ce || !pe || K <= 0) {
            ctx.log("[GS3] atmParitySpot: invalid anchor (ce/pe/K missing) -> spot=0");
            return 0.0;
        }

        double spot = ctx.spotFromParity(ce, pe, K, r, T);
        ctx.log("[GS3] atmParitySpot: iter0 K=" + StrategyBase::str(K)
                 + " ce=" + StrategyBase::str(ce) + " pe=" + StrategyBase::str(pe)
                 + " -> spot=" + std::to_string(spot));
        if (spot <= 0) return 0.0;

        for (int iter = 0; iter < 2; ++iter) {
            double newK = std::round(spot / step) * step;
            auto it = _chain.find(newK);
            if (it == _chain.end() || !it->second.valid()) {
                ctx.log("[GS3] atmParitySpot: iter" + std::to_string(iter+1)
                         + " newK=" + StrategyBase::str(newK)
                         + " not in chain/invalid — keeping last good spot=" + std::to_string(spot));
                break;  // keep last good spot
            }
            K = newK; ce = it->second.ceId; pe = it->second.peId;
            double s = ctx.spotFromParity(ce, pe, K, r, T);
            ctx.log("[GS3] atmParitySpot: iter" + std::to_string(iter+1)
                     + " K=" + StrategyBase::str(K) + " ce=" + StrategyBase::str(ce)
                     + " pe=" + StrategyBase::str(pe) + " -> spot=" + std::to_string(s));
            if (s <= 0) break;  // keep last good spot
            spot = s;
        }
        return spot;
    }

private:
    GS3::Params  _p;
    GS3::Params  _stagedP;   // synchronous snapshot from onCMDModifyStrategy

    // Frontend MODIFY (see IBlock.h / StrategyBase::onCMDModifyStrategy):
    // stage synchronously from whatever _up currently points to (the
    // caller temporarily swaps it to the incoming modify-params object),
    // apply is just a cheap struct-copy on the next timer tick.
    void stageModifiedParams(StrategyBase& sb) override { GS3::readParams(sb, _stagedP); }
    void applyStagedParams() override { _p = _stagedP; }
    std::map<double, StrikePair> _chain;
    SIGNED_LONG  _futSym         = 0;
    double       _spotAtTranche1 = 0.0;
    TranchePositionCsv       _trancheCsv;
    std::vector<TrancheRow>  _tranches;   // one entry per tranche EVER started (1..numTranches)
    HedgeCloseLog            _hedgeLog;   // append-only hedge close events — see recordHedgeClose
    std::map<SIGNED_LONG, SIGNED_LONG> _hedgeQtyBySym; // virtual long BUY qty
    std::map<SIGNED_LONG, double>      _hedgeAvgBySym; // weighted hedge BUY avg

    double _nearestStrike(double spot) const {
        double best = std::numeric_limits<double>::max();
        double nearest = 0;
        for (auto& [K, leg] : _chain) {
            double d = std::abs(K - spot);
            if (d < best) { best = d; nearest = K; }
        }
        return nearest;
    }

    // Shared by onTick/onTimer — see file header for the restart/catch-up
    // semantics this implements. Walks tranches in order starting from the
    // first incomplete one; for a tranche already in _tranches (started
    // before, possibly in a prior process), reuses its FROZEN strike/target
    // instead of recomputing from current spot — a resume must finish what
    // was already begun, not silently switch strikes. A brand-new tranche
    // (not yet in _tranches) is only started once its scheduled time has
    // actually been reached.
    std::vector<std::pair<Signal, SignalMeta>>
    _checkTranches(StrategyContext& ctx) {
        // Squareoff gate: if the frontend toggle is already ON, never start
        // (or resume) a tranche — same reasoning as GammaShortSignal's
        // identical check in signal/GammaShorting_v1.h: exit's own squareoff
        // handling lives behind `if (pos.empty()) return {};`, so between
        // tranches (flat) or on a fresh start it's structurally unreachable,
        // and without this check here, a still-due tranche would rebuild a
        // position right after (or while) squareoff is closing everything
        // else. Checked every call (tick AND timer), so toggling squareoff
        // ON while mid-build also stops the NEXT tranche/batch immediately.
        if (_p.squareoffGammaShortingv3 == 1) return {};

        // Exit-time gate: never start (or resume) a tranche once the EOD exit
        // time has already passed. Without this, starting the strategy late
        // (after every tranche's scheduled fire time AND exitHour:exitMin are
        // both already behind current time) would still catch up and build a
        // position via the tranche back-to-back logic below, racing the exit
        // block's own independent EOD check — entry could win that race and
        // place real orders that then immediately have to be unwound. Once an
        // EXIT_EOD/EXIT_STOP_LOSS/EXIT_SIGNAL actually fires, StrategyBase's
        // _exiting set permanently disables this signal block's onTick for
        // the rest of the run (see StrategyBase::_enqueue) — this check here
        // only closes the race BEFORE that first exit signal has had a
        // chance to fire. timeReached() is a plain, non-latching now>=target
        // check, safe to call on every pass. Only applies for DTE>=1 — on
        // expiry day (DTE<1) exit uses TV<theta/10 instead of a clock time
        // (see exit/GammaShorting_v3.h), so this gate is skipped there.
        double dteDaysForExit = ctx.dteYearsOf(_p.symbolIdCE) * 365.0;
        if (dteDaysForExit >= 1.0 && ctx.timeReached((int)_p.exitHour, (int)_p.exitMin)) {
            ctx.log("[GS3] _checkTranches: past exitHour:exitMin ("
                     + StrategyBase::str(_p.exitHour) + ":" + StrategyBase::str(_p.exitMin)
                     + ") — no new/resumed tranche entry this cycle");
            return {};
        }

        // Stop-loss gate: never start (or resume) a tranche once combined
        // tranche+hedge PnL has already breached -maxLoss — same
        // race-closing reasoning as the exit-time gate above (the exit
        // block's own stop-loss check in exit/GammaShorting_v3.h::onTick is
        // independent and polled separately; this closes the window where
        // entry could fire before exit notices the breach). Uses the exact
        // same separated-book formula as the exit block.
        if (_p.maxLoss > 0) {
            auto pos = ctx.positions(GAMMA_SHORT_V3_ID);
            if (!pos.empty()) {
                double pnl = 0;
                bool pnlReady = combinedPositionPnl(ctx, pnl);
                if (pnlReady && pnl < -(double)_p.maxLoss) {
                    ctx.log("[GS3] _checkTranches: stop-loss already breached (pnl="
                             + std::to_string(pnl) + " < -" + StrategyBase::str(_p.maxLoss)
                             + ") — no new/resumed tranche entry this cycle");
                    return {};
                }
            }
        }

        if ((int)_tranches.size() >= (int)_p.numTranches
            && _allComplete()) return {};

        double spot = atmParitySpot(ctx);
        if (spot <= 0) {
            double futSpot = ctx.spotFromFutures(_futSym);
            ctx.log("[GS3] _checkTranches: parity spot=0, futures fallback futSym="
                     + StrategyBase::str(_futSym) + " -> spot=" + std::to_string(futSpot));
            spot = futSpot;
        }
        if (spot <= 0) {
            ctx.log("[GS3] _checkTranches: spot=0 from BOTH parity and futures — "
                     "cannot resolve ATM, no entry this cycle. anchorStrike="
                     + StrategyBase::str(ctx.strikeOf(_p.symbolIdCE))
                     + " (frontend-configured anchor — NOT used as a spot substitute)");
            return {};
        }

        std::vector<std::pair<Signal, SignalMeta>> out;

        // Resume any already-started-but-incomplete tranche first, in order,
        // before considering starting a new one — same "finish tranche 2
        // before tranche 3 fires" sequencing the user asked for.
        for (auto& r : _tranches) {
            if (r.complete) continue;
            // This row owns exactly trancheQty on each leg. Hedge buys are a
            // separate book and never reduce these progress counters.
            SIGNED_LONG ceFilled = r.ceFilledQty;
            SIGNED_LONG peFilled = r.peFilledQty;
            if (r.trancheQty > 0 &&
                ceFilled >= r.trancheQty && peFilled >= r.trancheQty) {
                r.complete = true;
                if (_trancheCsv.inited()) _trancheCsv.save(_tranches);
                continue;
            }
            // One-batch-in-flight-at-a-time gate: don't emit ANOTHER
            // ENTER_STRADDLE for this tranche while its previous batch's
            // orders haven't resolved yet. Without this, onTick+onTimer both
            // calling _checkTranches every ~2s (or faster on live ticks)
            // could queue a fresh resume signal before the prior batch's
            // fills landed — each one independently computing "remaining
            // qty" off a netQty() that hadn't caught up yet, stacking
            // redundant orders (this is what corrupted ceFilledQty/
            // peFilledQty to wildly exceed targetQty, observed as e.g.
            // ceFilledQty=780/peFilledQty=2275 against target=130).
            if ((r.ceSym && ctx.hasPending(GAMMA_SHORT_V3_ID, r.ceSym)) ||
                (r.peSym && ctx.hasPending(GAMMA_SHORT_V3_ID, r.peSym))) {
                ctx.log("[GS3] _checkTranches: tranche=" + StrategyBase::str(r.trancheId)
                         + " previous entry batch still pending — skipping resume this cycle");
                return {};
            }
            char buf[128];
            snprintf(buf, sizeof(buf), "RESUME tranche=%d/%lld strike=%.0f trancheQty=%lld ceFilled=%lld peFilled=%lld",
                     r.trancheId, (long long)_p.numTranches, r.strike,
                     (long long)r.trancheQty, (long long)ceFilled, (long long)peFilled);
            Signal sig;
            sig.type       = SignalType::ENTER_STRADDLE;
            sig.strategyId = GAMMA_SHORT_V3_ID;
            sig.priority   = SIG_PRIORITY_ENTRY;
            sig.tsMs       = ctx.nowMs();
            sig.value      = (double)r.trancheId;
            sig.K          = r.strike;      // frozen — do NOT recompute ATM
            sig.spot       = spot;
            sig.reason     = buf;
            ctx.log("[GS3] " + std::string(buf));
            ctx.snapshotOrder(GAMMA_SHORT_V3_ID, spot, 0.0, 0.0, 0.0, 0.0,
                               "ENTER_STRADDLE_RESUME tranche " + std::to_string(r.trancheId));
            // One STATIC slice per signal. The decision caps each leg to
            // entrySliceLots; after it resolves, the next tick/timer emits the
            // next slice from persisted per-tranche progress. This avoids a
            // live-net target that would mistakenly refill hedge buys.
            out.push_back({sig, staticMeta(0)});
            // Only resume ONE tranche per call; don't start later tranches
            // until this independent row is complete.
            return out;
        }

        // No incomplete started tranche — consider starting the next NEW one.
        while ((int)_tranches.size() < (int)_p.numTranches) {
            int n = (int)_tranches.size(); // 0-based index of next tranche to start
            int totalMin = (int)(_p.trancheStartHour * 60 + _p.trancheStartMin
                                 + n * _p.trancheIntervalMin);
            int h = totalMin / 60;
            int m = totalMin % 60;
            if (!ctx.timeReached(h, m)) break; // not time yet; later tranches also not ready

            // Lock spot at tranche 1
            if (_tranches.empty()) _spotAtTranche1 = spot;

            // Find current ATM — frozen into the tranche row from here on.
            double A = _nearestStrike(spot);
            auto itATM = _chain.find(A);
            if (itATM == _chain.end() || !itATM->second.valid()) {
                // chain not ready — skip this tranche (don't advance)
                break;
            }

            int trancheId = (int)_tranches.size() + 1; // 1-based

            double baseQty = (_p.notional > 0 && _spotAtTranche1 > 0)
                           ? (double)_p.notional / _spotAtTranche1 : 0.0;
            SIGNED_LONG targetQty = (baseQty > 0)
                ? ((SIGNED_LONG)(baseQty * trancheId / (double)_p.numTranches)
                   / _p.lotSize) * _p.lotSize
                : 0;
            SIGNED_LONG previousTarget = _tranches.empty() ? 0 : _tranches.back().targetQty;
            SIGNED_LONG trancheQty = std::max<SIGNED_LONG>(0, targetQty - previousTarget);

            TrancheRow row;
            row.trancheId = trancheId;
            row.schedHour = h;
            row.schedMin  = m;
            row.targetQty = targetQty;
            row.trancheQty= trancheQty;
            row.strike    = A;
            row.ceSym     = itATM->second.ceId;
            row.peSym     = itATM->second.peId;
            if (trancheQty <= 0) row.complete = true;
            _tranches.push_back(row);
            if (_trancheCsv.inited()) _trancheCsv.save(_tranches);

            // Lot rounding can make an early row's allocation zero. Persist
            // it as complete and continue instead of repeatedly resuming it.
            if (trancheQty <= 0) continue;

            char buf[128];
            snprintf(buf, sizeof(buf), "tranche=%d/%lld spot=%.2f ATM=%.0f cumulativeTarget=%lld trancheQty=%lld",
                     trancheId, (long long)_p.numTranches, spot, A,
                     (long long)targetQty, (long long)trancheQty);

            Signal sig;
            sig.type       = SignalType::ENTER_STRADDLE;
            sig.strategyId = GAMMA_SHORT_V3_ID;
            sig.priority   = SIG_PRIORITY_ENTRY;
            sig.tsMs       = ctx.nowMs();
            sig.value      = (double)trancheId;
            sig.K          = A;
            sig.spot       = spot;
            sig.reason     = buf;

            ctx.log("[GS3] ENTER tranche " + std::string(buf));
            ctx.snapshotOrder(GAMMA_SHORT_V3_ID, spot, 0.0, 0.0, 0.0, 0.0,
                               "ENTER_STRADDLE tranche " + std::to_string(trancheId));
            out.push_back({sig, staticMeta(0)});
            // Same one-tranche-per-call discipline as the resume path above —
            // the caller (onTick/onTimer) will be invoked again shortly
            // (next tick, or within ~2s via onTimer) to pick up the next one,
            // which naturally reproduces the old back-to-back catch-up
            // behaviour for multiple simultaneously-overdue tranches without
            // firing them all inside one call.
            return out;
        }
        return out;
    }

    bool _allComplete() const {
        for (auto& r : _tranches) if (!r.complete) return false;
        return true;
    }
};
