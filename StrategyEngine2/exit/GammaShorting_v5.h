#pragma once
/**
 * exit/GammaShorting_v5.h
 *
 * Exit-side logic (stop-loss / EOD / time-value squareoff / [TRADE] log +
 * CSV) is identical to exit/GammaShorting_v1.h.
 *
 * The ONE V5-specific addition is the LEG-RACE SYNC in onFill (_syncLegRace).
 * The entry (see decision/GammaShorting_v5.h) rests its ASK-role leg(s); in
 * the asymmetric case the BID-role leg is withheld. The instant a NATURAL
 * resting (ASK) leg records ANY fill (full or partial — onPartialFill notifies
 * onFill() too), this brings the OTHER leg to parity, splitting that leg's
 * pending orders BY SIDE:
 *   - MARKET/bid pending (a catch-up already in flight) is SUBTRACTED — that
 *     qty is already on its way; re-crossing it is what ran 325 -> 455.
 *   - RESTING/ask pending (the leg's own passive order) is NOT counted as
 *     coverage: an equal amount is CANCELLED off it (reducePending) so it
 *     can't also fill, and then the qty is crossed at MARKET.
 * So toCross = gap - marketInFlight. Both-ask: marketInFlight starts at 0, so
 * the other leg's resting is cancelled and the gap crossed at once. Asymmetric:
 * the withheld bid leg has no resting to cancel, so it's simply crossed. Own
 * market catch-ups (tag leg_sync_market) are ignored on re-entry to avoid a
 * ping-pong. Residual risk: a reduce that hits zero is a full cancel, which
 * this book may reject briefly, leaving a small overfill window.
 */
#include "../includes/StrategyBase.h"
#include "../includes/IBlock.h"
#include "../includes/PositionLogger.h"
#include "../includes/ExitHelpers.h"
#include "../strategies/GammaShorting_v5/frontend_params.h"
#include "../strategies/GammaShorting_v5/id.h"
#include "../signal/GammaShorting_v5.h"
#include <map>
#include <algorithm>
#include <cstdlib>
#include <fstream>
#include <ctime>
#include <chrono>

class GammaShortV5Exit : public IExitBlock {
public:
    explicit GammaShortV5Exit(const GammaShortV5Signal& sig)
        : _p(sig.params()), _sig(sig) {}

    int  strategyId() const override { return GAMMA_SHORT_V5_ID; }
    void readParams(StrategyBase&) override {}
    void onSetup(StrategyContext& ctx) override {
        ctx.log("[GS5 Exit] exitAt=" + StrategyBase::str(_p.exitHour)
                 + ":" + StrategyBase::str(_p.exitMin)
                 + " maxLoss=" + StrategyBase::str(_p.maxLossPoints)
                 + " batchLots=" + StrategyBase::str(_p.batchLots));

        // Logs open per ENTRY, on the first fill, inside their own folder:
        //   <base>/GS5/<entryDate>/<entryTime>/trades.csv + position.csv
        // — see _ensureCycleLogs(). Nothing to open here.
    }

    // Open this entry's log folder on the first fill (lazy — the folder is
    // stamped with the ENTRY date/time, not process start).
    void _ensureCycleLogs(StrategyContext& ctx) {
        if (_tradeCsv.is_open()) return;
        std::string dir = LogTree::entryDir("GS5");
        if (dir.empty()) { ctx.log("[GS5 Exit] WARNING: cannot create GS5 log dir"); return; }
        _tradeCsv.open(dir + "/trades.csv", std::ios::out | std::ios::trunc);
        if (_tradeCsv.is_open()) {
            // ONE unified CSV: row_type distinguishes a fill event (TRADE,
            // one row per fill, as before) from a periodic mark-to-market
            // snapshot (TICK, ~1/min while a position is open — see
            // onTimer). delta/gamma/theta/po are the FROZEN signal-time
            // values (unchanged, via OrderSnapshot — meaningless for a TICK
            // row, left blank there); liveDelta/liveGamma/liveTheta/livePo
            // are recomputed fresh every row from the CURRENT market
            // (mark-to-market / "mbm"); legs is every currently-open
            // position, not just the symbol that just filled — see
            // _liveSnapshot().
            _tradeCsv << "timestamp,strategy,row_type,sym,instrument,right,strike,spot,side,qty,price,tag,signal,"
                         "delta,gamma,theta,po,liveDelta,liveGamma,liveTheta,livePo,"
                         "realized,unrealized,cost,total,legs\n";
            _tradeCsv.flush();
            ctx.log("[GS5 Exit] trade log -> " + dir + "/trades.csv");
        } else {
            ctx.log("[GS5 Exit] WARNING: cannot open " + dir + "/trades.csv");
        }
        _posLog.initAt(dir, "position.csv", "GS5");
        _posLog.logParams(_paramLine());
    }

