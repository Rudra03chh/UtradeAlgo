#pragma once
/**
 * exit/SkewStrategy.h
 *
 * Emits DYNAMIC exit signals into the priority queue.
 * Decision.onExecute() generates the actual squareoff orders
 * (closes 50CE, W1CE, W2CE — the only 3 legs this strategy holds).
 *
 *   onTick  → SKEW_REVERT     IV_diff crossed back through the mean_val (x)
 *                             that was FROZEN at entry — not a live/current
 *                             mean, which keeps drifting over the trade's
 *                             life. held Short50Long25 (sold the 50Δ) exits
 *                             when IV_diff <= x; held Long50Short25 (bought
 *                             the 50Δ) exits when IV_diff >= x.
 *           → EXIT_STOP_LOSS  unrealized PnL < -maxLossRupees
 *   onTimer → EXIT_EOD        at exitHour:exitMin
 *           → EXIT_EOD        DTE=0 at 09:15 (expiry day)
 */
#include "../includes/StrategyBase.h"
#include "../includes/IBlock.h"
#include "../includes/PositionLogger.h"
#include "../includes/PositionStateLog.h"
#include "../includes/ExitHelpers.h"
#include "../strategies/Skew/frontend_params.h"
#include "../strategies/Skew/id.h"
#include "../signal/Skew.h"
#include <cmath>
#include <cstdio>
#include <map>
#include <vector>
#include <algorithm>
#include <cstdlib>
#include <fstream>
#include <ctime>
#include <chrono>

class SkewExit : public IExitBlock {
public:
    explicit SkewExit(const SkewSignal& sig)
        : _p(sig.params()), _sig(sig) {}

    int  strategyId() const override { return SKEW_ID; }
    void readParams(StrategyBase&) override {}
    void onSetup(StrategyContext& ctx) override {
        /* ctx.log("[SK Exit] maxLoss=₹" + StrategyBase::str(_p.maxLoss())
                 + " batchLots=" + StrategyBase::str(_p.batchLots)); */
        // MUST run before _posLog.init() below — init() truncates
        // position.txt, which is exactly the file recovery reads.
        _recoverPnlState(ctx);

        // instanceId keys BOTH the folder and the position log filename
        // (Skew/<instanceId>/position.txt) instead of a per-run timestamp —
        // Skew holds positions overnight across restarts, so re-entering the
        // SAME instanceId the next day resumes writing into the SAME file
        // rather than starting a new one. This ONE file carries the position
        // table AND the META block (leg mapping + entry-frozen mean + PnL
        // accumulators) — it is the overall position of this instance's
        // entire run, and the ONLY file loaded on restart (see
        // signal/Skew.h::_loadState / this file's _recoverPnlState).
        std::string instDir = LogTree::instanceDir("Skew", StrategyBase::str(_p.instanceId));
        if (instDir.empty()) { /* ctx.log("[SK Exit] WARNING: cannot create Skew instance dir"); */ instDir = LogTree::base(); }
        _posLog.initAt(instDir, "position.txt", "SK");
        _posLog.logParams(_paramLine());
        // Reflect any overnight-recovered position immediately, rather than
        // waiting for the next fill (which may be days away for a held trade).
        _posLog.updatePosition(SKEW_ID, ctx.positions(SKEW_ID), _realizedPnl, ctx);
        // Re-write the META block too: init() truncated the file, and without
        // this a restart-with-no-further-fills would leave the recovery state
        // missing from disk.
        _persistMeta();

        // ALL of this instance's trades, forever — Skew/<instanceId>/trades.csv,
        // right alongside position.txt (not a fresh per-cycle file the way
        // GS1-6 do it: Skew holds positions across days/restarts, so its
        // trade history should live in one place too). Opened ONCE here,
        // in APPEND mode, and never closed/reopened again — see _openTradeLog.
        _openTradeLog(ctx, instDir);
    }

