#pragma once
/**
 * includes/Indicators.h
 *
 * Technical indicators computed from completed candle closes.
 * Seeded from the log file on restart, updated live from each new candle.
 *
 * Supported:
 *   EMA(n)      — exponential moving average of close prices
 *   SMA(n)      — simple moving average of last n closes
 *   BB(n)       — Bollinger Bands: SMA(n) ± 2 × stddev(last n closes)
 *
 * ── How to use ───────────────────────────────────────────────────────────────
 *
 * 1. Register in onSetup:
 *      ctx.trackEMA(futSym, 5, 10);   // EMA(10) on 5-min bars of futSym
 *      ctx.trackEMA(futSym, 5, 20);   // EMA(20) on 5-min bars
 *      ctx.trackBB (futSym, 5, 30);   // BB(30)  on 5-min bars
 *
 * 2. Optional warm-up from previous session log:
 *      ctx.warmupIndicators("ticks_20260611.csv");
 *      → reads CANDLE rows, seeds all registered indicators
 *
 * 3. Query in onCandle (after periodMin==5 candle fires):
 *      if (!ctx.indicatorReady(futSym, 5, 20)) return {};
 *      double f     = ctx.ema(futSym, 5, 10);
 *      double s     = ctx.ema(futSym, 5, 20);
 *      double upper = ctx.bbUpper(futSym, 5, 30);
 *      double lower = ctx.bbLower(futSym, 5, 30);
 *
 * ── Key = (sym, periodMin, n) ─────────────────────────────────────────────────
 *   Every registered combination is tracked independently.
 *   EMA and SMA/BB share the same key space (track whichever you register).
 */

#include "OrderReq.h"
#include <map>
#include <deque>
#include <tuple>
#include <vector>
#include <string>
#include <cmath>
#include <limits>
#include <cstdio>

class Indicators {
public:

    // =========================================================================
    //  REGISTRATION — call in onSetup
    // =========================================================================

    void trackEMA(SIGNED_LONG sym, int periodMin, int n) {
        EMAState& e = _emas[{sym, periodMin, n}];
        e.n     = n;
        e.alpha = 2.0 / (n + 1.0);
    }

    void trackSMA(SIGNED_LONG sym, int periodMin, int n) {
        _windows[{sym, periodMin, n}].n = n;
    }

    // Registering BB also enables SMA(n) query for the same key
    void trackBB(SIGNED_LONG sym, int periodMin, int n) {
        _windows[{sym, periodMin, n}].n = n;
    }

    // =========================================================================
    //  UPDATE — called by StrategyBase after every completed candle
    // =========================================================================
    void onCandle(const Candle& c) {
        _updateEMAs (c.sym, c.periodMin, c.close);
        _updateWindows(c.sym, c.periodMin, c.close);
    }

    // Bulk warm-up: feed a list of historical candles (from Logger::warmupFromLog)
    void warmup(const std::vector<Candle>& candles) {
        for (const auto& c : candles) onCandle(c);
        fprintf(stderr, "[Indicators] warmed up with %zu candles\n",
                candles.size());
    }

    // =========================================================================
    //  QUERIES
    // =========================================================================

    // EMA(n). Returns NaN if not enough candles seen yet.
    double ema(SIGNED_LONG sym, int periodMin, int n) const {
        auto it = _emas.find({sym, periodMin, n});
        if (it == _emas.end() || !it->second.ready) return _nan;
        return it->second.value;
    }

    // SMA(n). Returns NaN if fewer than n candles seen.
    double sma(SIGNED_LONG sym, int periodMin, int n) const {
        auto it = _windows.find({sym, periodMin, n});
        if (it == _windows.end()) return _nan;
        const auto& w = it->second;
        if ((int)w.closes.size() < w.n) return _nan;
        double sum = 0;
        for (double v : w.closes) sum += v;
        return sum / w.closes.size();
    }

    // BB middle = SMA(n)
    double bbMid(SIGNED_LONG sym, int periodMin, int n) const {
        return sma(sym, periodMin, n);
    }

    // BB upper = SMA(n) + 2 * stddev(last n closes)
    double bbUpper(SIGNED_LONG sym, int periodMin, int n) const {
        double m = sma(sym, periodMin, n);
        if (std::isnan(m)) return _nan;
        return m + 2.0 * _stddev(sym, periodMin, n);
    }

    // BB lower = SMA(n) - 2 * stddev(last n closes)
    double bbLower(SIGNED_LONG sym, int periodMin, int n) const {
        double m = sma(sym, periodMin, n);
        if (std::isnan(m)) return _nan;
        return m - 2.0 * _stddev(sym, periodMin, n);
    }

    // True when this indicator has seen enough candles to produce a value
    bool indicatorReady(SIGNED_LONG sym, int periodMin, int n) const {
        // check EMA
        auto eit = _emas.find({sym, periodMin, n});
        if (eit != _emas.end()) return eit->second.ready;
        // check window
        auto wit = _windows.find({sym, periodMin, n});
        if (wit != _windows.end())
            return (int)wit->second.closes.size() >= wit->second.n;
        return false;
    }

private:
    // ── EMA state ─────────────────────────────────────────────────────────────
    struct EMAState {
        int    n         = 0;
        double alpha     = 0;
        double value     = 0;
        double seedSum   = 0;   // accumulates closes during seed phase
        int    seedCount = 0;
        bool   ready     = false;
    };

    // ── Rolling window (SMA + BB) ─────────────────────────────────────────────
    struct Window {
        int                n = 0;
        std::deque<double> closes;
    };

    using Key = std::tuple<SIGNED_LONG, int, int>;  // (sym, periodMin, n)

    std::map<Key, EMAState> _emas;
    std::map<Key, Window>   _windows;

    static constexpr double _nan = std::numeric_limits<double>::quiet_NaN();

    void _updateEMAs(SIGNED_LONG sym, int period, double close) {
        for (auto& [key, e] : _emas) {
            if (std::get<0>(key) != sym || std::get<1>(key) != period) continue;
            if (!e.ready) {
                // seed phase: accumulate SMA of first n candles
                e.seedSum += close;
                e.seedCount++;
                if (e.seedCount >= e.n) {
                    e.value = e.seedSum / e.n;
                    e.ready = true;
                }
            } else {
                // live phase: incremental EMA
                e.value = e.alpha * close + (1.0 - e.alpha) * e.value;
            }
        }
    }

    void _updateWindows(SIGNED_LONG sym, int period, double close) {
        for (auto& [key, w] : _windows) {
            if (std::get<0>(key) != sym || std::get<1>(key) != period) continue;
            w.closes.push_back(close);
            if ((int)w.closes.size() > w.n)
                w.closes.pop_front();
        }
    }

    double _stddev(SIGNED_LONG sym, int period, int n) const {
        auto it = _windows.find({sym, period, n});
        if (it == _windows.end() || (int)it->second.closes.size() < n)
            return 0.0;
        const auto& c = it->second.closes;
        double mean = 0;
        for (double v : c) mean += v;
        mean /= c.size();
        double var = 0;
        for (double v : c) var += (v - mean) * (v - mean);
        return std::sqrt(var / c.size());
    }
};