    // ── Tick: stop-loss ───────────────────────────────────────────────────────
    std::vector<std::pair<Signal,SignalMeta>>
    onTick(SIGNED_LONG sym, const std::vector<Position>& pos,
           StrategyContext& ctx) override {
        // Chase the resting entry leg's price with the moving ask — runs
        // BEFORE the pos.empty() gate below, since a leg can have a live
        // resting order with ZERO fills yet (pos is empty at that point,
        // but there's still a price to chase).
        _chaseRestingPrice(sym, ctx);

        // Manual squareoff checkbox — frontend toggle (squareoffGammaShorting5=1),
        // refreshed live by StrategyBase::_applyModify() on a frontend modify.
        // Checked first, takes priority. One-shot: fire once then ignore.
        if (_p.squareoffGammaShortingv5 && !_sqFired) {
            _sqFired = true;
            ctx.log("[GS5 Exit] squareoff triggered from frontend checkbox");
            _snapshotNow(ctx, "squareoff_checkbox");
            return { _make(SignalType::EXIT_SIGNAL, 0, "squareoff checkbox") };
        }

        if (pos.empty()) return {};

        bool isOurSym = false;
        for (auto& p : pos) {
            if (p.sym == sym) { isOurSym = true; break; }
        }
        if (!isOurSym) return {};

        if (_p.maxLossPoints > 0) {
            double pnl = 0;
            for (auto& p : pos)
                pnl += (ctx.mid(p.sym) - p.avgEntryPx) * p.netQty;
            if (pnl < -(double)_p.maxLossPoints) {
                char buf[64];
                snprintf(buf, sizeof(buf), "pnl=%.2f < -%.0f",
                         pnl, (double)_p.maxLossPoints);
                ctx.log("[GS5 Exit] STOP LOSS " + std::string(buf));
                _snapshotNow(ctx, "EXIT_STOP_LOSS");
                return { _make(SignalType::EXIT_STOP_LOSS, pnl, "exit_stop_loss") };
            }
        }

        // DTE < 1 day → exit when remaining time value < theta/10 (same rule as V1).
        double T = ctx.dteYearsOf(_p.symbolIdCE) * 365.0;   // days
        if (T <= 0.0 || T >= 1.0) return {};

        double r    = _p.rate();
        double spot = _sig.atmParitySpot(ctx);
        if (spot <= 0) return {};

        std::vector<OptionLeg> legs;
        double tv = 0.0;
        for (auto& [K, pair] : _sig.chain()) {
            if (pair.ceId) {
                SIGNED_LONG q = ctx.netQty(GAMMA_SHORT_V5_ID, pair.ceId);
                if (q != 0) {
                    double px = ctx.ltp(pair.ceId);
                    if (px > 0) {
                        legs.push_back({px, spot, K, T, r, (double)q, true});
                        if (q < 0) tv += px * std::abs(q);
                    }
                }
            }
            if (pair.peId) {
                SIGNED_LONG q = ctx.netQty(GAMMA_SHORT_V5_ID, pair.peId);
                if (q != 0) {
                    double px = ctx.ltp(pair.peId);
                    if (px > 0) {
                        legs.push_back({px, spot, K, T, r, (double)q, false});
                        if (q < 0) tv += px * std::abs(q);
                    }
                }
            }
        }
        if (legs.empty() || tv <= 0) return {};

        auto pgTv    = ctx.netGreeks(legs);
        double theta = std::abs(pgTv.Thet);
        if (theta <= 0) return {};

        if (tv < theta / 10.0) {
            char buf[80];
            snprintf(buf, sizeof(buf), "TV=%.2f < theta/10=%.2f (DTE=%.2f days)",
                     tv, theta / 10.0, T);
            ctx.log("[GS5 Exit] TIME_VALUE exit: " + std::string(buf));
            double poTv = (std::abs(pgTv.G) > 1e-9) ? pgTv.D / pgTv.G : 0.0;
            ctx.snapshotOrder(GAMMA_SHORT_V5_ID, spot, pgTv.D, pgTv.G, pgTv.Thet, poTv,
                               "EXIT_TIME_VALUE");
            return { _make(SignalType::EXIT_SIGNAL, tv, "exit_eod") };
        }
        return {};
    }