    // ── Tick-based exits ──────────────────────────────────────────────────────
    std::vector<std::pair<Signal,SignalMeta>>
    onTick(SIGNED_LONG sym, const std::vector<Position>& pos,
           StrategyContext& ctx) override {

        // Manual squareoff checkbox — frontend toggle (squareoffSkew=1),
        // refreshed live by StrategyBase::_applyModify() on a frontend modify.
        // EXIT_EOD (not the cyclic SKEW_REVERT) so the strategy exits FOREVER,
        // not just square-off-and-re-enter. One-shot: fire once then ignore.
        if (_p.squareoffSkew && !_sqFired) {
            _sqFired = true;
            /* ctx.log("[SK Exit] squareoff triggered from frontend checkbox"); */
            _snapshotNow(ctx, "squareoff_checkbox");
            return { _make(SignalType::EXIT_EOD, 0, "squareoff checkbox") };
        }

        if (pos.empty() || !_sig.isSelected()) return {};
        if (!_isOurSym(sym)) return {};

        // Refresh position.txt on every relevant tick too (not just onTimer/
        // onFill) — it's the overall, always-current position of this
        // instance's run, and the market can move meaningfully between
        // ~20ms timer ticks.
        _posLog.updatePosition(SKEW_ID, pos, _totalPnl(pos, ctx), ctx);

        double obs = _sig.lastObsSkew();    // live IV_diff = iv50 - iv25_interp
        double x   = _sig.entryMeanX();     // mean_val FROZEN at entry

        SIGNED_LONG net50 = _netOf(pos, _sig.sym50CE());
        // SELL_SKEW ("Short50Long25"): sold the rich 50Δ → net50 < 0.
        // BUY_SKEW  ("Long50Short25"): bought the cheap 50Δ → net50 > 0.
        if(net50==0) return {}; // no 50Δ leg held, nothing to exit
        bool heldSell = (net50 < 0);

        // Close once IV_diff has fully reverted back through the entry-time
        // mean (x) — not a live/current mean, which keeps drifting as
        // DTE/ATM-IV change over the life of the trade.
        //   held Short50Long25 (sold 50Δ, entered on IV_diff high) → exit
        //     once IV_diff drops back to <= x.
        //   held Long50Short25 (bought 50Δ, entered on IV_diff low) → exit
        //     once IV_diff rises back to >= x.
        bool revertedSell = heldSell  && (obs <= x);
        bool revertedBuy  = !heldSell && (obs >= x);
        if (revertedSell || revertedBuy) {
            char buf[112];
            snprintf(buf, sizeof(buf), "obs=%.4f reverted vs x=%.4f held=%s net50=%lld",
                     obs, x, heldSell ? "Short50Long25" : "Long50Short25",
                     (long long)net50);
            /* ctx.log("[SK Exit] REVERT " + std::string(buf)); */
            _snapshotNow(ctx, "SKEW_REVERT");
            return { _make(SignalType::SKEW_REVERT, obs, buf) };
        }

        // Stop-loss on unrealized P&L across all 3 legs. Never trigger on an
        // incomplete mark — if any leg has no mid AND no ltp, the computed
        // pnl is missing that leg and could be a garbage false loss; skip the
        // check this tick rather than force a spurious squareoff.
        if (_p.maxLoss() > 0) {
            bool pnlStale = false;
            double pnl = _unrealizedPnL(pos, ctx, &pnlStale);
            if (!pnlStale && pnl < -_p.maxLoss()) {
                char buf[64];
                snprintf(buf, sizeof(buf), "pnl=%.2f < -maxLoss=%.0f",
                         pnl, _p.maxLoss());
                /* ctx.log("[SK Exit] STOP LOSS " + std::string(buf)); */
                _snapshotNow(ctx, "EXIT_STOP_LOSS");
                return { _make(SignalType::EXIT_STOP_LOSS, pnl, buf) };
            }
        }

        return {};
    }

