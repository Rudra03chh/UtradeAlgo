#pragma once
/**
 * exit/GammaShorting_v3.h
 *
 * Same exit logic as V2:
 *   onTick  → EXIT_SIGNAL     squareoffGammaShorting3=1 (manual)
 *           → EXIT_STOP_LOSS  when PnL < -maxLoss
 *           → EXIT_SIGNAL     DTE < 1 day AND time_value < |theta| / 10
 *   onTimer → EXIT_EOD        at exitHour:exitMin, only for DTE >= 1 day
 */
#include "../includes/StrategyBase.h"
#include "../includes/IBlock.h"
#include "../includes/PositionLogger.h"
#include "../includes/ExitHelpers.h"
#include "../strategies/GammaShorting_v3/frontend_params.h"
#include "../strategies/GammaShorting_v3/id.h"
#include "../signal/GammaShorting_v3.h"
#include <map>
#include <fstream>
#include <ctime>
#include <chrono>

class GammaShortV3Exit : public IExitBlock {
public:
    // Non-const: onFill/onTimer call _sig.updateTrancheProgress() to persist
    // per-tranche fill state to tranche_position.csv (see
    // signal/GammaShorting_v3.h) — same pattern as GammaShortSignal's
    // saveLegPositions() in signal/GammaShorting_v1.h.
    explicit GammaShortV3Exit(GammaShortV3Signal& sig)
        : _p(sig.params()), _sig(sig) {}

    int  strategyId() const override { return GAMMA_SHORT_V3_ID; }
    void readParams(StrategyBase&) override {}
    void onSetup(StrategyContext& ctx) override {
        ctx.log("[GS3 Exit] exitAt=" + StrategyBase::str(_p.exitHour)
                 + ":" + StrategyBase::str(_p.exitMin)
                 + " (DTE>=1) maxLoss=" + StrategyBase::str(_p.maxLoss)
                 + " TV<theta/10 for DTE<1");

        // Logs open per ENTRY, on the first fill, inside their own folder:
        //   <base>/GS3/<entryDate>/<entryTime>/trades.csv + position.csv
        // — see _ensureCycleLogs(). Nothing to open here.
    }

    // Open this entry's log folder on the first fill (lazy — the folder is
    // stamped with the ENTRY date/time, not process start).
    void _ensureCycleLogs(StrategyContext& ctx) {
        if (_tradeCsv.is_open()) return;
        std::string dir = LogTree::entryDir("GS3");
        if (dir.empty()) { ctx.log("[GS3 Exit] WARNING: cannot create GS3 log dir"); return; }
        _tradeCsv.open(dir + "/trades.csv", std::ios::out | std::ios::trunc);
        if (_tradeCsv.is_open()) {
            // ONE unified CSV: row_type distinguishes a fill event (TRADE,
            // one row per fill, as before) from a periodic mark-to-market
            // snapshot (TICK, ~1/sec while a position is open — see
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
            ctx.log("[GS3 Exit] trade log -> " + dir + "/trades.csv");
        } else {
            ctx.log("[GS3 Exit] WARNING: cannot open " + dir + "/trades.csv");
        }
        _posLog.initAt(dir, "position.csv", "GS3");
        _posLog.logParams(_paramLine());
    }