    // ── Timer: EOD + resting-ask reprice ─────────────────────────────────────
    std::vector<std::pair<Signal,SignalMeta>>
    onTimer(const std::vector<Position>& pos, StrategyContext& ctx) override {
        // Reprice whichever entry leg is currently resting (ASK role, see
        // decision/GammaShorting_v5.h) to the CURRENT ask on every 20ms timer
        // tick — not just on market-data ticks. Runs BEFORE the pos.empty()
        // gate below: a leg can have a live resting order with ZERO fills
        // yet (pos empty at that point), and _chaseRestingPrice itself
        // no-ops via hasRestingPending if there's nothing resting for that
        // symbol (e.g. it's the BID/IOC leg, or already fully filled).
        SIGNED_LONG ceSym = _sig.activeTradeCE(), peSym = _sig.activeTradePE();
        if (ceSym) _chaseRestingPrice(ceSym, ctx);
        if (peSym) _chaseRestingPrice(peSym, ctx);

        // Manual squareoff checkbox — checked here too (in addition to onTick)
        // so it responds within the timer interval even with no market ticks.
        if (_p.squareoffGammaShortingv5 && !_sqFired) {
            _sqFired = true;
            ctx.log("[GS5 Exit] squareoff triggered from frontend checkbox (timer)");
            _snapshotNow(ctx, "squareoff_checkbox");
            return { _make(SignalType::EXIT_SIGNAL, 0, "squareoff checkbox") };
        }

        if (pos.empty()) return {};

        // unrealized PnL drifts continuously with the market -- refresh the
        // position logger's net_pnl every timer tick, not just on fills.
        _posLog.updatePosition(GAMMA_SHORT_V5_ID, pos, _totalPnl(pos, ctx), ctx);

        // Periodic mark-to-market TICK row in the SAME unified CSV as
        // onFill's TRADE rows — throttled to ~1/min: onTimer itself fires
        // every ~20ms, and a row every tick (or even every second) would
        // flood the file for no benefit over a 1-minute cadence.
        int64_t nowMs = ctx.nowMs();
        if (_tradeCsv.is_open() && nowMs - _lastTickLogMs >= 60000LL) {
            _lastTickLogMs = nowMs;
            double unrealizedPnl = 0.0;
            for (auto& p : pos)
                if (ctx.mid(p.sym) > 0) unrealizedPnl += ctx.mid(p.sym) * p.netQty;
            double txnBuy  = 0.0003503 * _buyValue;
            double txnSell = 0.0003503 * _sellValue;
            double sebi    = 0.000001  * _sellValue;
            double cost    = 0.0015    * _sellValue + txnBuy + txnSell + sebi
                           + 0.18 * (txnBuy + txnSell + sebi) + 0.00003 * _buyValue;
            double totalPnl = _realizedPnl + unrealizedPnl - cost;
            LiveSnap live = _liveSnapshot(pos, ctx);
            // One field per line, matching the header's column order exactly
            // (25 columns) — deliberately not packed into one literal, so
            // the count can't silently drift out of sync with the header.
            _tradeCsv << _wallClockNow() << ","   // timestamp
                      << "GS5"          << ","    // strategy
                      << "TICK"         << ","    // row_type
                      << ""             << ","    // sym    (n/a for a tick)
                      << ctx.instrumentNameOf(_p.symbolIdCE) << ","    // instrument
                      << ""             << ","    // right  (n/a)
                      << ""             << ","    // strike (n/a)
                      << live.spot      << ","    // spot
                      << ""             << ","    // side   (n/a)
                      << ""             << ","    // qty    (n/a)
                      << ""             << ","    // price  (n/a)
                      << ""             << ","    // tag    (n/a)
                      << ""             << ","    // signal (n/a)
                      << ""             << ","    // delta  (signal-time, n/a for a tick)
                      << ""             << ","    // gamma  (n/a)
                      << ""             << ","    // theta  (n/a)
                      << ""             << ","    // po     (n/a)
                      << live.D         << ","    // liveDelta
                      << live.G         << ","    // liveGamma
                      << live.Th        << ","    // liveTheta
                      << live.po        << ","    // livePo
                      << _realizedPnl   << ","    // realized
                      << unrealizedPnl  << ","    // unrealized
                      << cost           << ","    // cost
                      << totalPnl       << ","    // total
                      << live.legs      << "\n";  // legs
            _tradeCsv.flush();
        }

        double dteDays = ctx.dteYearsOf(_p.symbolIdCE) * 365.0;
        if (dteDays >= 1.0 && ctx.timeReached((int)_p.exitHour, (int)_p.exitMin)) {
            char buf[32];
            snprintf(buf, sizeof(buf), "EOD %lld:%02lld",
                     (long long)_p.exitHour, (long long)_p.exitMin);
            ctx.log("[GS5 Exit] " + std::string(buf));
            _snapshotNow(ctx, "EXIT_EOD");
            return { _make(SignalType::EXIT_EOD, 0, buf) };
        }

        return {};
    }

