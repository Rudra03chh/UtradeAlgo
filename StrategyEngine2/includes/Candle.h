#pragma once
/**
 * includes/Candle.h
 *
 * Rolling history of completed OHLCV candles, per (symbol, periodMin).
 *
 * The Logger (Logger.h) BUILDS candles from ticks and hands each completed
 * bar to StrategyBase, but it only retains the single most-recent bar per
 * series. CandleStore accumulates those completed bars into a bounded rolling
 * window, so a strategy can look BACK over the last N bars (e.g. "the previous
 * three 5-min closes"), not just the latest one.
 *
 * Which periods get built is decided in externalInterface.cpp via
 *   sb->trackPeriod(3);   // 3-min bars
 *   sb->trackPeriod(5);   // 5-min bars
 * StrategyBase forwards those to both the Logger (which builds them) and this
 * store (which keeps their history). The store itself is period-agnostic — it
 * files whatever completed candle it is handed under that candle's own
 * periodMin — trackPeriod() just pre-registers a series so an as-yet-empty
 * one is still well-defined to query.
 *
 * A strategy block reaches it through StrategyContext:
 *   ctx.candleCount (sym, 5)        → how many 5-min bars are stored
 *   ctx.candlesReady(sym, 5, 3)     → are at least 3 bars available?
 *   ctx.candleLatest(sym, 5)        → most recent completed 5-min bar
 *   ctx.candleAgo   (sym, 5, 1)     → the bar BEFORE the latest (1 step back)
 *   ctx.candleHistory(sym, 5, 10)   → last 10 bars, oldest -> newest
 *
 * Any query that has no data returns a default-constructed Candle (its
 * isComplete flag is false) or an empty vector — callers should gate on
 * candlesReady()/candleCount() or check isComplete before using a bar.
 *
 * The Candle struct itself lives in OrderReq.h (shared with Logger); this
 * file only adds the store, so nothing is redefined.
 */
#include "OrderReq.h"          // struct Candle
#include <map>
#include <set>
#include <deque>
#include <vector>
#include <utility>
#include <algorithm>
#include <cstddef>

class CandleStore {
public:
    // Rolling window length kept per (sym, period). Bars older than this are
    // dropped from the front. Default 500 comfortably covers a full trading
    // day of even 1-min bars (~375) with headroom.
    void setMaxHistory(int n) { if (n > 0) _maxLen = (size_t)n; }
    int  maxHistory() const   { return (int)_maxLen; }

    // Pre-register a period we intend to keep. Optional — onCandle() files any
    // period it is given regardless — but documents intent and makes an empty
    // series explicitly known. Mirrors StrategyBase::trackPeriod / Logger.
    void trackPeriod(int periodMin) {
        if (periodMin > 0) _tracked.insert(periodMin);
    }
    const std::set<int>& trackedPeriods() const { return _tracked; }

    // Feed one COMPLETED candle. StrategyBase calls this once per bar close,
    // alongside Indicators::onCandle. Incomplete / malformed bars are ignored.
    void onCandle(const Candle& c) {
        if (!c.isComplete || c.periodMin <= 0 || c.sym == 0) return;
        auto& dq = _hist[{c.sym, c.periodMin}];
        dq.push_back(c);
        while (dq.size() > _maxLen) dq.pop_front();
    }

    // Seed history from a prior run's bars (e.g. Logger::warmupFromLog output),
    // so look-back windows survive a strategy restart.
    void warmup(const std::vector<Candle>& cs) {
        for (const auto& c : cs) onCandle(c);
    }

    // ── Queries ────────────────────────────────────────────────────────────
    // Number of stored bars for a series.
    size_t count(SIGNED_LONG sym, int periodMin) const {
        auto it = _hist.find({sym, periodMin});
        return it == _hist.end() ? 0 : it->second.size();
    }

    // At least `minBars` bars available (default 1).
    bool ready(SIGNED_LONG sym, int periodMin, int minBars = 1) const {
        int need = minBars > 0 ? minBars : 1;
        return (int)count(sym, periodMin) >= need;
    }

    // Most recent completed bar, or a default Candle (isComplete=false) if none.
    Candle latest(SIGNED_LONG sym, int periodMin) const {
        auto it = _hist.find({sym, periodMin});
        if (it == _hist.end() || it->second.empty()) return Candle{};
        return it->second.back();
    }

    // Bar `n` steps back from the latest: ago(...,0)=latest, ago(...,1)=the one
    // before it, etc. Returns a default Candle if n is out of range.
    Candle ago(SIGNED_LONG sym, int periodMin, int n) const {
        if (n < 0) return Candle{};
        auto it = _hist.find({sym, periodMin});
        if (it == _hist.end()) return Candle{};
        const auto& dq = it->second;
        if ((size_t)n >= dq.size()) return Candle{};
        return dq[dq.size() - 1 - (size_t)n];
    }

    // Last `n` bars, ordered oldest -> newest. Returns fewer than n (possibly
    // empty) if not that many are stored.
    std::vector<Candle> recent(SIGNED_LONG sym, int periodMin, int n) const {
        std::vector<Candle> out;
        if (n <= 0) return out;
        auto it = _hist.find({sym, periodMin});
        if (it == _hist.end()) return out;
        const auto& dq = it->second;
        size_t take = std::min((size_t)n, dq.size());
        out.reserve(take);
        for (size_t i = dq.size() - take; i < dq.size(); ++i) out.push_back(dq[i]);
        return out;
    }

    void clear() { _hist.clear(); }

private:
    // (sym, period) -> bars, oldest (front) -> newest (back).
    std::map<std::pair<SIGNED_LONG,int>, std::deque<Candle>> _hist;
    std::set<int> _tracked;      // periods pre-registered via trackPeriod (informational)
    size_t        _maxLen = 500; // rolling window length per series
};