    std::vector<std::pair<Signal, SignalMeta>>
    onTick(SIGNED_LONG sym, const std::vector<Position>& pos,
           StrategyContext& ctx) override {

        // Manual squareoff checkbox — frontend toggle (squareoffGammaShorting3=1),
        // refreshed live by StrategyBase::_applyModify(). One-shot.
        if (_p.squareoffGammaShortingv3 && !_sqFired) {
            _sqFired = true;
            ctx.log("[GS3 Exit] squareoff triggered from frontend checkbox");
            return { _make(SignalType::EXIT_SIGNAL, 0, "squareoff checkbox") };
        }

        if (pos.empty()) return {};

        bool isOurSym = false;
        for (auto& p : pos) {
            if (p.sym == sym) { isOurSym = true; break; }
        }
        if (!isOurSym) return {};

        // Use the two persisted virtual books. Netting a hedge BUY against
        // tranche SELLs first would lose their independent entry prices.
        if (_p.maxLoss > 0) {
            double pnl = 0;
            bool pnlReady = _sig.combinedPositionPnl(ctx, pnl);
            if (pnlReady && pnl < -(double)_p.maxLoss) {
                char buf[64];
                snprintf(buf, sizeof(buf), "pnl=%.2f < -%.0f",
                         pnl, (double)_p.maxLoss);
                ctx.log("[GS3 Exit] STOP LOSS " + std::string(buf));
                _snapshotNow(ctx, "EXIT_STOP_LOSS");
                return {_make(SignalType::EXIT_STOP_LOSS, pnl, buf)};
            }
        }

        // DTE < 1 day: TV < theta/10
        double T = ctx.dteYearsOf(_p.symbolIdCE);
        T *= 365.0;
        if (T >= 1.0) return {};

        double r    = _p.rate();
        // Spot: future price → nearest strike (ATM) → put-call parity there.
        double spot = _sig.atmParitySpot(ctx);
        if (spot <= 0) return {};

        std::vector<OptionLeg> legs;
        double tv = 0.0;
        for (auto& [K, pair] : _sig.chain()) {
            if (pair.ceId) {
                SIGNED_LONG q = ctx.netQty(GAMMA_SHORT_V3_ID, pair.ceId);
                if (q != 0) {
                    double px = ctx.ltp(pair.ceId);
                    if (px > 0) {
                        legs.push_back({px, spot, K, T, r, (double)q, true});
                        if (q < 0) tv += px * std::abs(q);
                    }
                }
            }
            if (pair.peId) {
                SIGNED_LONG q = ctx.netQty(GAMMA_SHORT_V3_ID, pair.peId);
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

        auto pg    = ctx.netGreeks(legs);
        double theta = std::abs(pg.Thet);
        if (theta <= 0) return {};

        if (tv < theta / 10.0) {
            char buf[80];
            snprintf(buf, sizeof(buf), "TV=%.2f < theta/10=%.2f (DTE=%.2f days)",
                     tv, theta / 10.0, T);
            ctx.log("[GS3 Exit] TIME_VALUE exit: " + std::string(buf));
            double poTv = (std::abs(pg.G) > 1e-9) ? pg.D / pg.G : 0.0;
            ctx.snapshotOrder(GAMMA_SHORT_V3_ID, spot, pg.D, pg.G, pg.Thet, poTv,
                               "EXIT_TIME_VALUE");
            return {_make(SignalType::EXIT_SIGNAL, tv, buf)};
        }
        return {};
    }

    std::vector<std::pair<Signal, SignalMeta>>
    onTimer(const std::vector<Position>& pos, StrategyContext& ctx) override {
        // Manual squareoff checkbox — checked here too so it responds within
        // the timer interval even with no market ticks arriving.
        if (_p.squareoffGammaShortingv3 && !_sqFired) {
            _sqFired = true;
            ctx.log("[GS3 Exit] squareoff triggered from frontend checkbox (timer)");
            return { _make(SignalType::EXIT_SIGNAL, 0, "squareoff checkbox") };
        }

        if (pos.empty()) return {};

        // unrealized PnL drifts continuously with the market -- refresh the
        // position logger's net_pnl every timer tick, not just on fills.
        _posLog.updatePosition(GAMMA_SHORT_V3_ID, pos, _totalPnl(pos, ctx), ctx);
        // No periodic tranche-progress re-sync here (unlike the old
        // updateTrancheProgress, which re-read live netQty every timer
        // tick): tranche_position.csv's ceFilledQty/peFilledQty are now
        // ENTRY-fill-only counters, updated exactly at each entry fill via
        // recordEntryFill (see onFill below) — a periodic live-netQty
        // refresh would re-introduce the bug this design fixes (a hedge
        // close lowering netQty must never look like "tranche incomplete").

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
                      << "GS3"          << ","    // strategy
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

        // The 15:20 EOD exit applies only for DTE>=1. On expiry day (DTE<1) the
        // exit is driven by TV<theta/10 in onTick instead, so skip the timer.
        double dteDays = ctx.dteYearsOf(_p.symbolIdCE) * 365.0;
        if (dteDays < 1.0) return {};

        if (!ctx.timeReached((int)_p.exitHour, (int)_p.exitMin)) return {};

        char buf[32];
        snprintf(buf, sizeof(buf), "EOD %lld:%02lld",
                 (long long)_p.exitHour, (long long)_p.exitMin);
        ctx.log("[GS3 Exit] " + std::string(buf));
        _snapshotNow(ctx, "EXIT_EOD");
        return {_make(SignalType::EXIT_EOD, 0, buf)};
    }

    std::vector<std::pair<Signal, SignalMeta>>
    onFill(const FillInfo& fi, const std::vector<Position>& pos,
           StrategyContext& ctx) override {
        _ensureCycleLogs(ctx);   // first fill = entry -> open this entry's log folder
        SIGNED_LONG curQty = 0;
        for (auto& p : pos) if (p.sym == fi.sym) { curQty = p.netQty; break; }
        SIGNED_LONG prevQty = _prevNetQty.count(fi.sym) ? _prevNetQty[fi.sym] : 0;
        bool isBuy = (curQty > prevQty);
        _prevNetQty[fi.sym] = curQty;

        double fillValue = (fi.fillPx / 100.0) * fi.fillQty;
        if (isBuy) _buyValue  += fillValue;
        else        _sellValue += fillValue;

        // Realized PnL = cumulative cash flow from trading (buy = cash out,
        // sell = cash in), updated on every fill — no avg-price/close
        // bookkeeping needed. Unrealized PnL = mark-to-market VALUE of the
        // current portfolio (currentPrice * netQty). cashflow + portfolio
        // value is an equivalent, simpler decomposition of total PnL than
        // realized(on-close)/unrealized(vs-avgPx) — same total either way.
        _realizedPnl += isBuy ? -fillValue : fillValue;

        double unrealizedPnl = 0.0;
        for (auto& p : pos)
            if (ctx.mid(p.sym) > 0)
                unrealizedPnl += ctx.mid(p.sym) * p.netQty;

        double txnBuy  = 0.0003503 * _buyValue;
        double txnSell = 0.0003503 * _sellValue;
        double sebi    = 0.000001  * _sellValue;
        double cost    = 0.0015    * _sellValue
                       + txnBuy + txnSell
                       + sebi
                       + 0.18 * (txnBuy + txnSell + sebi)
                       + 0.00003 * _buyValue;

        double totalPnl = _realizedPnl + unrealizedPnl - cost;

        // Resolve CE/PE + strike for this fill's symbol from the chain.
        const char* right = "";
        double strikeK = 0.0;
        for (auto& [K, pair] : _sig.chain()) {
            if (pair.ceId == fi.sym) { right = "CE"; strikeK = K; break; }
            if (pair.peId == fi.sym) { right = "PE"; strikeK = K; break; }
        }

        // Spot/greeks/signal at order-time — read back from the snapshot
        // taken when the order-generating signal was emitted, not a fresh
        // recompute here at fill time. See includes/OrderSnapshot.h.
        const OrderSnapshot& snap = ctx.lastOrderSnapshot(GAMMA_SHORT_V3_ID);

        ctx.log("[TRADE] strategy=GS3"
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
            _tradeCsv << _wallClockNow() << ",GS3,TRADE,"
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

        _posLog.updatePosition(GAMMA_SHORT_V3_ID, pos, totalPnl, ctx);

        // Discriminate by tag so entry fills and hedge-close fills go into
        // the right persistence file — see signal/GammaShorting_v3.h's
        // recordEntryFill/recordHedgeClose for why these must NOT be
        // conflated: an entry fill grows a tranche's permanent progress
        // counter (tranche_position.csv), while a hedge close is only ever
        // logged (hedge_position.csv) and must NEVER decrement that counter
        // — otherwise a restart would see the tranche as "incomplete" and
        // try to rebuild the exact qty hedge deliberately closed. A
        // squareoff close (tag="gs3_squareoff") intentionally updates
        // neither — squareoff is a terminal exit, not a resumable state.
        if (fi.tag == "gs3_entry_ce") {
            _sig.recordEntryFill(true, fi.fillQty, fi.fillPx, ctx);
        } else if (fi.tag == "gs3_entry_pe") {
            _sig.recordEntryFill(false, fi.fillQty, fi.fillPx, ctx);
        } else if (fi.tag == "gs3_hedge_close_ce" || fi.tag == "gs3_hedge_close_pe") {
            _sig.recordHedgeClose(fi.sym, fi.fillQty, fi.fillPx, ctx);
        }
        return {};
    }

private:
    const GS3::Params&  _p;
    bool                _sqFired = false;  // one-shot manual squareoff guard
    GammaShortV3Signal& _sig;
    // Prefer the restart-safe separated tranche+hedge books. Legacy files
    // without averages fall back to the live-process cash-flow calculation.
    double _totalPnl(const std::vector<Position>& pos, StrategyContext& ctx) const {
        double pnl = 0.0;
        if (_sig.combinedPositionPnl(ctx, pnl)) return pnl;
        return ExitHelpers::totalPnl(_realizedPnl, _buyValue, _sellValue, pos, ctx);
    }
    double                    _realizedPnl = 0.0;
    double                    _buyValue    = 0.0;
    double                    _sellValue   = 0.0;
    std::map<SIGNED_LONG, SIGNED_LONG>  _prevNetQty;
    std::ofstream                       _tradeCsv;
    PositionLogger                      _posLog;
    int64_t                             _lastTickLogMs = 0;   // throttle for onTimer's TICK rows

    std::string _paramLine() const {
        std::string pl;
#define F(type, name, def) pl += #name "=" + StrategyBase::str(_p.name) + " ";
        GS3_PARAM_LIST(F)
#undef F
        return pl;
    }

    // Shared with every other GS variant + V5_stocks via includes/ExitHelpers.h.
    static std::string _wallClockNow() { return ExitHelpers::wallClockNow(); }

    // Fresh spot/portfolio-greeks/points-out snapshot, taken at the moment
    // an exit signal is emitted — read back later by onFill so the [TRADE]
    // log shows what justified the trade.
    void _snapshotNow(StrategyContext& ctx, const char* sigName) const {
        ExitHelpers::snapshotOrderNow(ctx, GAMMA_SHORT_V3_ID, _p.symbolIdCE, _p.rate(),
                                       _sig.chain(), _sig.atmParitySpot(ctx), sigName);
    }

    // Live (mark-to-market) portfolio greeks + a compact "every open leg"
    // summary — computed FRESH on every call, unlike snap.* in onFill
    // (which is the value frozen at whatever moment the exit SIGNAL was
    // emitted, possibly much earlier). Feeds the unified CSV's liveDelta/
    // liveGamma/liveTheta/livePo/legs columns for both TRADE and TICK rows.
    using LiveSnap = ExitHelpers::LiveSnap;
    LiveSnap _liveSnapshot(const std::vector<Position>& pos, StrategyContext& ctx) const {
        return ExitHelpers::liveSnapshot(ctx, GAMMA_SHORT_V3_ID, _p.symbolIdCE, _p.rate(),
                                          _sig.chain(), _sig.atmParitySpot(ctx), pos);
    }

    std::pair<Signal, SignalMeta> _make(SignalType t, double val,
                                         const char* reason) const {
        return ExitHelpers::makeExit(GAMMA_SHORT_V3_ID, t, val, reason, (int)_p.batchLots);
    }
};