    std::vector<std::pair<Signal,SignalMeta>>
    onFill(const FillInfo& fi, const std::vector<Position>& pos,
           StrategyContext& ctx) override {
        _ensureCycleLogs(ctx);   // first fill = entry -> open this entry's log folder
        // ── Leg-race sync (V5-only) ───────────────────────────────────────────
        // Run BEFORE the PnL/log bookkeeping below — it only cancels/re-fires
        // orders, it doesn't touch _realizedPnl etc, so ordering vs the rest
        // of this function doesn't matter for correctness, but doing it first
        // means the sync fires as early as possible after the fill.
        ctx.log("ek leg fill hogya");
        _syncLegRace(fi, pos, ctx);

        // Determine buy/sell direction from netQty change
        SIGNED_LONG curQty = 0;
        for (auto& p : pos) if (p.sym == fi.sym) { curQty = p.netQty; break; }
        SIGNED_LONG prevQty = _prevNetQty.count(fi.sym) ? _prevNetQty[fi.sym] : 0;
        bool isBuy = (curQty > prevQty);
        _prevNetQty[fi.sym] = curQty;

        double fillPxR   = fi.fillPx / 100.0;
        double fillValue = fillPxR * fi.fillQty;

        if (isBuy) _buyValue  += fillValue;
        else        _sellValue += fillValue;

        _realizedPnl += isBuy ? -fillValue : fillValue;

        double unrealizedPnl = 0.0;
        for (auto& p : pos)
            if (ctx.mid(p.sym) > 0) {
                unrealizedPnl += ctx.mid(p.sym) * p.netQty;
            }

        double txnBuy  = 0.0003503 * _buyValue;
        double txnSell = 0.0003503 * _sellValue;
        double sebi    = 0.000001  * _sellValue;
        double cost    = 0.0015    * _sellValue
                       + txnBuy + txnSell
                       + sebi
                       + 0.18 * (txnBuy + txnSell + sebi)
                       + 0.00003 * _buyValue;

        double totalPnl = _realizedPnl + unrealizedPnl - cost;

        const char* right = "";
        double strikeK = 0.0;
        for (auto& [K, pair] : _sig.chain()) {
            if (pair.ceId == fi.sym) { right = "CE"; strikeK = K; break; }
            if (pair.peId == fi.sym) { right = "PE"; strikeK = K; break; }
        }

        const OrderSnapshot& snap = ctx.lastOrderSnapshot(GAMMA_SHORT_V5_ID);

        ctx.log("[TRADE] strategy=GS5"
                " sym=" + StrategyBase::str(fi.sym)
                + " right=" + std::string(right)
                + " strike=" + std::to_string(strikeK)
                + " spot=" + std::to_string(snap.spot)
                + " side=" + std::string(isBuy ? "BUY" : "SELL")
                + " qty=" + StrategyBase::str(fi.fillQty)
                + " price=" + std::to_string(fi.fillPx / 100.0)
                + " tag=" + fi.tag
                + " signal=" + snap.signal
                + " delta=" + std::to_string(snap.delta)
                + " gamma=" + std::to_string(snap.gamma)
                + " theta=" + std::to_string(snap.theta)
                + " po=" + std::to_string(snap.po)
                + " realized=" + std::to_string(_realizedPnl)
                + " unrealized=" + std::to_string(unrealizedPnl)
                + " cost=" + std::to_string(cost)
                + " total=" + std::to_string(totalPnl));

        if (_tradeCsv.is_open()) {
            LiveSnap live = _liveSnapshot(pos, ctx);
            _tradeCsv << _wallClockNow() << ",GS5,TRADE,"
                      << fi.sym << "," << ctx.instrumentNameOf(fi.sym) << "," << right << "," << strikeK << "," << snap.spot << ","
                      << (isBuy ? "BUY" : "SELL") << "," << fi.fillQty << ","
                      << (fi.fillPx / 100.0) << "," << fi.tag << "," << snap.signal << ","
                      << snap.delta << "," << snap.gamma << "," << snap.theta << "," << snap.po << ","
                      << live.D << "," << live.G << "," << live.Th << "," << live.po << ","
                      << _realizedPnl << "," << unrealizedPnl << "," << cost << "," << totalPnl << ","
                      << live.legs
                      << "\n";
            _tradeCsv.flush();
        }

        // Update the shared position file's top block with current holdings + PnL.
        _posLog.updatePosition(GAMMA_SHORT_V5_ID, pos, totalPnl, ctx);
        return {};
    }

private:
    const GS5::Params&       _p;
    const GammaShortV5Signal& _sig;
    // Recompute total PnL (same formula as onFill's [TRADE]/CSV log) from
    // scratch given current positions — used to refresh the position logger's
    // net_pnl on every onTimer tick, since unrealized PnL drifts with the
    // market continuously, not just at fill time.
    double _totalPnl(const std::vector<Position>& pos, StrategyContext& ctx) const {
        return ExitHelpers::totalPnl(_realizedPnl, _buyValue, _sellValue, pos, ctx);
    }
    double                  _realizedPnl = 0.0;
    double                  _buyValue    = 0.0;
    double                  _sellValue   = 0.0;
    std::map<SIGNED_LONG, SIGNED_LONG>  _prevNetQty;
    std::ofstream                       _tradeCsv;
    PositionLogger                      _posLog;
    bool                                _sqFired = false;  // one-shot manual squareoff guard
    int64_t                             _lastTickLogMs = 0;   // throttle for onTimer's TICK rows

