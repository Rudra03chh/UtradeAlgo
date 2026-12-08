#pragma once
/**
 * exit/GammaShorting_V5_stocks.h
 *
 * Byte-for-byte identical logic to exit/GammaShorting_v5.h (stop-loss / EOD
 * / time-value squareoff / unified TRADE+TICK trade log / leg-race sync) —
 * see that file for the full writeup. Only the strategy id/params/signal
 * types differ, and the log folder name ("GS5Stocks" instead of "GS5").
 */
#include "../includes/StrategyBase.h"
#include "../includes/IBlock.h"
#include "../includes/PositionLogger.h"
#include "../includes/ExitHelpers.h"
#include "../strategies/GammaShorting_V5_stocks/frontend_params.h"
#include "../strategies/GammaShorting_V5_stocks/id.h"
#include "../signal/GammaShorting_V5_stocks.h"
#include <map>
#include <algorithm>
#include <cstdlib>
#include <fstream>
#include <ctime>
#include <chrono>

class GammaShortV5StocksExit : public IExitBlock {
public:
    explicit GammaShortV5StocksExit(const GammaShortV5StocksSignal& sig)
        : _p(sig.params()), _sig(sig) {}

    int  strategyId() const override { return GAMMA_SHORT_V5_STOCKS_ID; }
    void readParams(StrategyBase&) override {}
    void onSetup(StrategyContext& ctx) override {
        ctx.log("[GS5Stocks Exit] exitAt=" + StrategyBase::str(_p.exitHour)
                 + ":" + StrategyBase::str(_p.exitMin)
                 + " maxLoss=" + StrategyBase::str(_p.maxLossPoints)
                 + " batchLots=" + StrategyBase::str(_p.batchLots));

        // Logs open per ENTRY, on the first fill, inside their own folder:
        //   <base>/GS5Stocks/<entryDate>/<entryTime>/trades.csv + position.csv
        // — see _ensureCycleLogs(). Nothing to open here.
    }

    // Open this entry's log folder on the first fill (lazy — the folder is
    // stamped with the ENTRY date/time, not process start). Sub-dir'd by
    // the traded UNDERLYING's symbol name (e.g. "ABB") — unlike GS5 (one
    // fixed index per instance), one GammaShorting_V5_stocks instance can
    // trade any stock, so the log path must say which one, or two
    // instances on different stocks racing the same day/time would risk
    // colliding the way they used to before this was added:
    //   <base>/GS5Stocks/<symbol>/<date>/<time>/trades.csv + position.csv
    void _ensureCycleLogs(StrategyContext& ctx) {
        if (_tradeCsv.is_open()) return;
        std::string underlying = ctx.instrumentNameOf(_p.symbolIdCE);
        std::string dir = LogTree::entryDir("GS5Stocks", underlying);
        if (dir.empty()) { ctx.log("[GS5Stocks Exit] WARNING: cannot create GS5Stocks log dir"); return; }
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
            ctx.log("[GS5Stocks Exit] trade log -> " + dir + "/trades.csv");
        } else {
            ctx.log("[GS5Stocks Exit] WARNING: cannot open " + dir + "/trades.csv");
        }
        _posLog.initAt(dir, "position.csv", "GS5Stocks");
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

