#pragma once

/**
 * includes/ExitHelpers.h
 *
 * Exit-block mechanics that were copy-pasted, byte-for-byte, across every
 * GammaShorting variant's exit block (v1-v6, V5_stocks) and (partially)
 * Skew's: the cost-formula/PnL decomposition, the wall-clock-string
 * helper, the signal-time greeks snapshot, the live mark-to-market
 * snapshot, and the exit-Signal/SignalMeta constructor. Pulling them out
 * here means a fix (like the unrealized-PnL mid/ltp-fallback behavior,
 * or a future cost-formula change) lands once instead of once per file.
 *
 * This is a pure extraction, not a behavior change: every function here
 * reproduces its original per-file body exactly, parameterized by
 * whatever used to be an implicit member read (_realizedPnl, _p.rate(),
 * GAMMA_SHORT_V1_ID, etc.). Existing call sites inside each exit block
 * are meant to stay as thin one-line wrappers (see any exit/*.h for the
 * pattern) so nothing about a block's own onTick/onTimer/onFill logic
 * has to change.
 *
 * Usage from an exit block:
 *   double _totalPnl(const std::vector<Position>& pos, StrategyContext& ctx) const {
 *       return ExitHelpers::totalPnl(_realizedPnl, _buyValue, _sellValue, pos, ctx);
 *   }
 *   void _snapshotNow(StrategyContext& ctx, const char* sigName) const {
 *       ExitHelpers::snapshotOrderNow(ctx, MY_STRAT_ID, _p.symbolIdCE, _p.rate(), _sig.chain(), sigName);
 *   }
 *   using LiveSnap = ExitHelpers::LiveSnap;
 *   LiveSnap _liveSnapshot(const std::vector<Position>& pos, StrategyContext& ctx) const {
 *       return ExitHelpers::liveSnapshot(ctx, _p.symbolIdCE, _p.rate(), _sig.chain(), pos);
 *   }
 *   std::pair<Signal,SignalMeta> _make(SignalType t, double val, const char* reason) const {
 *       return ExitHelpers::makeExit(MY_STRAT_ID, t, val, reason, (int)_p.batchLots);
 *   }
 *   static std::string _wallClockNow() { return ExitHelpers::wallClockNow(); }
 */

#include "StrategyBase.h"
#include "OrderReq.h"
#include "PortfolioGreeks.h"
#include "IBlock.h"
#include "Signals.h"
#include <string>
#include <vector>
#include <map>
#include <chrono>
#include <ctime>
#include <cstdio>
#include <cmath>

