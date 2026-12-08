#pragma once
/**
 * exit/GammaShorting_v2.h
 *
 * Exit conditions:
 *
 *   onTick  → EXIT_SIGNAL     squareoffGammaShorting2=1 (manual, highest priority)
 *           → EXIT_STOP_LOSS  when unrealized PnL < -maxLoss (2L default)
 *           → EXIT_SIGNAL     DTE < 1 day AND time_value < |portfolio_theta| / 10
 *
 *   onTimer → EXIT_EOD        at exitHour:exitMin (default 15:20), only for DTE >= 1
 *
 * DTE < 1 logic:
 *   TV = sum of current LTPs for all short option positions
 *   theta = |portfolio_theta| from net Greeks across all held legs
 *   Exit when TV < theta / 10 — premium remaining is less than 1/10th
 *   of the daily theta earned, so holding risk exceeds remaining reward.
 *
 * Note: portfolio theta from GreeksComp uses T in days (T*365 convention
 * from V1 hedge block), so theta is also in per-day units consistently.
 */
#include "../includes/StrategyBase.h"
#include "../includes/IBlock.h"
#include "../includes/PositionLogger.h"
#include "../includes/ExitHelpers.h"
#include "../strategies/GammaShorting_v2/frontend_params.h"
#include "../strategies/GammaShorting_v2/id.h"
#include "../signal/GammaShorting_v2.h"
#include "../../../Logger/FillLogger.h"
#include <map>
#include <fstream>
#include <ctime>
#include <chrono>

class GammaShortV2Exit : public IExitBlock {
public:
    explicit GammaShortV2Exit(GammaShortV2Signal& sig)
        : _p(sig.params()), _sig(sig) {}

    int  strategyId() const override { return GAMMA_SHORT_V2_ID; }
    void readParams(StrategyBase&) override {}
    void onSetup(StrategyContext& ctx) override {
        ctx.log("[GS2 Exit] exitAt=" + StrategyBase::str(_p.exitHour)
                 + ":" + StrategyBase::str(_p.exitMin)
                 + " (DTE>=1 only)"
                 + " maxLoss=" + StrategyBase::str(_p.maxLoss)
                 + " TV<theta/10 for DTE<1");

        // Logs open per ENTRY, on the first fill, inside their own folder:
        //   <base>/GS2/<entryDate>/<entryTime>/trades.csv + position.csv
        // — see _ensureCycleLogs(). Nothing to open here.

        // Per-fill trade log (INSTRUMENT/SYMBOL/EXPIRY/.../APP ORDERID/
        // EXCHANGEORDERID) — one daily file, <base>/GS2/<YYYYMMDD>/fills.csv,
        // appended to on every fill (see logFill() in onFill below).
        if (_fillLog.init("GS2")) {
            ctx.log("[GS2 Exit] fill log -> " + _fillLog.path());
        } else {
            ctx.log("[GS2 Exit] WARNING: cannot open fills.csv");
        }
    }