    // Build the frontend-param snapshot line from the X-macro param list.
    std::string _paramLine() const {
        std::string pl;
#define F(type, name, def) pl += #name "=" + StrategyBase::str(_p.name) + " ";
        GS5_PARAM_LIST(F)
#undef F
        return pl;
    }

    // Shared with every other GS variant + V5_stocks via includes/ExitHelpers.h.
    static std::string _wallClockNow() { return ExitHelpers::wallClockNow(); }

    // Whichever leg this fill belongs to, check the OTHER leg of the same
    // entry pair — if it's now behind, steal exactly the gap qty off its
    // resting order and fill that gap instantly at market. Symmetric: this
    // runs on every fill for either leg, so whichever leg pulls ahead is
    // always the one that triggers the other's catch-up, no matter which
    // order fills arrive in.
    //
    // This leg's OWN resting order is left completely untouched — a DAY
    // order just keeps resting with whatever's left after a partial fill,
    // so it's already correctly "resting for remaining-qty" with no action
    // needed. The other leg's resting order gets SHRUNK by gap (not
    // cancelled outright) via reducePending — a price-preserving replace
    // that reduces only its remaining/unfilled portion — and a separate
    // marketable order for exactly gap is fired alongside it. Net effect:
    // gap qty moves from "resting at ask" to "filled at market" for the
    // laggard, while the rest of its resting order keeps working undisturbed
    // — both legs stay continuously live in the book throughout the entry,
    // never going idle waiting for a batch-boundary retry.
    void _syncLegRace(const FillInfo& fi, const std::vector<Position>& pos,
                      StrategyContext& ctx) {
        // WHITELIST, not a blacklist: leg-sync exists for ONE purpose — a
        // natural resting (ASK) ENTRY fill dragging the other ENTRY leg along.
        // Only the two entry-leg tags may trigger it (set in
        // decision/GammaShorting_v5.h: ce.tag="entry_ce", pe.tag="entry_pe").
        // Everything else returns immediately — hedges, our own leg_sync_market
        // catch-ups (which would otherwise ping-pong the two legs), and above
        // all the EXIT.
        //
        // This used to be a blacklist, which was actively DANGEROUS:
        //   - "squareoff" (the tag _closeReq stamps on EVERY exit order) was
        //     never excluded. The ratio squareoff unwinds the small leg 1x and
        //     the big leg kx per batch, so the big leg keeps a LARGER |netQty|
        //     than the small one through most of the unwind. A fill on the big
        //     leg therefore computed gap = |big| - |small| > 0 and fired
        //     sendAggressive(..., isBuy=false, ...) — a SELL — on the small
        //     leg. The entry legs are SHORT and the exit is BUYING them back,
        //     so that SELL ADDED to the short position mid-exit: leg-sync was
        //     re-opening exactly what the squareoff was closing.
        //   - The blacklist did carry "squareoff checkbox"/"exit_stop_loss"/
        //     "exit_eod", but those are signal REASON strings, not order tags —
        //     no order ever carries them, so they matched nothing.
        // A whitelist makes the safe case the default: any tag added later
        // (new exit type, new hedge variant) cannot silently re-arm this.
        if (fi.tag != "entry_ce" && fi.tag != "entry_pe") return;
        ctx.log("[GS5 sync] leg fill: sym=" + StrategyBase::str(fi.sym)
                 + " +" + StrategyBase::str(fi.fillQty) + " tag=" + fi.tag);

        SIGNED_LONG ceSym = _sig.activeTradeCE(), peSym = _sig.activeTradePE();
        if (!ceSym || !peSym) return;

        SIGNED_LONG other;
        if      (fi.sym == ceSym) other = peSym;
        else if (fi.sym == peSym) other = ceSym;
        else return;   // fill wasn't for either active entry leg (e.g. a hedge leg)

        SIGNED_LONG thisFilled = 0, otherFilled = 0;
        for (auto& p : pos) {
            if (p.sym == fi.sym) thisFilled  = std::abs(p.netQty);
            if (p.sym == other)  otherFilled = std::abs(p.netQty);
        }
        SIGNED_LONG gap = thisFilled - otherFilled;
        if (gap <= 0) return;                                     // other leg not behind

        // Cross EXACTLY this fill's quantity on the other leg — driven off the
        // exchange's incremental fillQty, NOT the recomputed cumulative gap and
        // NOT an async pending count. This is the fix for the double-count:
        //   leg1 fills 130 -> cross 130; leg1 fills 130 again -> cross 130 (not
        //   260). Because we cross fi.fillQty each time, a qty already crossed
        //   by a prior fill is never re-crossed, whether or not that earlier
        //   catch-up has been registered/filled yet (the pending-count approach
        //   double-counted whenever the in-flight catch-up wasn't yet visible).
        // Capped by gap so we never drive the other leg past this leg's own
        // cumulative fill (matters if the other leg has independently caught up
        // via its own resting fill in the meantime). Applies identically to
        // both-ask and ask-bid.
        SIGNED_LONG matchQty = std::min<SIGNED_LONG>(fi.fillQty, gap);
        if (matchQty <= 0) return;

        // Cancel matchQty off the OTHER leg's own RESTING ask order so it can't
        // also fill this qty passively (double-fill). reducePendingResting is
        // resting-specific: it will NOT touch the market catch-up we're about
        // to fire (plain reducePending walks every pending handle and could
        // cancel our own aggressive order). Withheld BID leg has no resting ->
        // no-op. NOTE/known residual: a shrink that hits zero becomes a full
        // cancel, which this book may reject briefly (OrderStatus 0); in that
        // window the un-cancelled remainder can still fill — the one overfill
        // path left, self-healed on the next batch by trackTarget.
        ctx.reducePendingResting(fi.strategyId, other, matchQty);

        ctx.log("[GS5 sync] sym=" + StrategyBase::str(fi.sym)
                 + " +" + StrategyBase::str(fi.fillQty)
                 + " (cum " + StrategyBase::str(thisFilled) + ") ahead of other="
                 + StrategyBase::str(other) + " cum=" + StrategyBase::str(otherFilled)
                 + " gap=" + StrategyBase::str(gap)
                 + " -> cancel-resting+MARKET " + StrategyBase::str(matchQty)
                 + " on other (bid=" + std::to_string(ctx.bid(other))
                 + " ask=" + std::to_string(ctx.ask(other)) + ")");
        ctx.sendAggressive(fi.strategyId, other, /*isBuy=*/false, matchQty, "leg_sync_market");
    }

