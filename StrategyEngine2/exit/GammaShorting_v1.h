#pragma once
/**
 * exit/GammaShorting.h
 *
 * Emits DYNAMIC exit signals into the priority queue.
 * Decision block's onExecute() generates the actual squareoff orders.
 *
 *   onTick  → EXIT_MANUAL     squareoffGammaShorting=1 toggled from frontend (checked first)
 *           → EXIT_STOP_LOSS  when PnL < -maxLossPoints
 *   onTimer → EXIT_EOD        at exitHour:exitMin
 *
 * batchLots from params controls lots-per-execution-step.
 */
#include "../includes/StrategyBase.h"
#include "../includes/IBlock.h"
#include "../includes/PositionLogger.h"
#include "../includes/ExitHelpers.h"
#include "../strategies/GammaShorting_v1/frontend_params.h"
#include "../strategies/GammaShorting_v1/id.h"
#include "../signal/GammaShorting_v1.h"
#include <map>
#include <algorithm>
#include <cstdlib>
#include <fstream>
#include <ctime>
#include <chrono>

class GammaShortExit : public IExitBlock {
public:
    explicit GammaShortExit(GammaShortSignal& sig)
        : _p(sig.params()), _sig(sig) {}

    int  strategyId() const override { return GAMMA_SHORT_V1_ID; }
    void readParams(StrategyBase&) override {}
    void onSetup(StrategyContext& ctx) override {
        ctx.log("[GS Exit] exitAt=" + StrategyBase::str(_p.exitHour)
                 + ":" + StrategyBase::str(_p.exitMin)
                 + " maxLoss=" + StrategyBase::str(_p.maxLossPoints)
                 + " batchLots=" + StrategyBase::str(_p.batchLots));

        // Position persistence: ONE daily file, OWNED by the signal block
        // (_sig.posLogger() — see signal/GammaShorting_v1.h::onSetup for why:
        // it's the block with all the recovery-relevant state, and every
        // other block already holds a const& to it). Nothing to init here —
        // by the time this runs the signal block's onSetup has already
        // initDaily()'d it (StrategyBase::addSignal() wires signal blocks
        // first). logParams() below just needs it to already be inited.

        // Trade CSV: still one fresh file per ENTRY cycle (unlike position
        // log, this is an append-only per-fill record, not restart state —
        // a new folder per entry keeps each day's fills grouped by when the
        // straddle was actually built, and _ensureCycleLogs() opens it lazily
        // on the first fill exactly as before).
    }