    // ── Timer-based exits ─────────────────────────────────────────────────────
    std::vector<std::pair<Signal,SignalMeta>>
    onTimer(const std::vector<Position>& pos, StrategyContext& ctx) override {
        // Manual squareoff checkbox — checked here too so it responds within
        // the timer interval even with no market ticks. EXIT_EOD = exit forever.
        if (_p.squareoffSkew && !_sqFired) {
            _sqFired = true;
            /* ctx.log("[SK Exit] squareoff triggered from frontend checkbox (timer)"); */
            _snapshotNow(ctx, "squareoff_checkbox");
            return { _make(SignalType::EXIT_EOD, 0, "squareoff checkbox") };
        }

        if (pos.empty()) return {};

        // unrealized PnL drifts continuously with the market -- refresh the
        // position logger's net_pnl every timer tick, not just on fills.
        double liveTotal = _totalPnl(pos, ctx);
        _posLog.updatePosition(SKEW_ID, pos, liveTotal, ctx);

        // Skew is a multi-day mean-reversion trade (see onTick's frozen-mean
        // revert exit) — it must NOT close daily, only on the underlying's
        // expiry day, at the frontend-configured exitHour:exitMin.
        // dteYearsOf() returns a fraction of a YEAR (e.g. 0.05 for ~18 days
        // out) — casting that straight to int truncates to 0 on every day,
        // which would fire this daily instead of only on expiry day. Convert
        // to trading days first and compare against 1.
        double dteDays = ctx.dteYearsOf(_p.entrySymId) * 365.0;
        if (dteDays < 1.0 && ctx.timeReached((int)_p.exitHour, (int)_p.exitMin)) {
            char buf[48];
            snprintf(buf, sizeof(buf), "expiry EOD %lld:%02lld",
                     (long long)_p.exitHour, (long long)_p.exitMin);
            /* ctx.log("[SK Exit] " + std::string(buf)); */
            _snapshotNow(ctx, "EXIT_EOD");
            return { _make(SignalType::EXIT_EOD, 0, buf) };
        }

        return {};
    }