    // Keep the resting entry leg's price pinned to the current
    // askBidSpreadPct-derived target (see GS5::Params::restingPx) instead of
    // leaving it frozen at whatever ask/bid were when it was first placed —
    // a moving market otherwise leaves a stale, increasingly-unlikely-to-fill
    // resting order behind. No-op unless sym is one of the two active entry
    // legs and it still has a live RESTING order — hasRestingPending (not the
    // plain hasPending) is required here: a MARKET/IOC order (or a squareoff
    // order for the same symbol) is also briefly "pending" between dispatch
    // and fill/cancel confirmation, and replaceOrder-ing a price onto one of
    // those is meaningless at best (see StrategyBase.h's hasRestingPending
    // comment).
    void _chaseRestingPrice(SIGNED_LONG sym, StrategyContext& ctx) {
        SIGNED_LONG ceSym = _sig.activeTradeCE(), peSym = _sig.activeTradePE();
        if (sym != ceSym && sym != peSym) return;
        if (!ctx.hasRestingPending(GAMMA_SHORT_V5_ID, sym)) return;

        // Stop chasing once this leg has already reached its entry target —
        // any qty still resting at that point is STRAY, not wanted exposure
        // (e.g. the leg-race sync's cancel-then-MARKET-catchup in
        // _syncLegRace can race: the cancel fails because the original
        // resting order hasn't been acked by the exchange yet — "Original
        // Order's OrderStatus: 0" — but the MARKET catch-up fires anyway and
        // fills the full target, leaving the never-actually-cancelled
        // resting order live and orphaned). Force-cancel it instead of
        // repricing it forever: repricing an orphan just keeps it live and
        // fillable, which risks a real double-fill on this leg.
        SIGNED_LONG target = _sig.entryTargetQty();
        if (target > 0 && std::abs(ctx.netQty(GAMMA_SHORT_V5_ID, sym)) >= target) {
            SIGNED_LONG stray = ctx.pendingQtyResting(GAMMA_SHORT_V5_ID, sym);
            if (stray > 0) {
                ctx.log("[GS5 chase] sym=" + StrategyBase::str(sym)
                         + " target=" + StrategyBase::str(target)
                         + " already reached (netQty=" + StrategyBase::str(ctx.netQty(GAMMA_SHORT_V5_ID, sym))
                         + ") but " + StrategyBase::str(stray)
                         + " still resting -- force-cancelling orphaned order instead of chasing");
                ctx.reducePendingResting(GAMMA_SHORT_V5_ID, sym, stray);
            }
            return;
        }

        double ask = ctx.ask(sym), bid = ctx.bid(sym);
        if (ask <= 0 || bid <= 0) return;
        double targetPx = _p.restingPx(ask, bid);
        if (targetPx <= 0) return;
        ctx.log("[GS5 chase] sym=" + StrategyBase::str(sym)
                 + " ask=" + std::to_string(ask) + " bid=" + std::to_string(bid)
                 + " askBidSpreadPct=" + StrategyBase::str(_p.askBidSpreadPct)
                 + " -> target resting px=" + std::to_string(targetPx));
        ctx.repriceResting(GAMMA_SHORT_V5_ID, sym, targetPx);
    }