    // Open this entry's trade-CSV folder on the first fill (lazy — the
    // folder is stamped with the ENTRY date/time, not process start).
    void _ensureCycleLogs(StrategyContext& ctx) {
        if (_tradeCsv.is_open()) return;
        std::string dir = LogTree::entryDir("GS1");
        if (dir.empty()) { ctx.log("[GS Exit] WARNING: cannot create GS1 log dir"); return; }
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
            ctx.log("[GS Exit] trade log -> " + dir + "/trades.csv");
        } else {
            ctx.log("[GS Exit] WARNING: cannot open " + dir + "/trades.csv");
        }
        if (_sig.posLogger().inited()) _sig.posLogger().logParams(_paramLine());
    }

    // ── Tick: stop-loss ───────────────────────────────────────────────────────
    std::vector<std::pair<Signal,SignalMeta>>
    onTick(SIGNED_LONG sym, const std::vector<Position>& pos,
           StrategyContext& ctx) override {
        if (pos.empty()) return {};

        // Squareoff checkbox — frontend toggle, checked first and takes
        // priority over the stop-loss condition below. _p is refreshed by
        // StrategyBase::_applyModify() whenever the frontend modifies the
        // strategy, so toggling squareoffGammaShorting=1 reaches us here.
        // One-shot: fire the exit once, then ignore (the strategy is already
        // exiting; avoids re-enqueueing EXIT on every subsequent tick).
        if (_p.squareoffGSv1 == 1 && !_sqFired) {
            _sqFired = true;
            ctx.log("[GS Exit] squareoff triggered from frontend checkbox");
            _snapshotNow(ctx, "squareoff_checkbox");
            return { _make(SignalType::EXIT_SIGNAL, 0, "squareoff checkbox") };
        }

        // Check on ticks from ANY currently-held symbol — not just the
        // original entry CE/PE. A dynamic hedge may have added a different
        // strike to the book, and its price moves must also trigger checks.
        bool isOurSym = false;
        for (auto& p : pos) {
            if (p.sym == sym) { isOurSym = true; break; }
        }
        if (!isOurSym) return {};

        // Stop-loss on unrealized P&L across all legs (falls through if not hit).
        if (_p.maxLossPoints > 0) {
            double pnl = 0;
            for (auto& p : pos)
                pnl += (ctx.mid(p.sym) - p.avgEntryPx) * p.netQty;
            if (pnl < -(double)_p.maxLossPoints) {
                char buf[64];
                snprintf(buf, sizeof(buf), "pnl=%.2f < -%.0f",
                         pnl, (double)_p.maxLossPoints);
                ctx.log("[GS Exit] STOP LOSS " + std::string(buf));
                _snapshotNow(ctx, "EXIT_STOP_LOSS");
                return { _make(SignalType::EXIT_STOP_LOSS, pnl, buf) };
            }
        }

        // DTE < 1 day → exit when remaining time value < theta/10 
        double T = ctx.dteYearsOf(_p.symbolIdCE) * 365.0;   // days
        if (T <= 0.0 || T >= 1.0) return {};

        double r    = _p.rate();
        double spot = _sig.atmParitySpot(ctx);
        if (spot <= 0) return {};

        std::vector<OptionLeg> legs;
        double tv = 0.0;                       // remaining time value of short legs
        for (auto& [K, pair] : _sig.chain()) {
            if (pair.ceId) {
                SIGNED_LONG q = ctx.netQty(GAMMA_SHORT_V1_ID, pair.ceId);
                if (q != 0) {
                    double px = ctx.ltp(pair.ceId);
                    if (px > 0) {
                        legs.push_back({px, spot, K, T, r, (double)q, true});
                        if (q < 0) tv += px * std::abs(q);
                    }
                }
            }
            if (pair.peId) {
                SIGNED_LONG q = ctx.netQty(GAMMA_SHORT_V1_ID, pair.peId);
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
            ctx.log("[GS Exit] TIME_VALUE exit: " + std::string(buf));
            double poTv = (std::abs(pgTv.G) > 1e-9) ? pgTv.D / pgTv.G : 0.0;
            ctx.snapshotOrder(GAMMA_SHORT_V1_ID, spot, pgTv.D, pgTv.G, pgTv.Thet, poTv,
                               "EXIT_TIME_VALUE");
            return { _make(SignalType::EXIT_SIGNAL, tv, buf) };
        }
        return {};
    }

    // ── Timer: EOD + partial-fill timeout ────────────────────────────────────
    std::vector<std::pair<Signal,SignalMeta>>
    onTimer(const std::vector<Position>& pos, StrategyContext& ctx) override {

        if (pos.empty()) return {};

        // unrealized PnL drifts continuously with the market -- refresh the
        // position logger's net_pnl every timer tick, not just on fills.
        _sig.posLogger().updatePosition(GAMMA_SHORT_V1_ID, pos, _totalPnl(pos, ctx), ctx);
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
                      << "GS1"          << ","    // strategy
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

        // Manual squareoff checkbox — checked here too (in addition to onTick)
        // so it responds within 500ms even when no market ticks are arriving.
        if (_p.squareoffGSv1 && !_sqFired) {
            _sqFired = true;
            ctx.log("[GS Exit] squareoff triggered from frontend checkbox (timer)");
            _snapshotNow(ctx, "squareoff_checkbox");
            return { _make(SignalType::EXIT_SIGNAL, 0, "squareoff checkbox") };
        }

        // EOD applies only for DTE>=1; on expiry day (DTE<1) the TV<theta/10
        // rule in onTick drives the exit instead.
        double dteDays = ctx.dteYearsOf(_p.symbolIdCE) * 365.0;
        if (dteDays >= 1.0 && ctx.timeReached((int)_p.exitHour, (int)_p.exitMin)) {
            char buf[32];
            snprintf(buf, sizeof(buf), "EOD %lld:%02lld",
                     (long long)_p.exitHour, (long long)_p.exitMin);
            ctx.log("[GS Exit] " + std::string(buf));
            _snapshotNow(ctx, "EXIT_EOD");
            return { _make(SignalType::EXIT_EOD, 0, buf) };
        }


        return {};
    }

    std::vector<std::pair<Signal,SignalMeta>>
    onFill(const FillInfo& fi, const std::vector<Position>& pos,
           StrategyContext& ctx) override {
        _ensureCycleLogs(ctx);   // first fill = entry -> open this entry's log folder
        // Determine buy/sell direction from netQty change
        SIGNED_LONG curQty = 0;
        for (auto& p : pos) if (p.sym == fi.sym) { curQty = p.netQty; break; }
        SIGNED_LONG prevQty = _prevNetQty.count(fi.sym) ? _prevNetQty[fi.sym] : 0;
        bool isBuy = (curQty > prevQty);
        _prevNetQty[fi.sym] = curQty;

        double fillPxR   = fi.fillPx / 100.0;
        double fillValue = fillPxR * fi.fillQty;

        // Accumulate buy/sell turnover for cost calculation
        if (isBuy) _buyValue  += fillValue;
        else        _sellValue += fillValue;

        // Realized PnL = cumulative CASH FLOW from trading, updated on every
        // single fill (buys and sells, opens and closes alike) — a buy is
        // cash out (-), a sell is cash in (+). No avg-price/close-detection
        // bookkeeping needed: cashflow + current portfolio value (below) is
        // an equivalent, simpler decomposition of total PnL than the
        // realized(on-close)/unrealized(vs-avg-price) split used before —
        // for any given position the two decompositions always sum to the
        // same total, they just book "realized" differently.
        _realizedPnl += isBuy ? -fillValue : fillValue;

        // Unrealized PnL = mark-to-market VALUE of the current portfolio
        // (sum of currentPrice * netQty across every open leg) — not
        // (price - avgEntryPx) * netQty. Combined with the cashflow-based
        // realized PnL above, this correctly nets out to the same total:
        // e.g. sell 65 @149.15 (cashflow +9694.75), price rises to 160
        // (portfolio value 160*-65=-10400) -> total=-705.25, matching
        // (160-149.15)*-65 from the old avgPx-based method exactly.
        double unrealizedPnl = 0.0;
        for (auto& p : pos)
            if (ctx.mid(p.sym) > 0)
                unrealizedPnl += ctx.mid(p.sym) * p.netQty;

        // Transaction costs (cumulative over all fills so far)
        double txnBuy  = 0.0003503 * _buyValue;
        double txnSell = 0.0003503 * _sellValue;
        double sebi    = 0.000001  * _sellValue;
        double cost    = 0.0015    * _sellValue             // STT on sell
                       + txnBuy + txnSell                   // NSE transaction charge
                       + sebi                               // SEBI charges (sell only)
                       + 0.18 * (txnBuy + txnSell + sebi)  // GST on txn+sebi
                       + 0.00003 * _buyValue;               // stamp duty on buy

        double totalPnl = _realizedPnl + unrealizedPnl - cost;

        // Resolve CE/PE + strike for this fill's symbol from the chain.
        const char* right = "";
        double strikeK = 0.0;
        for (auto& [K, pair] : _sig.chain()) {
            if (pair.ceId == fi.sym) { right = "CE"; strikeK = K; break; }
            if (pair.peId == fi.sym) { right = "PE"; strikeK = K; break; }
        }

        // Spot + greeks + the signal/reason that JUSTIFIED this trade — read
        // back from the snapshot taken by signal/hedge/exit blocks at the
        // moment they emitted the order-generating signal, NOT a fresh
        // recompute here at fill time (which may happen much later, against
        // a moved market). See includes/OrderSnapshot.h.
        const OrderSnapshot& snap = ctx.lastOrderSnapshot(GAMMA_SHORT_V1_ID);

        ctx.log("[TRADE] strategy=GS1"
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
            _tradeCsv << _wallClockNow() << ",GS1,TRADE,"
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

        _sig.posLogger().updatePosition(GAMMA_SHORT_V1_ID, pos, totalPnl, ctx);
        // No pos.empty() guard here (unlike onTimer above) — a fill that
        // brings the position to flat (e.g. squareoff's closing fill) must
        // still write the now-EMPTY straddle/hedge CSVs, so a restart right
        // after correctly recovers "flat", not stale non-zero rows from the
        // last time this was written.
        _sig.saveLegPositions(pos, ctx);
        return {};
    }

private:
    const GS::Params&  _p;
    GammaShortSignal&  _sig;
    bool                    _sqFired     = false;  // one-shot manual squareoff guard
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
    int64_t                             _lastTickLogMs = 0;   // throttle for onTimer's TICK rows

    std::string _paramLine() const {
        std::string pl;
#define F(type, name, def) pl += #name "=" + StrategyBase::str(_p.name) + " ";
        GS_PARAM_LIST(F)
#undef F
        return pl;
    }

    // Shared with every other GS variant + V5_stocks via includes/ExitHelpers.h.
    static std::string _wallClockNow() { return ExitHelpers::wallClockNow(); }

    // Fresh spot/portfolio-greeks/points-out snapshot, taken at the moment
    // an exit signal is emitted (squareoff / stop-loss / EOD) — read back
    // later by onFill so the [TRADE] log shows what justified the trade.
    void _snapshotNow(StrategyContext& ctx, const char* sigName) const {
        ExitHelpers::snapshotOrderNow(ctx, GAMMA_SHORT_V1_ID, _p.symbolIdCE, _p.rate(),
                                       _sig.chain(), _sig.atmParitySpot(ctx), sigName);
    }

    // Live (mark-to-market) portfolio greeks + a compact "every open leg"
    // summary — computed FRESH on every call, unlike snap.* in onFill
    // (which is the value frozen at whatever moment the exit SIGNAL was
    // emitted, possibly much earlier). Feeds the unified CSV's liveDelta/
    // liveGamma/liveTheta/livePo/legs columns for both TRADE and TICK rows.
    using LiveSnap = ExitHelpers::LiveSnap;
    LiveSnap _liveSnapshot(const std::vector<Position>& pos, StrategyContext& ctx) const {
        return ExitHelpers::liveSnapshot(ctx, GAMMA_SHORT_V1_ID, _p.symbolIdCE, _p.rate(),
                                          _sig.chain(), _sig.atmParitySpot(ctx), pos);
    }

    std::pair<Signal,SignalMeta> _make(SignalType t, double val,
                                       const char* reason) const {
        return ExitHelpers::makeExit(GAMMA_SHORT_V1_ID, t, val, reason, (int)_p.batchLots);
    }
};