    // Open this entry's log folder on the first fill (lazy — the folder is
    // stamped with the ENTRY date/time, not process start).
    void _ensureCycleLogs(StrategyContext& ctx) {
        if (_tradeCsv.is_open()) return;
        std::string dir = LogTree::entryDir("GS2");
        if (dir.empty()) { ctx.log("[GS2 Exit] WARNING: cannot create GS2 log dir"); return; }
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
            ctx.log("[GS2 Exit] trade log -> " + dir + "/trades.csv");
        } else {
            ctx.log("[GS2 Exit] WARNING: cannot open " + dir + "/trades.csv");
        }
        _posLog.initAt(dir, "position.csv", "GS2");
        _posLog.logParams(_paramLine());
    }

    std::vector<std::pair<Signal, SignalMeta>>
    onTick(SIGNED_LONG sym, const std::vector<Position>& pos,
           StrategyContext& ctx) override {

        // Manual squareoff checkbox — frontend toggle (squareoffGammaShorting2=1),
        // refreshed live by StrategyBase::_applyModify() on a frontend modify.
        // Checked first, takes priority. One-shot: fire once then ignore.
        if (_p.squareoffGammaShortingv2 && !_sqFired) {
            _sqFired = true;
            ctx.log("[GS2 Exit] squareoff triggered from frontend checkbox");
            return { _make(SignalType::EXIT_SIGNAL, 0, "squareoff checkbox") };
        }

        if (pos.empty()) return {};

        // Only evaluate on ticks from our held symbols
        bool isOurSym = false;
        for (auto& p : pos) {
            if (p.sym == sym) { isOurSym = true; break; }
        }
        if (!isOurSym) return {};

        // Stop-loss: unrealized PnL across all legs
        if (_p.maxLoss > 0) {
            double pnl = 0;
            for (auto& p : pos)
                pnl += (ctx.mid(p.sym) - p.avgEntryPx) * p.netQty;
            if (pnl < -(double)_p.maxLoss) {
                char buf[64];
                snprintf(buf, sizeof(buf), "pnl=%.2f < -%.0f",
                         pnl, (double)_p.maxLoss);
                ctx.log("[GS2 Exit] STOP LOSS " + std::string(buf));
                _snapshotNow(ctx, "EXIT_STOP_LOSS");
                return {_make(SignalType::EXIT_STOP_LOSS, pnl, buf)};
            }
        }

        // DTE < 1 day: exit when time_value < |theta| / 10
        double T = ctx.dteYearsOf(_p.symbolIdCE);
        T *= 365.0;
        if (T >= 1.0) return {}; // timer handles DTE >= 1 day

        double anchorK = ctx.strikeOf(_p.symbolIdCE);
        double r       = _p.rate();
        double spot    = ctx.spotFromParity(_p.symbolIdCE, _p.symbolIdPE,
                                            anchorK, r, T);
        if (spot <= 0) return {};

        // Build leg list and accumulate time value (sum of premiums of short legs)
        std::vector<OptionLeg> legs;
        double tv = 0.0;
        for (auto& [K, pair] : _sig.chain()) {
            if (pair.ceId) {
                SIGNED_LONG q = ctx.netQty(GAMMA_SHORT_V2_ID, pair.ceId);
                if (q != 0) {
                    double px = ctx.ltp(pair.ceId);
                    if (px > 0) {
                        legs.push_back({px, spot, K, T, r, (double)q, true});
                        if (q < 0) tv += px * std::abs(q);
                    }
                }
            }
            if (pair.peId) {
                SIGNED_LONG q = ctx.netQty(GAMMA_SHORT_V2_ID, pair.peId);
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

        double threshold = theta / 10.0;
        if (tv < threshold) {
            char buf[80];
            snprintf(buf, sizeof(buf), "TV=%.2f < theta/10=%.2f (DTE=%.2f days)",
                     tv, threshold, T);
            ctx.log("[GS2 Exit] TIME_VALUE exit: " + std::string(buf));
            double poTv = (std::abs(pg.G) > 1e-9) ? pg.D / pg.G : 0.0;
            ctx.snapshotOrder(GAMMA_SHORT_V2_ID, spot, pg.D, pg.G, pg.Thet, poTv,
                               "EXIT_TIME_VALUE");
            return {_make(SignalType::EXIT_SIGNAL, tv, buf)};
        }

        return {};
    }

    std::vector<std::pair<Signal, SignalMeta>>
    onTimer(const std::vector<Position>& pos, StrategyContext& ctx) override {
        // Manual squareoff checkbox — checked here too so it responds within
        // the timer interval even with no market ticks arriving.
        if (_p.squareoffGammaShortingv2 && !_sqFired) {
            _sqFired = true;
            ctx.log("[GS2 Exit] squareoff triggered from frontend checkbox (timer)");
            return { _make(SignalType::EXIT_SIGNAL, 0, "squareoff checkbox") };
        }

        if (pos.empty()) return {};

        // unrealized PnL drifts continuously with the market -- refresh the
        // position logger's net_pnl every timer tick, not just on fills.
        _posLog.updatePosition(GAMMA_SHORT_V2_ID, pos, _totalPnl(pos, ctx), ctx);
        _sig.saveLegPositions(pos, ctx);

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
                      << "GS2"          << ","    // strategy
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

        if (!ctx.timeReached((int)_p.exitHour, (int)_p.exitMin)) return {};

        char buf[32];
        snprintf(buf, sizeof(buf), "EOD %lld:%02lld",
                 (long long)_p.exitHour, (long long)_p.exitMin);
        ctx.log("[GS2 Exit] " + std::string(buf));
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

        _fillLog.logFill(fi, isBuy, ctx);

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
        const OrderSnapshot& snap = ctx.lastOrderSnapshot(GAMMA_SHORT_V2_ID);

        ctx.log("[TRADE] strategy=GS2"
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
            _tradeCsv << _wallClockNow() << ",GS2,TRADE,"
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

        _posLog.updatePosition(GAMMA_SHORT_V2_ID, pos, totalPnl, ctx);
        // No pos.empty() guard here (unlike onTimer above) — a fill that
        // brings the position to flat (e.g. squareoff's closing fill) must
        // still write the now-EMPTY straddle/hedge CSVs, so a restart right
        // after correctly recovers "flat", not stale non-zero rows from the
        // last time this was written.
        _sig.saveLegPositions(pos, ctx);
        return {};
    }

private:
    const GS2::Params&  _p;
    GammaShortV2Signal& _sig;
    bool                _sqFired = false;  // one-shot manual squareoff guard
    FillLogger          _fillLog;          // fills.csv — see onSetup/onFill
    // Recompute total PnL (same formula as onFill's [TRADE]/CSV log) from
    // scratch given current positions — used to refresh the position logger's
    // net_pnl on every onTimer tick, since unrealized PnL drifts with the
    // market continuously, not just at fill time.
    double _totalPnl(const std::vector<Position>& pos, StrategyContext& ctx) const {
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
        GS2_PARAM_LIST(F)
#undef F
        return pl;
    }

    // Shared with every other GS variant + V5_stocks via includes/ExitHelpers.h.
    static std::string _wallClockNow() { return ExitHelpers::wallClockNow(); }

    // Fresh spot/portfolio-greeks/points-out snapshot, taken at the moment
    // an exit signal is emitted — read back later by onFill so the [TRADE]
    // log shows what justified the trade.
    void _snapshotNow(StrategyContext& ctx, const char* sigName) const {
        ExitHelpers::snapshotOrderNow(ctx, GAMMA_SHORT_V2_ID, _p.symbolIdCE, _p.rate(),
                                       _sig.chain(), _sig.atmParitySpot(ctx), sigName);
    }

    // Live (mark-to-market) portfolio greeks + a compact "every open leg"
    // summary — computed FRESH on every call, unlike snap.* in onFill
    // (which is the value frozen at whatever moment the exit SIGNAL was
    // emitted, possibly much earlier). Feeds the unified CSV's liveDelta/
    // liveGamma/liveTheta/livePo/legs columns for both TRADE and TICK rows.
    using LiveSnap = ExitHelpers::LiveSnap;
    LiveSnap _liveSnapshot(const std::vector<Position>& pos, StrategyContext& ctx) const {
        return ExitHelpers::liveSnapshot(ctx, GAMMA_SHORT_V2_ID, _p.symbolIdCE, _p.rate(),
                                          _sig.chain(), _sig.atmParitySpot(ctx), pos);
    }

    std::pair<Signal, SignalMeta> _make(SignalType t, double val,
                                         const char* reason) const {
        return ExitHelpers::makeExit(GAMMA_SHORT_V2_ID, t, val, reason, (int)_p.batchLots);
    }
};