namespace ExitHelpers {

// Real wall-clock HH:MM:SS.mmm -- ctx.nowMs() is steady_clock (monotonic,
// "time since an arbitrary reference point"), not a real timestamp, so
// it's useless for correlating trades against wall-clock time.
inline std::string wallClockNow() {
    using namespace std::chrono;
    auto now  = system_clock::now();
    auto ms   = duration_cast<milliseconds>(now.time_since_epoch()).count() % 1000;
    time_t tt = system_clock::to_time_t(now);
    struct tm* lt = localtime(&tt);
    char buf[16];
    snprintf(buf, sizeof(buf), "%02d:%02d:%02d.%03d", lt->tm_hour, lt->tm_min, lt->tm_sec, (int)ms);
    return buf;
}

// Cost formula (STT/NSE-txn/SEBI/GST/stamp) + realized/unrealized/total
// PnL decomposition. realizedPnl/buyValue/sellValue are the caller's own
// running accumulators (updated in onFill, cumulative cash-flow-based --
// see any exit block's onFill for how they're maintained).
//
// markToLtpFallback=false (the GS1-6/V5_stocks default, matching their
// original behavior exactly): a leg with no live mid simply contributes
// nothing to unrealizedPnl this call.
// markToLtpFallback=true (Skew's original behavior): fall back to last
// traded price when mid is unavailable, and only report *markStale=true
// if BOTH mid and ltp are unavailable -- Skew's own comment on why this
// matters: never silently drop a leg's contribution, since that can flip
// the sign of the total (observed: a dropped short leg flipped unrealized
// from ~-70k to +80k on a single squareoff fill).
inline double totalPnl(double realizedPnl, double buyValue, double sellValue,
                       const std::vector<Position>& pos, StrategyContext& ctx,
                       bool markToLtpFallback = false, bool* markStale = nullptr) {
    double unrealizedPnl = 0.0;
    if (markStale) *markStale = false;
    for (auto& p : pos) {
        if (p.netQty == 0) continue;
        double mark = ctx.mid(p.sym);
        if (mark <= 0 && markToLtpFallback) mark = ctx.ltp(p.sym);
        if (mark <= 0) { if (markStale) *markStale = true; continue; }
        unrealizedPnl += mark * p.netQty;
    }
    double txnBuy  = 0.0003503 * buyValue;
    double txnSell = 0.0003503 * sellValue;
    double sebi    = 0.000001  * sellValue;
    double cost    = 0.0015    * sellValue
                   + txnBuy + txnSell
                   + sebi
                   + 0.18 * (txnBuy + txnSell + sebi)
                   + 0.00003 * buyValue;
    return realizedPnl + unrealizedPnl - cost;
}

// Fresh spot/portfolio-greeks/points-out snapshot, taken at the moment an
// exit signal is emitted (squareoff / stop-loss / EOD) -- read back later
// by onFill so the [TRADE] log shows what justified the trade. See
// includes/OrderSnapshot.h. chain is the signal block's full strike-K ->
// {ceId, peId} map (GS-family shape: any strike may hold an open leg, not
// just the entry strike, once hedges are layered in). spot is resolved by
// the caller (each signal block has its own atmParitySpot(), since parity
// math needs that block's specific chain) and passed in already-computed.
inline void snapshotOrderNow(StrategyContext& ctx, int strategyId, SIGNED_LONG symbolIdCE,
                             double rate, const std::map<double, StrikePair>& chain,
                             double spot, const char* sigName) {
    double T = ctx.dteYearsOf(symbolIdCE);
    double D = 0, G = 0, Th = 0;
    if (spot > 0 && T > 0) {
        std::vector<OptionLeg> legs;
        for (auto& [K, pair] : chain) {
            if (pair.ceId) {
                SIGNED_LONG q = ctx.netQty(strategyId, pair.ceId);
                if (q != 0) {
                    double px = ctx.ltp(pair.ceId);
                    if (px > 0) legs.push_back({px, spot, K, T, rate, (double)q, true});
                }
            }
            if (pair.peId) {
                SIGNED_LONG q = ctx.netQty(strategyId, pair.peId);
                if (q != 0) {
                    double px = ctx.ltp(pair.peId);
                    if (px > 0) legs.push_back({px, spot, K, T, rate, (double)q, false});
                }
            }
        }
        if (!legs.empty()) {
            auto pg = ctx.netGreeks(legs);
            D = pg.D; G = pg.G; Th = pg.Thet;
        }
    }
    double po = (std::abs(G) > 1e-9) ? D / G : 0.0;
    ctx.snapshotOrder(strategyId, spot, D, G, Th, po, sigName);
}

// Live (mark-to-market) portfolio greeks + a compact "every open leg"
// summary -- computed FRESH on every call, unlike the frozen signal-time
// snapshot above. Feeds the unified CSV's liveDelta/liveGamma/liveTheta/
// livePo/legs columns for both TRADE and TICK rows.
struct LiveSnap { double spot = 0, D = 0, G = 0, Th = 0, po = 0; std::string legs; };

inline LiveSnap liveSnapshot(StrategyContext& ctx, int strategyId, SIGNED_LONG symbolIdCE,
                             double rate, const std::map<double, StrikePair>& chain,
                             double spot, const std::vector<Position>& pos) {
    LiveSnap out;
    out.spot = spot;
    double T = ctx.dteYearsOf(symbolIdCE);
    if (out.spot > 0 && T > 0) {
        std::vector<OptionLeg> legs;
        for (auto& [K, pair] : chain) {
            if (pair.ceId) {
                SIGNED_LONG q = ctx.netQty(strategyId, pair.ceId);
                if (q != 0) {
                    double px = ctx.ltp(pair.ceId);
                    if (px > 0) legs.push_back({px, out.spot, K, T, rate, (double)q, true});
                }
            }
            if (pair.peId) {
                SIGNED_LONG q = ctx.netQty(strategyId, pair.peId);
                if (q != 0) {
                    double px = ctx.ltp(pair.peId);
                    if (px > 0) legs.push_back({px, out.spot, K, T, rate, (double)q, false});
                }
            }
        }
        if (!legs.empty()) {
            auto pg = ctx.netGreeks(legs);
            out.D = pg.D; out.G = pg.G; out.Th = pg.Thet;
            out.po = (std::abs(pg.G) > 1e-9) ? pg.D / pg.G : 0.0;
        }
    }
    // "all open legs", not just the one symbol a fill/tick happens to be
    // about: sym:RIGHT@strike:netQty@avgEntryPx, pipe-separated.
    for (auto& p : pos) {
        if (p.netQty == 0) continue;
        if (!out.legs.empty()) out.legs += "|";
        out.legs += StrategyBase::str(p.sym) + ":" + ctx.optionRightOf(p.sym)
                  + "@" + StrategyBase::str(ctx.strikeOf(p.sym))
                  + ":" + StrategyBase::str(p.netQty)
                  + "@" + std::to_string(p.avgEntryPx);
    }
    return out;
}

// Exit-signal constructor: every exit block's squareoff/stop-loss/EOD
// paths build the same shape (DYNAMIC, EXIT priority, batchLots-paced).
inline std::pair<Signal, SignalMeta> makeExit(int strategyId, SignalType t, double val,
                                              const char* reason, int batchLots) {
    Signal sig;
    sig.type       = t;
    sig.strategyId = strategyId;
    sig.priority   = SIG_PRIORITY_EXIT;
    sig.value      = val;
    sig.reason     = reason;
    return { sig, dynamicMeta(batchLots) };
}

} // namespace ExitHelpers
