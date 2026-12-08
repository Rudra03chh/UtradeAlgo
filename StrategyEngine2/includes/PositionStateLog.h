#pragma once
/**
 * includes/PositionStateLog.h
 *
 * Generic, strategy-agnostic flat-file persistence for a strategy's live
 * position — a DYNAMIC set of legs (any symbols, any count) — plus optional
 * free-form meta (key=value) for strategy-internal state that can't be
 * reconstructed from the position alone (e.g. an entry-time-frozen exit
 * threshold, or which leg is the "ATM" one).
 *
 * Written whenever the position changes (typically every fill), so the file
 * always reflects the current book:
 *   - non-empty / non-flat  → a trade is open (e.g. left running overnight)
 *   - empty / all-flat      → the trade has been closed; a restart starts fresh
 *
 * One file per strategy INSTANCE — the caller picks the path (include an
 * instance-unique token, e.g. a symbol id, to avoid collisions between two
 * instances of the same strategy). The whole file is overwritten each save;
 * no history is kept here (that's what the per-fill [TRADE] log/CSV is for).
 *
 * File format (line-based, human-readable):
 *   pos <sym> <netQty> <avgPx>      ← one line per leg, any number of legs
 *   <key>=<value>                    ← meta, any number of entries
 *
 * Usage (save from wherever you see the full position vector, e.g. onFill):
 *   std::vector<PersistedPosition> legs;
 *   for (auto& p : pos) legs.push_back({p.sym, p.netQty, p.avgEntryPx});
 *   PositionStateLog::save(path, legs, {{"entryMeanX", std::to_string(x)}});
 *
 * Usage (load once at onSetup):
 *   std::vector<PersistedPosition> legs; std::map<std::string,std::string> meta;
 *   PositionStateLog::load(path, legs, meta);
 *   if (PositionStateLog::anyOpen(legs)) { ... recover ... }
 */
#include <string>
#include <map>
#include <vector>
#include <fstream>
#include <sstream>

struct PersistedPosition {
    long long sym    = 0;
    long long netQty = 0;
    double    avgPx  = 0.0;
};

class PositionStateLog {
public:
    // Overwrites the file with the given positions + meta. Positions with
    // netQty==0 are still written (so a leg that has just gone flat is
    // recorded as flat rather than silently dropped). Returns false if the
    // file could not be opened (e.g. missing directory).
    static bool save(const std::string& path,
                      const std::vector<PersistedPosition>& positions,
                      const std::map<std::string, std::string>& meta = {}) {
        std::ofstream f(path, std::ios::out | std::ios::trunc);
        if (!f.is_open()) return false;
        for (auto& p : positions)
            f << "pos " << p.sym << " " << p.netQty << " " << p.avgPx << "\n";
        for (auto& [k, v] : meta)
            f << k << "=" << v << "\n";
        return true;
    }

    // Populates positions + meta from the file. Both are cleared first; on a
    // missing/empty file they stay empty (caller treats that as "start fresh").
    static bool load(const std::string& path,
                      std::vector<PersistedPosition>& positions,
                      std::map<std::string, std::string>& meta) {
        positions.clear();
        meta.clear();
        std::ifstream f(path);
        if (!f.is_open()) return false;
        std::string line;
        while (std::getline(f, line)) {
            if (line.rfind("pos ", 0) == 0) {
                std::istringstream ss(line.substr(4));
                PersistedPosition p;
                ss >> p.sym >> p.netQty >> p.avgPx;
                positions.push_back(p);
            } else {
                auto eq = line.find('=');
                if (eq == std::string::npos) continue;
                meta[line.substr(0, eq)] = line.substr(eq + 1);
            }
        }
        return true;
    }

    // True if the persisted position has at least one non-flat leg — i.e. a
    // trade was still open the last time the file was written.
    static bool anyOpen(const std::vector<PersistedPosition>& positions) {
        for (auto& p : positions) if (p.netQty != 0) return true;
        return false;
    }

    // ── meta getters ──────────────────────────────────────────────────────────
    static double getD(const std::map<std::string, std::string>& meta,
                        const std::string& key, double def = 0.0) {
        auto it = meta.find(key);
        if (it == meta.end()) return def;
        try { return std::stod(it->second); } catch (...) { return def; }
    }
    static long long getI(const std::map<std::string, std::string>& meta,
                           const std::string& key, long long def = 0) {
        auto it = meta.find(key);
        if (it == meta.end()) return def;
        try { return std::stoll(it->second); } catch (...) { return def; }
    }
    static std::string getS(const std::map<std::string, std::string>& meta,
                             const std::string& key, const std::string& def = "") {
        auto it = meta.find(key);
        return it != meta.end() ? it->second : def;
    }
};
