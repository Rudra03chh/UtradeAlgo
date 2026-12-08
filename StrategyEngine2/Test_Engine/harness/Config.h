#pragma once
/**
 * includes_Test/harness/Config.h
 *
 * `key = value` config loader for a strategy's frontend params + run settings.
 * One file per strategy in configs/ (gs5.cfg, skew.cfg, ...).
 *
 * ── Format ────────────────────────────────────────────────────────────────────
 *     # comments and blank lines ignored;  trailing "# ..." also stripped
 *     lotSize    = 65
 *     entryHour  = 9
 *     atm        = 24000        # run setting, see below
 *
 * ── Two kinds of key ──────────────────────────────────────────────────────────
 * FRONTEND PARAMS are the field names exactly as they appear in that strategy's
 * frontend_params.h — WITHOUT the strategy-name suffix. The runner appends the
 * suffix itself, so gs5.cfg says `lotSize = 65` and the strategy receives
 * `lotSizeGammaShortingv5`. Keeping the suffix out of the file means a config
 * can't drift out of sync with the strategy name.
 *
 * RUN SETTINGS are consumed by the runner, never sent to the strategy. They are
 * the keys listed in isRunSetting() below (atm, spot, ticks, vol, liquidity,
 * session times, ...). Anything NOT in that list is treated as a frontend param
 * and forwarded, so adding a new param to a strategy needs no code change here.
 *
 * Every value is a SIGNED_LONG, matching the muTrade frontend (which sends all
 * params as integers). Rates/percentages are therefore scaled — e.g. GS5's
 * rateX1000 = 65 means 6.5%. Non-integer RUN settings (vol, liquidity) are read
 * through getD(), which accepts a decimal.
 */
#include "../mock_api/apiDataTypes.h"

#include <cstdio>
#include <fstream>
#include <map>
#include <set>
#include <sstream>
#include <string>
#include <vector>

class Config {
public:
    bool load(const std::string& path) {
        std::ifstream f(path);
        if (!f) { fprintf(stderr, "[Config] cannot open %s\n", path.c_str()); return false; }

        std::string line;
        int lineNo = 0, n = 0;
        while (std::getline(f, line)) {
            ++lineNo;
            const size_t hash = line.find('#');
            if (hash != std::string::npos) line = line.substr(0, hash);

            const size_t eq = line.find('=');
            if (eq == std::string::npos) {
                if (!_trim(line).empty())
                    fprintf(stderr, "[Config] %s:%d: ignoring unparseable line\n",
                            path.c_str(), lineNo);
                continue;
            }
            const std::string k = _trim(line.substr(0, eq));
            const std::string v = _trim(line.substr(eq + 1));
            if (k.empty() || v.empty()) continue;

            _raw[k] = v;
            _order.push_back(k);
            ++n;
        }
        _path = path;
        fprintf(stderr, "[Config] loaded %d settings from %s\n", n, path.c_str());
        return n > 0;
    }

    bool        has(const std::string& k) const { return _raw.count(k) > 0; }
    const std::string& path() const             { return _path; }

    SIGNED_LONG get(const std::string& k, SIGNED_LONG def = 0) const {
        auto it = _raw.find(k);
        if (it == _raw.end()) return def;
        try { return (SIGNED_LONG)std::stoll(it->second); }
        catch (...) { return def; }
    }
    double getD(const std::string& k, double def = 0.0) const {
        auto it = _raw.find(k);
        if (it == _raw.end()) return def;
        try { return std::stod(it->second); }
        catch (...) { return def; }
    }
    std::string getS(const std::string& k, const std::string& def = "") const {
        auto it = _raw.find(k);
        return it == _raw.end() ? def : it->second;
    }

    /// Keys the RUNNER consumes. Everything else is forwarded to the strategy
    /// as a frontend param — so a new strategy param needs no change here.
    static bool isRunSetting(const std::string& k) {
        static const std::set<std::string> kRun = {
            "atm", "underlying", "expiryDays", "strikes", "step",
            "spot", "ticks", "vol", "rate", "spread", "noise", "drift", "seed",
            "liquidity", "tickSecs",
            "startHour", "startMin", "endHour", "endMin",
            "symbolsCsv", "ticksCsv", "outDir",
        };
        return kRun.count(k) > 0;
    }

    /// Frontend params, in file order (run settings filtered out).
    std::vector<std::pair<std::string, SIGNED_LONG>> params() const {
        std::vector<std::pair<std::string, SIGNED_LONG>> out;
        std::set<std::string> seen;
        for (const auto& k : _order) {
            if (isRunSetting(k) || seen.count(k)) continue;
            seen.insert(k);
            out.push_back({k, get(k)});
        }
        return out;
    }

    /// CLI overrides: --lotSize 130 wins over the file. Applied after load().
    void applyOverrides(int argc, char** argv) {
        for (int i = 1; i + 1 < argc; ++i) {
            const std::string a = argv[i];
            if (a.size() < 3 || a[0] != '-' || a[1] != '-') continue;
            const std::string k = a.substr(2);
            const std::string v = argv[i + 1];
            if (v.size() && (v[0] == '-') && !isdigit((unsigned char)(v.size() > 1 ? v[1] : '0')))
                continue;                       // next token is another flag, not a value
            if (!_raw.count(k)) _order.push_back(k);
            _raw[k] = v;
            ++i;
        }
    }

    void dump(FILE* out) const {
        fprintf(out, "  config: %s\n", _path.c_str());
        for (const auto& k : _order) {
            auto it = _raw.find(k);
            if (it == _raw.end()) continue;
            fprintf(out, "    %-18s = %-12s %s\n", k.c_str(), it->second.c_str(),
                    isRunSetting(k) ? "(run)" : "");
        }
    }

private:
    static std::string _trim(const std::string& s) {
        const size_t a = s.find_first_not_of(" \t\r\n");
        if (a == std::string::npos) return "";
        const size_t b = s.find_last_not_of(" \t\r\n");
        return s.substr(a, b - a + 1);
    }

    std::map<std::string, std::string> _raw;
    std::vector<std::string>           _order;   // preserve file order for dump()
    std::string                        _path;
};
