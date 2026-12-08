#pragma once
/**
 * includes/Logger.h
 *
 * Two responsibilities:
 *   1. Log every market tick to a CSV file
 *   2. Build OHLCV candles per symbol per period and return completed ones
 *
 * CSV format:
 *   TICK,   timestamp_ms, sym, price, qty
 *   CANDLE, close_ms,     sym, periodMin, open, high, low, close, volume
 *
 * Candle warm-up on restart:
 *   auto hist = logger.warmupFromLog("ticks_20260611.csv");
 *   → returns all CANDLE rows so Indicators can be re-seeded
 */

#include "OrderReq.h"
#include <map>
#include <vector>
#include <fstream>
#include <sstream>
#include <string>
#include <algorithm>
#include <cstdint>
#include <cstdio>

class Logger {
public:

    // ─────────────────────────────────────────────────────────────────────────
    //  Setup
    // ─────────────────────────────────────────────────────────────────────────
    // Opens a log file with auto-generated timestamped name.
    // Call once in _runSetup() — no filename needed.
    // Returns the filename used (for logging).
    std::string openDefault(const std::string& prefix = "ticks") {
        time_t t = ::time(nullptr);
        struct tm* lt = localtime(&t);
        char fname[64];
        snprintf(fname, sizeof(fname),
                "./configs_bg/Logs/%s_%04d%02d%02d_%02d%02d%02d.csv",
                prefix.c_str(),
                1900+lt->tm_year, 1+lt->tm_mon, lt->tm_mday,
                lt->tm_hour, lt->tm_min, lt->tm_sec);
        setLogFile(fname);
        return fname;
    }

    // Register a bar period (minutes). Call before any ticks.
    void trackPeriod(int minutes) {
        if (std::find(_periods.begin(), _periods.end(), minutes) == _periods.end())
            _periods.push_back(minutes);
    }

    // Open log file. Call once in onSetup.
    // Overwrites any previous file for today.
    void setLogFile(const std::string& path) {
        _file.open(path, std::ios::out | std::ios::trunc);
        if (!_file.is_open()) {
            fprintf(stderr, "[Logger] cannot open: %s\n", path.c_str());
            return;
        }
        _file << "type,ts_ms,sym,period,open,high,low,close,volume\n";
        _file.flush();
        _enabled = true;
        fprintf(stderr, "[Logger] logging to %s\n", path.c_str());
    }

    // ─────────────────────────────────────────────────────────────────────────
    //  Feed one tick — called by StrategyBase on every onMarketDataEvent
    // ─────────────────────────────────────────────────────────────────────────
    // Returns every candle that just completed. Empty on most ticks.
    std::vector<Candle> update(SIGNED_LONG sym, double price,
                               SIGNED_LONG qty,  int64_t tsMs) {
        _writeTick(sym, price, qty, tsMs);

        std::vector<Candle> done;
        for (int p : _periods)
            _updateBar(sym, p, price, qty, tsMs, done);
        return done;
    }

    // ─────────────────────────────────────────────────────────────────────────
    //  Queries
    // ─────────────────────────────────────────────────────────────────────────
    Candle lastCandle(SIGNED_LONG sym, int periodMin) const {
        auto it = _last.find({sym, periodMin});
        return it != _last.end() ? it->second : Candle{};
    }

    bool candleReady(SIGNED_LONG sym, int periodMin) const {
        return _last.count({sym, periodMin}) > 0;
    }

    // ─────────────────────────────────────────────────────────────────────────
    //  Warm-up from a previous log file
    // ─────────────────────────────────────────────────────────────────────────
    // Reads CANDLE rows and returns them so Indicators can be seeded.
    // Call in onSetup BEFORE live ticks arrive.
    std::vector<Candle> warmupFromLog(const std::string& path) {
        std::vector<Candle> out;
        std::ifstream f(path);
        if (!f.is_open()) {
            fprintf(stderr, "[Logger] warmup: cannot open %s\n", path.c_str());
            return out;
        }

        std::string line;
        std::getline(f, line);  // skip header row

        while (std::getline(f, line)) {
            if (line.size() < 6 || line.substr(0, 6) != "CANDLE") continue;

            // CANDLE,close_ms,sym,period,open,high,low,close,volume
            std::vector<std::string> p;
            std::istringstream ss(line);
            std::string tok;
            while (std::getline(ss, tok, ',')) p.push_back(tok);
            if (p.size() < 9) continue;

            Candle c;
            c.closeTime  = std::stoll(p[1]);
            c.sym        = std::stoll(p[2]);
            c.periodMin  = std::stoi (p[3]);
            c.open       = std::stod (p[4]);
            c.high       = std::stod (p[5]);
            c.low        = std::stod (p[6]);
            c.close      = std::stod (p[7]);
            c.volume     = std::stoll(p[8]);
            c.isComplete = true;
            out.push_back(c);
        }

        fprintf(stderr, "[Logger] warmup: %zu candles from %s\n",
                out.size(), path.c_str());
        return out;
    }

    void flush() { if (_enabled) _file.flush(); }

// private:
    struct Bar {
        double      open=0, high=0, low=0, close=0;
        SIGNED_LONG volume=0;
        int64_t     startMs=0;
        bool        started=false;
    };

    std::vector<int>                              _periods;
    std::map<SIGNED_LONG, std::map<int, Bar>>     _bars;
    std::map<std::pair<SIGNED_LONG,int>, Candle>  _last;
    bool          _enabled  = false;
    std::ofstream _file;
    int           _tickCount = 0;

    void _writeTick(SIGNED_LONG sym, double price,
                    SIGNED_LONG qty, int64_t tsMs) {
        if (!_enabled) return;
        _file << "TICK," << tsMs  << ","
                         << sym   << ",0,"
                         << price << "," << price << ","
                         << price << "," << price << ","
                         << qty   << "\n";
        // flush every 500 ticks to avoid I/O overhead
        if (++_tickCount % 500 == 0) _file.flush();
    }

    void _updateBar(SIGNED_LONG sym, int p, double price,
                    SIGNED_LONG qty, int64_t tsMs,
                    std::vector<Candle>& done) {
        Bar&    b  = _bars[sym][p];
        int64_t ms = (int64_t)p * 60000LL;

        if (!b.started) {
            b.startMs = (tsMs / ms) * ms;
            _openBar(b, price, qty);
            return;
        }

        if (tsMs >= b.startMs + ms) {
            // seal current bar
            Candle c;
            c.sym        = sym;
            c.periodMin  = p;
            c.openTime   = b.startMs;
            c.closeTime  = b.startMs + ms;
            c.open       = b.open;
            c.high       = b.high;
            c.low        = b.low;
            c.close      = b.close;
            c.volume     = b.volume;
            c.isComplete = true;
            done.push_back(c);
            _last[{sym, p}] = c;
            _writeCandle(c);

            // start new bar
            b.startMs = (tsMs / ms) * ms;
            _openBar(b, price, qty);
        } else {
            if (price > b.high) b.high = price;
            if (price < b.low)  b.low  = price;
            b.close   = price;
            b.volume += qty;
        }
    }

    void _writeCandle(const Candle& c) {
        if (!_enabled) return;
        _file << "CANDLE,"
              << c.closeTime << "," << c.sym      << "," << c.periodMin << ","
              << c.open      << "," << c.high      << "," << c.low       << ","
              << c.close     << "," << c.volume    << "\n";
        _file.flush();  // always flush on candle close
    }

    void _openBar(Bar& b, double price, SIGNED_LONG qty) {
        b.open = b.high = b.low = b.close = price;
        b.volume = qty;
        b.started = true;
    }
};