    std::vector<std::pair<Signal,SignalMeta>>
    onFill(const FillInfo& fi, const std::vector<Position>& pos,
           StrategyContext& ctx) override {
        // ── Entry-cycle boundary ─────────────────────────────────────────────
        // "Book was fully flat before this fill" (every tracked leg at 0, or
        // nothing tracked yet = very first fill) marks the start of a NEW
        // entry cycle:
        //   1. Reset the PnL accumulators. They are otherwise cumulative over
        //      the whole process lifetime — a previous closed cycle's realized
        //      PnL would bleed into the new position's numbers (observed:
        //      realizedPnl=160K carried into a fresh trade whose own legs
        //      implied ~-9.5K).
        bool wasFlatBefore = true;
        for (auto& [s, q] : _prevNetQty) if (q != 0) { wasFlatBefore = false; break; }
        if (wasFlatBefore) {
            _realizedPnl = _buyValue = _sellValue = 0.0;
            _prevNetQty.clear();
            /* ctx.log("[SK Exit] new entry cycle — PnL accumulators reset"); */
        }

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

        // Mark-to-market value of every held leg. NEVER silently drop a leg
        // whose mid is momentarily unavailable — that omits its (often the
        // largest) contribution and corrupts unrealized/total (observed: the
        // short 50-leg dropping out flipped unrealized from ~-70k to +80k on a
        // single squareoff fill). Fall back to the last traded price (a leg
        // that just filled always has one); only if BOTH mid and ltp are
        // unavailable is the mark genuinely unknown, in which case flag the
        // row stale rather than print a total that's missing a leg.
        double unrealizedPnl = 0.0;
        bool   markStale = false;
        for (auto& p : pos) {
            if (p.netQty == 0) continue;
            double mark = ctx.mid(p.sym);
            if (mark <= 0) mark = ctx.ltp(p.sym);
            if (mark <= 0) { markStale = true; continue; }
            unrealizedPnl += mark * p.netQty;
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

        // Resolve strike for this fill's symbol — Skew only ever trades the
        // 3 CALL legs exposed by the signal block (50CE/W1CE/W2CE), no need
        // for full-chain access.
        const char* right = "";
        double strikeK = 0.0;
        if      (fi.sym == _sig.sym50CE())  { right = "CE"; strikeK = _sig.K50(); }
        else if (fi.sym == _sig.symW1CE())  { right = "CE"; strikeK = _sig.KW1(); }
        else if (fi.sym == _sig.symW2CE())  { right = "CE"; strikeK = _sig.KW2(); }

        // Spot/greeks/signal at order-time — read back from the snapshot
        // taken when the order-generating signal was emitted, not a fresh
        // recompute here at fill time. See includes/OrderSnapshot.h.
        const OrderSnapshot& snap = ctx.lastOrderSnapshot(SKEW_ID);

        /* ctx.log("[TRADE] strategy=SK"
                " sym=" + StrategyBase::str(fi.sym)
                + " right=" + std::string(right)
                + " strike=" + std::to_string(strikeK)
                + " spot=" + std::to_string(snap.spot)
                + " side=" + std::string(isBuy ? "BUY" : "SELL")
                + " qty=" + StrategyBase::str(fi.fillQty)
                + " price=" + std::to_string(fi.fillPx / 100.0)
                + " tag=" + fi.tag
                + " signal=" + snap.signal
                + " theta=" + std::to_string(snap.theta)
                + " obs=" + std::to_string(_sig.lastObsSkew())
                + " iv50=" + std::to_string(_sig.iv50() * 100.0)
                + " ivw1=" + std::to_string(_sig.ivW1() * 100.0)
                + " ivw2=" + std::to_string(_sig.ivW2() * 100.0)
                + " mean=" + std::to_string(_sig.lastMean())
                + " std=" + std::to_string(_sig.lastStd())
                + " realized=" + std::to_string(_realizedPnl)
                + " unrealized=" + std::to_string(unrealizedPnl)
                + " cost=" + std::to_string(cost)
                + " total=" + std::to_string(totalPnl)
                + (markStale ? " STALE(a leg had no mid/ltp — unrealized/total incomplete)" : "")); */

        // Full position across all 3 legs after this trade — a quick "what
        // do I currently hold" snapshot, not just this one fill's details
        // (the [TRADE] line above). Logged after every single fill.
        {
            SIGNED_LONG q50 = 0, qW1 = 0, qW2 = 0;
            for (auto& p : pos) {
                if      (p.sym == _sig.sym50CE()) q50 = p.netQty;
                else if (p.sym == _sig.symW1CE()) qW1 = p.netQty;
                else if (p.sym == _sig.symW2CE()) qW2 = p.netQty;
            }
            /* ctx.log("[SK POSITION] 50CE(sym=" + StrategyBase::str(_sig.sym50CE())
                     + " K=" + std::to_string(_sig.K50()) + ")=" + StrategyBase::str(q50)
                     + " W1CE(sym=" + StrategyBase::str(_sig.symW1CE())
                     + " K=" + std::to_string(_sig.KW1()) + ")=" + StrategyBase::str(qW1)
                     + " W2CE(sym=" + StrategyBase::str(_sig.symW2CE())
                     + " K=" + std::to_string(_sig.KW2()) + ")=" + StrategyBase::str(qW2)); */
        }

        if (_tradeCsv.is_open()) {
            _tradeCsv << _wallClockDate() << "," << _wallClockNow() << ",SK,"
                      << fi.sym << "," << ctx.instrumentNameOf(fi.sym) << "," << right << "," << strikeK << "," << snap.spot << ","
                      << (isBuy ? "BUY" : "SELL") << "," << fi.fillQty << ","
                      << (fi.fillPx / 100.0) << "," << fi.tag << "," << snap.signal << ","
                      << snap.theta << ","
                      << _sig.lastObsSkew() << "," << (_sig.iv50() * 100.0) << ","
                      << (_sig.ivW1() * 100.0) << "," << (_sig.ivW2() * 100.0) << ","
                      << _sig.lastMean() << "," << _sig.lastStd() << ","
                      << _realizedPnl << "," << unrealizedPnl << "," << cost << "," << totalPnl
                      << "," << (markStale ? 1 : 0)
                      << "\n";
            _tradeCsv.flush();
        }

        // Persist everything to position.txt after every fill: the position
        // table (updatePosition) plus the META block — the signal's leg
        // mapping / entry-frozen mean and this block's PnL accumulators — so
        // both survive a restart. ONE file, the overall position of this
        // instance's run.
        _posLog.updatePosition(SKEW_ID, pos, totalPnl, ctx);
        _persistMeta();
        return {};
    }

private:
    const SK::Params& _p;
    const SkewSignal& _sig;
    bool              _sqFired = false;  // one-shot manual squareoff guard

    // Recompute total PnL (same formula/mid-then-ltp fallback as onFill's
    // [TRADE]/CSV log) from scratch given current positions — used to
    // refresh the position logger's net_pnl on every onTimer tick, since
    // unrealized PnL drifts with the market continuously, not just at fill
    // time. Returns markStale=true (via out-param) if any leg's mark is
    // genuinely unavailable, matching onFill's stale-guard.
    // Shared with every GS variant via includes/ExitHelpers.h.
    // markToLtpFallback=true here (unlike GS-family's default false):
    // never silently drop a leg's contribution when mid is momentarily
    // unavailable — fall back to last traded price, only flag *markStale
    // if BOTH mid and ltp are unavailable. See ExitHelpers.h's comment for
    // why this matters (a dropped short leg once flipped unrealized from
    // ~-70k to +80k on a single squareoff fill).
    double _totalPnl(const std::vector<Position>& pos, StrategyContext& ctx,
                     bool* markStale = nullptr) const {
        return ExitHelpers::totalPnl(_realizedPnl, _buyValue, _sellValue, pos, ctx,
                                      /*markToLtpFallback=*/true, markStale);
    }

    double _realizedPnl = 0.0;
    double _buyValue    = 0.0;
    double _sellValue   = 0.0;
    std::map<SIGNED_LONG, SIGNED_LONG> _prevNetQty;
    std::ofstream _tradeCsv;
    PositionLogger _posLog;        // Skew/<instanceId>/position.txt (overall position, recovery + display)

    // Write the META block of position.txt: the signal's leg-selection
    // state merged with this block's PnL accumulators. Called after every fill
    // (and once at setup, since init() truncates the file).
    void _persistMeta() {
        auto meta = _sig.stateMeta();
        meta["realizedPnl"] = std::to_string(_realizedPnl);
        meta["buyValue"]    = std::to_string(_buyValue);
        meta["sellValue"]   = std::to_string(_sellValue);
        _posLog.updateMeta(meta);
    }

    // Open Skew/<instanceId>/trades.csv ONCE, in APPEND mode, right alongside
    // position.txt — this is EVERY trade this instance has ever made, not
    // just the current entry cycle (Skew holds positions across days/
    // restarts, unlike GS1-6's same-day one-shot cycles, so a fresh file
    // per cycle would fragment the history across many folders for no
    // reason). The header is written only the first time the file is
    // created; a restart finds the existing file non-empty and just keeps
    // appending, same pattern as signal/Skew.h's daily Skew_logger.csv.
    void _openTradeLog(StrategyContext& ctx, const std::string& instDir) {
        std::string path = instDir + "/trades.csv";
        struct stat st;
        bool exists = (::stat(path.c_str(), &st) == 0 && st.st_size > 0);

        _tradeCsv.open(path, std::ios::out | std::ios::app);
        if (_tradeCsv.is_open()) {
            if (!exists) {
                _tradeCsv << "date,timestamp,strategy,sym,instrument,right,strike,spot,side,qty,price,tag,signal,"
                             "theta,obs,iv50,ivw1,ivw2,mean,std,"
                             "realized,unrealized,cost,total,stale\n";
                _tradeCsv.flush();
            }
            /* ctx.log("[SK Exit] trade log -> " + path); */
        } else {
            /* ctx.log("[SK Exit] WARNING: cannot open " + path); */
        }
    }

    std::string _paramLine() const {
        std::string pl;
#define F(type, name, def) pl += #name "=" + StrategyBase::str(_p.name) + " ";
        SK_PARAM_LIST(F)
#undef F
        return pl;
    }

    // Real wall-clock YYYYMMDD — needed because trades.csv is now one
    // cumulative file spanning many days (see _openTradeLog), so the
    // timestamp column (HH:MM:SS.mmm only) alone can no longer identify
    // which day a row belongs to.
    static std::string _wallClockDate() {
        time_t tt = std::chrono::system_clock::to_time_t(std::chrono::system_clock::now());
        struct tm* lt = localtime(&tt);
        char buf[16];
        snprintf(buf, sizeof(buf), "%04d%02d%02d", 1900 + lt->tm_year, 1 + lt->tm_mon, lt->tm_mday);
        return buf;
    }

    // Real wall-clock HH:MM:SS.mmm — ctx.nowMs() is steady_clock (monotonic,
    // "time since an arbitrary reference point"), not a real timestamp, so
    // it's useless for correlating trades against wall-clock time.
    static std::string _wallClockNow() { return ExitHelpers::wallClockNow(); }

    // ── Overnight-restart PnL recovery ────────────────────────────────────────
    // Called once at onSetup. The PnL accumulators (_realizedPnl / _buyValue /
    // _sellValue) and per-leg direction cache (_prevNetQty) are in-memory only
    // and reset to 0 on restart. If the strategy is coming up on a position
    // that was entered on a previous day (state file shows an open position),
    // restore them from the file so the running PnL continues seamlessly and
    // the first close fill's BUY/SELL side is detected correctly.
    //
    // Nothing to restore (no file, or a flat/closed position) → the
    // accumulators stay at 0, i.e. a fresh trade starts its PnL from 0.
    void _recoverPnlState(StrategyContext& ctx) {
        std::vector<PersistedPosition> legs;
        std::map<std::string, std::string> meta;
        // Same position.txt the PositionLogger writes (table + META).
        PositionLogger::load(_sig.stateFilePath(), legs, meta);
        if (legs.empty()) return;   // flat/no file -> fresh start from 0

        // Restore the exact accumulator values as of the last fill — exact,
        // not reconstructed, so it survives any number of restarts and
        // mid-close partial fills.
        _realizedPnl = PositionStateLog::getD(meta, "realizedPnl");
        _buyValue    = PositionStateLog::getD(meta, "buyValue");
        _sellValue   = PositionStateLog::getD(meta, "sellValue");

        // Seed the direction cache with each recovered leg's net, so the first
        // close fill is correctly classified (a buy-back of a short must read
        // as BUY, not SELL — which it would if prevQty defaulted to 0).
        for (auto& p : legs)
            _prevNetQty[(SIGNED_LONG)p.sym] = (SIGNED_LONG)p.netQty;

        /* ctx.log("[SK Exit] RECOVERED PnL from overnight position: realized="
                 + StrategyBase::str(_realizedPnl)
                 + " buyValue=" + StrategyBase::str(_buyValue)
                 + " sellValue=" + StrategyBase::str(_sellValue)
                 + " legs=" + StrategyBase::str((int)legs.size())); */
    }

    // Fresh spot/portfolio-greeks/points-out snapshot across the 3 tradeable
    // legs, taken at the moment an exit signal is emitted — read back later
    // by onFill so the [TRADE] log shows what justified the trade.
    // See includes/OrderSnapshot.h.
    void _snapshotNow(StrategyContext& ctx, const char* sigName) const {
        double spot = _sig.atmParitySpot(ctx);
        double T    = ctx.dteYearsOf(_p.entrySymId);
        double r    = _p.rate();
        double D = 0, G = 0, Th = 0;
        if (spot > 0 && T > 0) {
            std::vector<OptionLeg> legs;
            auto addLeg = [&](SIGNED_LONG sym, double K) {
                if (!sym) return;
                SIGNED_LONG q = ctx.netQty(SKEW_ID, sym);
                if (q == 0) return;
                double px = ctx.ltp(sym);
                if (px > 0) legs.push_back({px, spot, K, T, r, (double)q, true});
            };
            addLeg(_sig.sym50CE(), _sig.K50());
            addLeg(_sig.symW1CE(), _sig.KW1());
            addLeg(_sig.symW2CE(), _sig.KW2());
            if (!legs.empty()) {
                auto pg = ctx.netGreeks(legs);
                D = pg.D; G = pg.G; Th = pg.Thet;
            }
        }
        double po = (std::abs(G) > 1e-9) ? D / G : 0.0;
        ctx.snapshotOrder(SKEW_ID, spot, D, G, Th, po, sigName);
    }

    std::pair<Signal,SignalMeta> _make(SignalType t, double val,
                                       const char* reason) const {
        return ExitHelpers::makeExit(SKEW_ID, t, val, reason, (int)_p.batchLots);
    }

    bool _isOurSym(SIGNED_LONG sym) const {
        return sym == _sig.sym50CE() || sym == _sig.symW1CE() ||
               sym == _sig.symW2CE();
    }

    static SIGNED_LONG _netOf(const std::vector<Position>& pos, SIGNED_LONG sym) {
        for (auto& p : pos) if (p.sym == sym) return p.netQty;
        return 0;
    }

    double _unrealizedPnL(const std::vector<Position>& pos,
                           StrategyContext& ctx, bool* stale = nullptr) const {
        double pnl = 0;
        if (stale) *stale = false;
        for (auto& p : pos) {
            if (p.netQty == 0) continue;
            double mark = ctx.mid(p.sym);
            if (mark <= 0) mark = ctx.ltp(p.sym);     // fall back to last trade
            if (mark <= 0) { if (stale) *stale = true; continue; }
            pnl += (mark - p.avgEntryPx) * p.netQty;
        }
        // fprintf(stderr, "[SK Exit] unrealized PnL=₹%.2f\n", pnl);
        return pnl;
    }
};