        // Manual squareoff checkbox — frontend toggle, refreshed live by
        // StrategyBase::_applyModify() on a frontend modify. Checked
        // first, takes priority. One-shot: fire once then ignore.
        if (_p.squareoffGammaShortingv5stocks && !_sqFired) {
            _sqFired = true;
            ctx.log("[GS5Stocks Exit] squareoff triggered from frontend checkbox");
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
                ctx.log("[GS5Stocks Exit] STOP LOSS " + std::string(buf));
                _snapshotNow(ctx, "EXIT_STOP_LOSS");
                return { _make(SignalType::EXIT_STOP_LOSS, pnl, "exit_stop_loss") };
            }
        }

        // DTE < 1 day → exit when remaining time value < theta/10 (same rule as V5).
        double T = ctx.dteYearsOf(_p.symbolIdCE) * 365.0;   // days
        if (T <= 0.0 || T >= 1.0) return {};

        double r    = _p.rate();
        double spot = _sig.atmParitySpot(ctx);
        if (spot <= 0) return {};

        std::vector<OptionLeg> legs;
        double tv = 0.0;
        for (auto& [K, pair] : _sig.chain()) {
            if (pair.ceId) {
                SIGNED_LONG q = ctx.netQty(GAMMA_SHORT_V5_STOCKS_ID, pair.ceId);
                if (q != 0) {
                    double px = ctx.ltp(pair.ceId);
                    if (px > 0) {
                        legs.push_back({px, spot, K, T, r, (double)q, true});
                        if (q < 0) tv += px * std::abs(q);
                    }
                }
            }
            if (pair.peId) {
                SIGNED_LONG q = ctx.netQty(GAMMA_SHORT_V5_STOCKS_ID, pair.peId);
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
            ctx.log("[GS5Stocks Exit] TIME_VALUE exit: " + std::string(buf));
            double poTv = (std::abs(pgTv.G) > 1e-9) ? pgTv.D / pgTv.G : 0.0;
            ctx.snapshotOrder(GAMMA_SHORT_V5_STOCKS_ID, spot, pgTv.D, pgTv.G, pgTv.Thet, poTv,
                               "EXIT_TIME_VALUE");
            return { _make(SignalType::EXIT_SIGNAL, tv, "exit_eod") };
        }
        return {};
    }

    // ── Timer: EOD + resting-ask reprice ─────────────────────────────────────
    std::vector<std::pair<Signal,SignalMeta>>
    onTimer(const std::vector<Position>& pos, StrategyContext& ctx) override {
        // Reprice whichever entry leg is currently resting (ASK role, see
        // decision/GammaShorting_V5_stocks.h) to the CURRENT ask on every
        // 20ms timer tick — not just on market-data ticks. Runs BEFORE the
        // pos.empty() gate below: a leg can have a live resting order with
        // ZERO fills yet (pos empty at that point), and _chaseRestingPrice
        // itself no-ops via hasRestingPending if there's nothing resting
        // for that symbol (e.g. it's the BID/IOC leg, or already fully
        // filled).
        SIGNED_LONG ceSym = _sig.activeTradeCE(), peSym = _sig.activeTradePE();
        if (ceSym) _chaseRestingPrice(ceSym, ctx);
        if (peSym) _chaseRestingPrice(peSym, ctx);

        // Manual squareoff checkbox — checked here too (in addition to onTick)
        // so it responds within the timer interval even with no market ticks.
        if (_p.squareoffGammaShortingv5stocks && !_sqFired) {
            _sqFired = true;
            ctx.log("[GS5Stocks Exit] squareoff triggered from frontend checkbox (timer)");
            _snapshotNow(ctx, "squareoff_checkbox");
            return { _make(SignalType::EXIT_SIGNAL, 0, "squareoff checkbox") };
        }

        if (pos.empty()) return {};

        // unrealized PnL drifts continuously with the market -- refresh the
        // position logger's net_pnl every timer tick, not just on fills.
        _posLog.updatePosition(GAMMA_SHORT_V5_STOCKS_ID, pos, _totalPnl(pos, ctx), ctx);

        // Periodic mark-to-market TICK row in the SAME unified CSV as
        // onFill's TRADE rows — throttled to ~1/min: onTimer itself fires
        // every ~20ms, and a row every tick (or even every second) would
        // flood the file for no benefit over a 1-minute cadence.
        int64_t nowMs = ctx.nowMs();
        if (_tradeCsv.is_open() && nowMs - _lastTickLogMs >= 60000LL) {
            _lastTickLogMs = nowMs;

            // Diagnostic ONLY, unrelated to the trade log below — piggybacks
            // on this same 1/min throttle so it's visible continuously
            // throughout the whole run, not just at the moment EOD happens
            // to fire (see the EOD branch further down). This is the exact
            // clock timeReached()/dteYearsOf() actually decide off
            // (::time(nullptr) -> localtime()) — logging it here, well
            // outside the exit condition, lets you directly compare it
            // against whatever timestamp the surrounding log lines show
            // (a platform log-stamping clock/timezone that disagrees with
            // this process's own localtime() would otherwise be invisible
            // until an exit condition unexpectedly fires early/late).
            ctx.log("[GS5Stocks Exit] process localtime now=" + _wallClockNow()
                     + " exitTarget=" + StrategyBase::str(_p.exitHour)
                     + ":" + StrategyBase::str(_p.exitMin)
                     + " dteDays=" + StrategyBase::str(ctx.dteYearsOf(_p.symbolIdCE) * 365.0));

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
                      << "GS5Stocks"    << ","    // strategy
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
            char buf[96];
            // localtime()-observed clock included alongside the configured
            // target — timeReached() decides purely off this process's own
            // ::time(nullptr)/localtime(), which can silently disagree with
            // whatever clock/timezone stamps the surrounding log lines (e.g.
            // a UTC-vs-IST mismatch would make an on-time/late EOD LOOK like
            // it fired hours early when read against the log's own
            // timestamps). Logging it here turns that mismatch into
            // something visible instead of something you have to guess at.
            snprintf(buf, sizeof(buf), "EOD %lld:%02lld (process localtime now=%s)",
                     (long long)_p.exitHour, (long long)_p.exitMin, _wallClockNow().c_str());
            ctx.log("[GS5Stocks Exit] " + std::string(buf));
            _snapshotNow(ctx, "EXIT_EOD");
            return { _make(SignalType::EXIT_EOD, 0, buf) };
        }

        return {};
    }

    std::vector<std::pair<Signal,SignalMeta>>
    onFill(const FillInfo& fi, const std::vector<Position>& pos,
           StrategyContext& ctx) override {
        _ensureCycleLogs(ctx);   // first fill = entry -> open this entry's log folder
        // ── Leg-race sync ─────────────────────────────────────────────────────
        // Run BEFORE the PnL/log bookkeeping below — it only cancels/re-fires
        // orders, it doesn't touch _realizedPnl etc, so ordering vs the rest
        // of this function doesn't matter for correctness, but doing it first
        // means the sync fires as early as possible after the fill.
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

        const OrderSnapshot& snap = ctx.lastOrderSnapshot(GAMMA_SHORT_V5_STOCKS_ID);

        ctx.log("[TRADE] strategy=GS5Stocks"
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
            _tradeCsv << _wallClockNow() << ",GS5Stocks,TRADE,"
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
        _posLog.updatePosition(GAMMA_SHORT_V5_STOCKS_ID, pos, totalPnl, ctx);
        return {};
    }

private:
    const GS5Stocks::Params&       _p;
    const GammaShortV5StocksSignal& _sig;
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
        GS5_STOCKS_PARAM_LIST(F)
#undef F
        pl += "strikeStep(resolved)=" + StrategyBase::str(_p.strikeStep) + " ";
        pl += "lotSize(resolved)=" + StrategyBase::str(_p.lotSize) + " ";
        return pl;
    }

    // Shared with every other GS variant via includes/ExitHelpers.h.
    static std::string _wallClockNow() { return ExitHelpers::wallClockNow(); }

    // Whichever leg this fill belongs to, check the OTHER leg of the same
    // entry pair — if it's now behind, steal exactly the gap qty off its
    // resting order and fill that gap instantly at market. See
    // exit/GammaShorting_v5.h for the full writeup — identical here.
    void _syncLegRace(const FillInfo& fi, const std::vector<Position>& pos,
                      StrategyContext& ctx) {
        // WHITELIST, not a blacklist — see exit/GammaShorting_v5.h's
        // _syncLegRace for the full rationale (a blacklist let the ratio
        // squareoff's "squareoff" tag through, re-opening the position it
        // was closing). Only the two entry-leg tags may trigger this.
        if (fi.tag != "entry_ce" && fi.tag != "entry_pe") return;
        ctx.log("[GS5Stocks sync] leg fill: sym=" + StrategyBase::str(fi.sym)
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

        SIGNED_LONG matchQty = std::min<SIGNED_LONG>(fi.fillQty, gap);
        if (matchQty <= 0) return;

        ctx.reducePendingResting(fi.strategyId, other, matchQty);

        ctx.log("[GS5Stocks sync] sym=" + StrategyBase::str(fi.sym)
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
    // askBidSpreadPct-derived target — see exit/GammaShorting_v5.h for the
    // full writeup, identical here.
    void _chaseRestingPrice(SIGNED_LONG sym, StrategyContext& ctx) {
        SIGNED_LONG ceSym = _sig.activeTradeCE(), peSym = _sig.activeTradePE();
        if (sym != ceSym && sym != peSym) return;
        if (!ctx.hasRestingPending(GAMMA_SHORT_V5_STOCKS_ID, sym)) return;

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
        if (target > 0 && std::abs(ctx.netQty(GAMMA_SHORT_V5_STOCKS_ID, sym)) >= target) {
            SIGNED_LONG stray = ctx.pendingQtyResting(GAMMA_SHORT_V5_STOCKS_ID, sym);
            if (stray > 0) {
                ctx.log("[GS5Stocks chase] sym=" + StrategyBase::str(sym)
                         + " target=" + StrategyBase::str(target)
                         + " already reached (netQty=" + StrategyBase::str(ctx.netQty(GAMMA_SHORT_V5_STOCKS_ID, sym))
                         + ") but " + StrategyBase::str(stray)
                         + " still resting -- force-cancelling orphaned order instead of chasing");
                ctx.reducePendingResting(GAMMA_SHORT_V5_STOCKS_ID, sym, stray);
            }
            return;
        }

        double ask = ctx.ask(sym), bid = ctx.bid(sym);
        if (ask <= 0 || bid <= 0) return;
        double targetPx = _p.restingPx(ask, bid);
        if (targetPx <= 0) return;
        ctx.log("[GS5Stocks chase] sym=" + StrategyBase::str(sym)
                 + " ask=" + std::to_string(ask) + " bid=" + std::to_string(bid)
                 + " askBidSpreadPct=" + StrategyBase::str(_p.askBidSpreadPct)
                 + " -> target resting px=" + std::to_string(targetPx));
        ctx.repriceResting(GAMMA_SHORT_V5_STOCKS_ID, sym, targetPx);
    }

    void _snapshotNow(StrategyContext& ctx, const char* sigName) const {
        ExitHelpers::snapshotOrderNow(ctx, GAMMA_SHORT_V5_STOCKS_ID, _p.symbolIdCE, _p.rate(),
                                       _sig.chain(), _sig.atmParitySpot(ctx), sigName);
    }

    // Live (mark-to-market) portfolio greeks + a compact "every open leg"
    // summary — see exit/GammaShorting_v5.h's _liveSnapshot for the full
    // writeup, identical here.
    using LiveSnap = ExitHelpers::LiveSnap;
    LiveSnap _liveSnapshot(const std::vector<Position>& pos, StrategyContext& ctx) const {
        return ExitHelpers::liveSnapshot(ctx, GAMMA_SHORT_V5_STOCKS_ID, _p.symbolIdCE, _p.rate(),
                                          _sig.chain(), _sig.atmParitySpot(ctx), pos);
    }

    std::pair<Signal,SignalMeta> _make(SignalType t, double val,
                                       const char* reason) const {
        return ExitHelpers::makeExit(GAMMA_SHORT_V5_STOCKS_ID, t, val, reason, (int)_p.batchLots);
    }
};
