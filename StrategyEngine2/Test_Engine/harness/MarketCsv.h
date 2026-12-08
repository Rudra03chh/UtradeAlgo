#pragma once
/**
 * includes_Test/MarketCsv.h
 *
 * Tick replay: every symbol's bid / ask / ltp / spot for each tick index,
 * pushed into MockExchange's quote book so the REAL StrategyBase::getBid/
 * getAsk/getLTP (and everything derived from them — mid, spotFromParity,
 * resolvePx) read simulated data with no code change.
 *
 * ── CSV format (ticks.csv) ────────────────────────────────────────────────────
 *   t,sym,bid,ask,ltp,spot
 *   0,500001,564.10,565.02,564.57,23999.60
 *   0,500002,35.66,35.72,35.69,23999.60
 *   1,500001,566.20,567.10,566.65,24004.10
 *   ...
 *
 *   t     : tick index. ALL rows sharing a t are one market snapshot, applied
 *           together — so a strategy never sees a half-updated chain.
 *   sym   : symbolId (see SymbolMap)
 *   bid/ask/ltp/spot : RUPEES (converted to paise on load — the feed's unit)
 *
 * Lines starting with '#' and blank lines are ignored; the header row is
 * detected and skipped.
 */
#include "../mock_api/sgContext.h"

#include <cmath>
#include <cstdio>
#include <fstream>
#include <map>
#include <sstream>
#include <string>
#include <vector>

class MarketCsv {
public:
    struct Row {
        SIGNED_LONG sym  = 0;
        SIGNED_LONG bid = 0, ask = 0, ltp = 0, spot = 0;   // PAISE
    };
    using Snapshot = std::vector<Row>;   // all symbols at one tick index

    // Columns are located BY NAME from the header row, so any extra columns
    // (e.g. the strike/right in Tester/chain.csv) are simply ignored and column
    // order does not matter. Required: t, sym, bid, ask, ltp. Optional: spot.
    bool load(const std::string& path) {
        std::ifstream f(path);
        if (!f) { fprintf(stderr, "[MarketCsv] cannot open %s\n", path.c_str()); return false; }

        std::map<std::string, int> col;
        std::map<long, Snapshot>   byTick;   // ordered by t
        std::string line;
        int rows = 0;

        while (std::getline(f, line)) {
            if (!line.empty() && line.back() == '\r') line.pop_back();
            if (line.empty() || line[0] == '#') continue;

            std::vector<std::string> f_ = _split(line);

            if (col.empty()) {                       // first non-comment row = header
                for (size_t i = 0; i < f_.size(); ++i) col[_trim(f_[i])] = (int)i;
                for (const char* need : {"t", "sym", "bid", "ask", "ltp"}) {
                    if (!col.count(need)) {
                        fprintf(stderr, "[MarketCsv] %s: header is missing required "
                                        "column '%s'\n", path.c_str(), need);
                        return false;
                    }
                }
                continue;
            }

            auto at = [&](const char* k) -> std::string {
                auto it = col.find(k);
                if (it == col.end() || it->second >= (int)f_.size()) return "";
                return _trim(f_[it->second]);
            };

            Row r;
            const std::string t = at("t");
            if (t.empty()) continue;
            r.sym  = (SIGNED_LONG)std::stoll(at("sym"));
            r.bid  = _paise(at("bid"));
            r.ask  = _paise(at("ask"));
            r.ltp  = _paise(at("ltp"));
            r.spot = _paise(at("spot"));
            byTick[std::stol(t)].push_back(r);
            ++rows;
        }

        _ticks.clear();
        for (auto& [t, snap] : byTick) _ticks.push_back(snap);
        fprintf(stderr, "[MarketCsv] loaded %d rows -> %zu ticks from %s\n",
                rows, _ticks.size(), path.c_str());
        return !_ticks.empty();
    }

    // Build ticks programmatically instead of from a file (handy for focused
    // unit tests that want one exact market state, not a whole replay).
    void addTick(const Snapshot& s) { _ticks.push_back(s); }

    // Push snapshot `i` into the exchange's quote book.
    // Returns the symbols that moved, so the caller can fire onMarketDataEvent
    // for exactly those (that is what the live feed does).
    std::vector<SIGNED_LONG> apply(size_t i) const {
        std::vector<SIGNED_LONG> touched;
        if (i >= _ticks.size()) return touched;
        auto& ex = API2::MockExchange::instance();
        for (const auto& r : _ticks[i]) {
            ex.setQuote(r.sym, r.bid, r.ask, r.ltp, r.spot);
            touched.push_back(r.sym);
        }
        return touched;
    }

    size_t          tickCount() const { return _ticks.size(); }
    const Snapshot& tick(size_t i) const { return _ticks.at(i); }
    bool            empty() const { return _ticks.empty(); }

private:
    // Rupees -> paise. Rounds rather than truncates: 564.57 must become 56457,
    // not 56456 (binary doubles land just under the .5 boundary constantly).
    static SIGNED_LONG _paise(const std::string& s) {
        if (s.empty()) return 0;
        return (SIGNED_LONG)std::llround(std::stod(s) * 100.0);
    }

    static std::vector<std::string> _split(const std::string& line) {
        std::vector<std::string> out;
        std::stringstream ss(line);
        std::string cell;
        while (std::getline(ss, cell, ',')) out.push_back(cell);
        return out;
    }
    static std::string _trim(const std::string& s) {
        const size_t a = s.find_first_not_of(" \t\r\n");
        if (a == std::string::npos) return "";
        const size_t b = s.find_last_not_of(" \t\r\n");
        return s.substr(a, b - a + 1);
    }

    std::vector<Snapshot> _ticks;
};