    void _snapshotNow(StrategyContext& ctx, const char* sigName) const {
        ExitHelpers::snapshotOrderNow(ctx, GAMMA_SHORT_V5_ID, _p.symbolIdCE, _p.rate(),
                                       _sig.chain(), _sig.atmParitySpot(ctx), sigName);
    }

    // Live (mark-to-market) portfolio greeks + a compact "every open leg"
    // summary — computed FRESH on every call, unlike snap.* in onFill
    // (which is the value frozen at whatever moment the exit SIGNAL was
    // emitted, possibly much earlier). Feeds the unified CSV's liveDelta/
    // liveGamma/liveTheta/livePo/legs columns for both TRADE and TICK rows.
    using LiveSnap = ExitHelpers::LiveSnap;
    LiveSnap _liveSnapshot(const std::vector<Position>& pos, StrategyContext& ctx) const {
        return ExitHelpers::liveSnapshot(ctx, GAMMA_SHORT_V5_ID, _p.symbolIdCE, _p.rate(),
                                          _sig.chain(), _sig.atmParitySpot(ctx), pos);
    }

    std::pair<Signal,SignalMeta> _make(SignalType t, double val,
                                       const char* reason) const {
        return ExitHelpers::makeExit(GAMMA_SHORT_V5_ID, t, val, reason, (int)_p.batchLots);
    }
};
