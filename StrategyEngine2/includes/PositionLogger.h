#pragma once
/**
 * includes/PositionLogger.h
 *
 * Shared, per-strategy position + params logger. One fresh, timestamped file
 * per process run: position_<SHORT>_<YYYYMMDD_HHMMSS>.txt (same naming
 * convention as the per-strategy trade CSVs), with two sections:
 *
 *   1. PARAMS block    — written ONCE, at init (top of the file). The full
 *      frontend-param set as of strategy startup.
 *   2. POSITION block  — below the params. OVERWRITTEN after every trade:
 *      symbol, instrument (e.g. NIFTY), strike, right (CE/PE), expiry, qty,
 *      avg entry price, plus a net-PnL summary line.
 *
 * The whole file is rewritten on each update (cheap — this is a small text
 * file, not a growing log).
 *
 * Usage (from any strategy's exit block):
 *   PositionLogger _posLog;                                  // member
 *   _posLog.init("GS5");                                     // onSetup
 *   _posLog.logParams(paramLine);                             // onSetup (after init)
 *   _posLog.updatePosition(sid, pos, netPnl, ctx);            // onFill
 *
 * Each strategy builds `paramLine` from its own X-macro param list, e.g.:
 *   std::string pl;
 *   #define F(type,name,def) pl += #name "=" + StrategyBase::str(_p.name) + " ";
 *   GS5_PARAM_LIST(F)
 *   #undef F
 */
#include "StrategyBase.h"
#include "OrderReq.h"
#include "PositionStateLog.h"   // PersistedPosition POD (reused by load())
#include <fstream>
#include <sstream>
#include <string>
#include <vector>
#include <map>
#include <chrono>
#include <ctime>
#include <cstdio>
#include <iomanip>
#include <sys/stat.h>
#include <sys/types.h>

// ── Structured log-directory tree ────────────────────────────────────────────
// Builds (mkdir -p style) the per-entry log folder:
//   <base>/<STRAT>/[<subDir>/]<YYYYMMDD>/<HHMMSS>/
// e.g. .../Logs/GS5/20260713/091701/           (GS1-5, no subDir level)
//      .../Logs/Skew/<instanceId>/20260713/121329/ (Skew, keyed by instanceId
//                                                         so every cycle for the
//                                                         same instance nests under
//                                                         one folder)
// <base> is base() below — .../Logs for the live build, .../Test for
// anything compiled with GS_LOG_TEST_MODE (Test_Engine), so e.g. a
// Test_Engine GS1 replay lands at .../Test/GS1/... — a completely separate
// tree from live trading's .../Logs/GS1/..., never mixed.
// Date/time are of the moment the dir is created — i.e. the ENTRY moment when
// called from the first fill of a cycle. Returns the dir path ("" on failure).
namespace LogTree {
    // GS_LOG_TEST_MODE is defined ONLY by Test_Engine/Makefile's CXXFLAGS.
    // This header is shared, unmodified, between the live .so build
    // (externalInterface.cpp) and Test_Engine (which links the REAL
    // signal/decision/exit/hedge blocks against a mock SGContext — see
    // Test_Engine/README.md) — without this split, any Test_Engine replay
    // would write trade/position logs into the SAME directory tree live
    // production reads, right alongside real trading data. The live build
    // never defines the macro, so base() is unchanged there; only
    // Test_Engine's binaries get redirected, to a sibling "Test" folder
    // (not nested inside Logs) so `find`/`grep` over Logs and
    // any live monitoring never see test output at all.
#ifdef GS_LOG_TEST_MODE
    inline const char* base() {
        return "/home/utrade/Utrade/muTrade_3.0_Linux_Converge/configs_bg/Logs/Test";
    }
#else
    inline const char* base() {
        return "/home/utrade/Utrade/muTrade_3.0_Linux_Converge/configs_bg/Logs";
    }
#endif
    inline bool mkdirp(const std::string& path) {
        std::string cur;
        for (size_t i = 0; i < path.size(); ++i) {
            cur += path[i];
            if (path[i] == '/' || i + 1 == path.size()) {
                if (cur == "/" || cur.empty()) continue;
                ::mkdir(cur.c_str(), 0755);   // EEXIST is fine
            }
        }
        struct stat st;
        return ::stat(path.c_str(), &st) == 0 && S_ISDIR(st.st_mode);
    }
    inline std::string entryDir(const std::string& strat,
                                const std::string& subDir = "") {
        // clock_gettime(CLOCK_REALTIME), NOT ::time(nullptr): Test_Engine's
        // MockClock.h interposes an extern "C" time() that returns the
        // SIMULATED session clock (so pastTime()/timeReached()/dteYearsOf()
        // see sim time, correctly) — but every simulated session starts at
        // the same time-of-day (e.g. 09:20:00), so ::time(nullptr) here
        // would return the IDENTICAL value on every separate Test_Engine
        // run, folding them all onto one shared date/time folder that each
        // subsequent run truncates (std::ios::trunc) out from under any
        // still-running earlier one — silently losing rows (this is what
        // was happening to hedge fills logged by a still-running replay
        // before a second, later replay truncated the same file). MockClock
        // does NOT interpose clock_gettime (see its own header comment: "not
        // time(), or we would recurse"), so reading the real clock through
        // it — the same technique Test_Engine/harness/LogStamp.h already
        // uses for its own timestamps — always returns genuine, distinct
        // wall-clock time in both the live build and Test_Engine. Folder
        // NAME format (YYYYMMDD/HHMMSS) is unchanged from before — only the
        // clock SOURCE moved — so this doesn't touch the live build's
        // existing on-disk layout, just fixes what feeds it.
        struct timespec ts;
        ::clock_gettime(CLOCK_REALTIME, &ts);
        time_t t = ts.tv_sec;
        struct tm lt; localtime_r(&t, &lt);
        char datebuf[16], timebuf[16];
        snprintf(datebuf, sizeof(datebuf), "%04d%02d%02d",
                 1900 + lt.tm_year, 1 + lt.tm_mon, lt.tm_mday);
        snprintf(timebuf, sizeof(timebuf), "%02d%02d%02d",
                 lt.tm_hour, lt.tm_min, lt.tm_sec);
        std::string dir = std::string(base()) + "/" + strat;
        if (!subDir.empty()) dir += "/" + subDir;
        dir += "/" + std::string(datebuf) + "/" + std::string(timebuf);
        return mkdirp(dir) ? dir : std::string();
    }
    // Instance-level folder (one level above the per-cycle date/time dirs) —
    // e.g. .../Logs/Skew/<instanceId>/ — for files that persist ACROSS
    // cycles AND across days for the same instance: position.txt
    // (recovery/display). mkdir-p'd; "" on failure.
    inline std::string instanceDir(const std::string& strat, const std::string& instanceId) {
        std::string dir = std::string(base()) + "/" + strat + "/" + instanceId;
        return mkdirp(dir) ? dir : std::string();
    }
    // Day-level folder — one level BELOW instanceDir, one level ABOVE the
    // per-cycle time dir entryDir() would create for the same day:
    //   <base>/<strat>/[subDir/]<YYYYMMDD>/
    // e.g. .../Logs/Skew/<instanceId>/20260716/ — for a file that spans
    // the whole trading day but must not survive across days (Skew's daily
    // Skew_logger.csv). Same real-clock source as entryDir (clock_gettime,
    // not ::time(nullptr) — see entryDir's comment). mkdir-p'd; "" on failure.
    inline std::string dayDir(const std::string& strat,
                              const std::string& subDir = "") {
        struct timespec ts;
        ::clock_gettime(CLOCK_REALTIME, &ts);
        time_t t = ts.tv_sec;
        struct tm lt; localtime_r(&t, &lt);
        char datebuf[16];
        snprintf(datebuf, sizeof(datebuf), "%04d%02d%02d",
                 1900 + lt.tm_year, 1 + lt.tm_mon, lt.tm_mday);
        std::string dir = std::string(base()) + "/" + strat;
        if (!subDir.empty()) dir += "/" + subDir;
        dir += "/" + std::string(datebuf);
        return mkdirp(dir) ? dir : std::string();
    }
}

class PositionLogger {
public:
    // shortName e.g. "GS1".."GS5", "SK". dir defaults to the standard Logs
    // location.
    //
    // instanceId ("" by default): if empty, the file is timestamped per
    // process run — position_<SHORT>_<YYYYMMDD_HHMMSS>.txt — a fresh file
    // every (re)start, matching GS1-5's one-shot-per-day intraday strategies.
    // If non-empty, the file is named position_<SHORT>_<instanceId>.txt
    // instead — STABLE across restarts as long as the same instanceId is
    // passed again (e.g. a frontend param the user re-enters unchanged the
    // next day). Used by Skew, which holds positions overnight across
    // multiple days/restarts and needs the position log to keep landing in
    // the SAME file rather than fragmenting into a new one every restart.
    void init(const std::string& shortName,
              const std::string& instanceId = "",
              const std::string& dir =
                  "/home/utrade/Utrade/muTrade_3.0_Linux_Converge/configs_bg/Logs") {
        _shortName = shortName;
        char fname[256];
        if (!instanceId.empty()) {
            snprintf(fname, sizeof(fname), "%s/position_%s_%s.txt",
                     dir.c_str(), shortName.c_str(), instanceId.c_str());
        } else {
            // clock_gettime, not ::time(nullptr) — see LogTree::entryDir's
            // comment above: Test_Engine's MockClock interposes time() with
            // the simulated session clock, which is identical across every
            // separate run and would collide every fresh-per-run filename
            // this branch is meant to produce onto the same path.
            struct timespec ts;
            ::clock_gettime(CLOCK_REALTIME, &ts);
            time_t t = ts.tv_sec;
            struct tm* lt = localtime(&t);
            snprintf(fname, sizeof(fname), "%s/position_%s_%04d%02d%02d_%02d%02d%02d.txt",
                     dir.c_str(), shortName.c_str(),
                     1900 + lt->tm_year, 1 + lt->tm_mon, lt->tm_mday,
                     lt->tm_hour, lt->tm_min, lt->tm_sec);
        }
        _dir  = dir;
        _path = fname;
        _paramsBlock.clear();
        _positionBlock.clear();
        _metaBlock.clear();
        _inited = true;
        _rewrite();
    }

    // Direct-path init — write to <dir>/<filename> exactly (used for the
    // per-entry-cycle position.csv inside a LogTree::entryDir folder).
    void initAt(const std::string& dir, const std::string& filename,
                const std::string& shortName) {
        _shortName = shortName;
        _dir  = dir;
        _path = dir + "/" + filename;
        _paramsBlock.clear();
        _positionBlock.clear();
        _metaBlock.clear();
        _inited = true;
        _rewrite();
    }

    // ONE stable file per strategy per CALENDAR DAY — <base>/<shortName>/
    // <YYYYMMDD>/position.txt, via LogTree::dayDir(). Unlike init()/initAt(),
    // this does NOT truncate an existing file: if the strategy restarts
    // intraday, today's file (with yesterday's — i.e. this morning's — POSITION
    // and META blocks already on disk from before the restart) is left exactly
    // as-is so the caller can PositionLogger::load(path(), ...) it BEFORE the
    // first logParams()/updatePosition() call overwrites it. Returns false
    // (inited() stays false) if the day-dir can't be created.
    //
    // A fresh file every calendar day is intentional: GS1-5 are one-shot
    // intraday strategies that flatten by EOD (see exit/GammaShorting_v1.h),
    // so an incomplete build recovered on restart should only ever resume
    // SAME-DAY — see the restart logic in signal/GammaShorting_v1.h::onSetup.
    bool initDaily(const std::string& shortName, const std::string& subDir = "") {
        std::string dir = LogTree::dayDir(shortName, subDir);
        if (dir.empty()) { _inited = false; return false; }
        _shortName = shortName;
        _dir  = dir;
        _path = dir + "/position.txt";
        _paramsBlock.clear();
        _positionBlock.clear();
        _metaBlock.clear();
        _inited = true;
        // Deliberately no _rewrite() here — see comment above. If path()
        // doesn't exist yet on disk, the first logParams()/updatePosition()/
        // updateMeta() call creates it via the normal _rewrite() path.
        return true;
    }

    bool inited() const { return _inited; }
    const std::string& path() const { return _path; }
    bool exists() const {
        std::ifstream f(_path);
        return f.good();
    }

    // Rename the log file in place (e.g. to mark a stopped/finished instance
    // — see Skew's EXIT_EOD, which renames to skew_stopped_<id>.txt) and keep
    // writing to that new path afterward. No-op if init() hasn't run yet.
    void renameTo(const std::string& newFilename) {
        if (!_inited) return;
        std::string newPath = _dir + "/" + newFilename;
        std::rename(_path.c_str(), newPath.c_str());
        _path = newPath;
        _rewrite();   // covers both the renamed file and the case the old
                       // path didn't exist yet (rename() would silently fail)
    }

    // Write the PARAMS block (top of file) once, as of right now. Call once
    // per process start, right after init().
    void logParams(const std::string& paramLine) {
        if (!_inited) return;
        std::ostringstream b;
        b << "================ PARAMS (as of " << _now() << ") ================\n";
        b << "strategy : " << _shortName << "\n";
        b << paramLine << "\n";
        b << "==================================================================\n";
        _paramsBlock = b.str();
        _rewrite();
    }

    // Overwrite the position block with the current holdings + net PnL.
    // Call after every trade (fill).
    void updatePosition(int sid, const std::vector<Position>& pos,
                        double netPnl, StrategyContext& ctx) {
        if (!_inited) return;
        std::ostringstream b;
        b << "================ POSITION (updated " << _now() << ") ================\n";
        b << "strategy : " << _shortName << "\n";
        b << "net_pnl  : " << StrategyBase::str(netPnl) << "\n";
        char hdr[220];
        snprintf(hdr, sizeof(hdr), "%-12s %-10s %-12s %-5s %-12s %10s %12s\n",
                 "symbol", "instrument", "strike", "right", "expiry", "qty", "avg_px");
        b << hdr;
        for (auto& p : pos) {
            char row[220];
            snprintf(row, sizeof(row), "%-12lld %-10s %-12s %-5s %-12s %10lld %12s\n",
                     (long long)p.sym,
                     ctx.instrumentNameOf(p.sym).c_str(),
                     StrategyBase::str(ctx.strikeOf(p.sym)).c_str(),
                     ctx.optionRightOf(p.sym).c_str(),
                     ctx.expOf(p.sym).c_str(),
                     (long long)p.netQty,
                     StrategyBase::str(p.avgEntryPx).c_str());
            b << row;
        }
        b << "==================================================================\n";
        _positionBlock = b.str();
        _rewrite();
    }

    // ── META block ────────────────────────────────────────────────────────────
    // key=value lines of strategy-internal state that can't be reconstructed
    // from the position table alone (leg mapping, entry-frozen thresholds,
    // PnL accumulators). Overwritten on every call; read back by load().
    // This is what lets Skew keep ALL its restart-recovery state in the ONE
    // position.txt file instead of a second bespoke .log file.
    void updateMeta(const std::map<std::string, std::string>& meta) {
        if (!_inited) return;
        std::ostringstream b;
        b << "================ META (updated " << _now() << ") ================\n";
        for (auto& [k, v] : meta) b << k << "=" << v << "\n";
        b << "==================================================================\n";
        _metaBlock = b.str();
        _rewrite();
    }

    // ── Static recovery reader ────────────────────────────────────────────────
    // Parses a file written by this class: position-table rows -> positions
    // (only non-flat legs), META key=value lines -> meta. Row parsing takes
    // sym = FIRST token and qty/avgPx = LAST TWO tokens — never a fixed
    // column count, because optionRightOf(sym) can legitimately be "" in the
    // written file (observed in production), which drops that column's token
    // and would shift a positional parse. Returns false if the file can't be
    // opened (caller treats as fresh start).
    static bool load(const std::string& path,
                     std::vector<PersistedPosition>& positions,
                     std::map<std::string, std::string>& meta) {
        positions.clear();
        meta.clear();
        std::ifstream f(path);
        if (!f.is_open()) return false;
        std::string line;
        int section = 0;   // 0=outside, 1=position table, 2=meta
        while (std::getline(f, line)) {
            if (line.find("META (updated") != std::string::npos) { section = 2; continue; }
            if (line.find("PARAMS (as of") != std::string::npos)  { section = 0; continue; }
            if (line.find("POSITION (updated") != std::string::npos) { section = 0; continue; }
            if (line.rfind("====", 0) == 0) { if (section == 1) section = 0; continue; }
            if (section == 0) {
                if (line.rfind("symbol", 0) == 0) section = 1;   // table header row
                continue;
            }
            if (section == 1) {
                std::istringstream ss(line);
                std::vector<std::string> tok; std::string t;
                while (ss >> t) tok.push_back(t);
                if (tok.size() < 3) continue;
                try {
                    PersistedPosition p;
                    p.sym    = std::stoll(tok.front());
                    p.netQty = std::stoll(tok[tok.size() - 2]);
                    p.avgPx  = std::stod(tok[tok.size() - 1]);
                    if (p.netQty != 0) positions.push_back(p);
                } catch (...) {}
            } else {   // meta
                auto eq = line.find('=');
                if (eq == std::string::npos) continue;
                meta[line.substr(0, eq)] = line.substr(eq + 1);
            }
        }
        return true;
    }

private:
    std::string _shortName;
    std::string _dir;
    std::string _path;
    std::string _paramsBlock;
    std::string _positionBlock;
    std::string _metaBlock;
    bool _inited = false;

    // HH:MM:SS.mmm only — matches every other logger's timestamp format
    // (trades.csv's timestamp column, Skew_logger.csv, etc.). No date
    // prefix: this file is rewritten in place on every update, so "as of"/
    // "updated" only ever needs to answer "when today", and callers that
    // also need the date already have their own separate date column.
    static std::string _now() {
        auto tp = std::chrono::system_clock::now();
        std::time_t tt = std::chrono::system_clock::to_time_t(tp);
        auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                      tp.time_since_epoch()).count() % 1000;
        struct tm lt; localtime_r(&tt, &lt);
        char buf[16];
        snprintf(buf, sizeof(buf), "%02d:%02d:%02d.%03lld",
                 lt.tm_hour, lt.tm_min, lt.tm_sec, (long long)ms);
        return buf;
    }

    void _rewrite() {
        std::ofstream f(_path, std::ios::out | std::ios::trunc);
        if (!f.is_open()) return;
        f << _paramsBlock << "\n" << _positionBlock << "\n" << _metaBlock;
        f.flush();
    }
};

// One row: what's actually held for a single leg (straddle OR hedge — the
// caller decides which file to write to, this class doesn't care). Reused
// for both LegPositionCsv::save() and ::load() so the column order can't
// drift between writer and reader.
struct LegRow {
    SIGNED_LONG sym    = 0;
    std::string right;      // "CE" / "PE"
    double      strike = 0.0;
    SIGNED_LONG qty    = 0;   // net qty (negative = short)
    double      avgPx  = 0.0;
};

// ── LegPositionCsv ────────────────────────────────────────────────────────
// A plain, single-purpose CSV — symbol,right,strike,qty,avg_px — one file
// per role (straddle vs. hedge), split out of the combined position.txt's
// POSITION table so each file's content is unambiguous on its own: a
// non-empty straddle_position.csv IS the straddle book, independent of
// whatever position.txt's now-stale META block might separately claim.
// Overwritten in place on every update — same "cheap small file" model as
// PositionLogger. See GammaShortSignal::onSetup / exit block for callers.
class LegPositionCsv {
public:
    // filename e.g. "straddle_position.csv" / "hedge_position.csv", written
    // into today's LogTree::dayDir("GS1") folder — same daily folder
    // position.txt already lives in.
    bool init(const std::string& shortName, const std::string& filename) {
        std::string dir = LogTree::dayDir(shortName);
        if (dir.empty()) { _inited = false; return false; }
        _path = dir + "/" + filename;
        _inited = true;
        return true;
    }

    bool inited() const { return _inited; }
    const std::string& path() const { return _path; }

    // Overwrite the file with exactly these rows (empty rows == empty file
    // body, header only — i.e. "flat", same convention as position.txt's
    // POSITION table today).
    void save(const std::vector<LegRow>& rows) {
        if (!_inited) return;
        std::ofstream f(_path, std::ios::out | std::ios::trunc);
        if (!f.is_open()) return;
        f << "symbol,right,strike,qty,avg_px\n";
        for (auto& r : rows) {
            f << r.sym << "," << r.right << ","
              << StrategyBase::str(r.strike) << "," << r.qty << ","
              << std::fixed << std::setprecision(2) << r.avgPx << "\n";
        }
        f.flush();
    }

    // Reads rows back. Returns false only if the file cannot be opened at
    // all (missing — e.g. first-ever run, no restart history yet); an
    // existing-but-empty file (flat) returns true with an empty vector,
    // which the caller must treat as "genuinely flat", not "read failed".
    static bool load(const std::string& path, std::vector<LegRow>& rows) {
        rows.clear();
        std::ifstream f(path);
        if (!f.is_open()) return false;
        std::string line;
        std::getline(f, line);   // header
        while (std::getline(f, line)) {
            if (line.empty()) continue;
            std::stringstream ss(line);
            std::string symS, right, strikeS, qtyS, avgPxS;
            if (!std::getline(ss, symS, ','))    continue;
            if (!std::getline(ss, right, ','))   continue;
            if (!std::getline(ss, strikeS, ',')) continue;
            if (!std::getline(ss, qtyS, ','))    continue;
            if (!std::getline(ss, avgPxS, ','))  continue;
            try {
                LegRow r;
                r.sym    = std::stoll(symS);
                r.right  = right;
                r.strike = std::stod(strikeS);
                r.qty    = std::stoll(qtyS);
                r.avgPx  = std::stod(avgPxS);
                if (r.qty != 0) rows.push_back(r);
            } catch (...) {}
        }
        return true;
    }

private:
    std::string _path;
    bool        _inited = false;
};

// One row: the full state of a single scheduled tranche (GammaShorting_v3).
// Each row is one independent short-straddle tranche. targetQty remains the
// cumulative scheduled target (195,390,585...), while trancheQty is this row's
// own allocation (normally 195 each). ceFilledQty/peFilledQty and ceAvgPx/
// peAvgPx belong ONLY to this tranche. Hedge buys live in HedgeCloseLog as a
// separate virtual long book. Recovery sums all tranche shorts and all hedge
// buys by symbol; it never treats a hedge reduction as entry quantity that a
// later tranche must refill.
struct TrancheRow {
    int         trancheId      = 0;      // 1-based
    int         schedHour      = 0;
    int         schedMin       = 0;
    SIGNED_LONG targetQty      = 0;       // frozen once first computed for this tranche
    double      strike         = 0.0;     // ATM strike this tranche traded at (frozen)
    SIGNED_LONG ceSym          = 0;
    SIGNED_LONG peSym          = 0;
    SIGNED_LONG ceFilledQty    = 0;       // SELL qty filled for this tranche only
    SIGNED_LONG peFilledQty    = 0;       // SELL qty filled for this tranche only
    bool        complete       = false;   // both per-tranche fills reached trancheQty
    double      ceAvgPx        = 0.0;     // weighted SELL avg for this tranche's CE
    double      peAvgPx        = 0.0;     // weighted SELL avg for this tranche's PE
    SIGNED_LONG trancheQty     = 0;       // this tranche's own planned CE/PE qty
    bool        legacyCumulative = false; // load-only migration marker
};

// ── TranchePositionCsv ───────────────────────────────────────────────────
// Per-tranche ledger for GammaShorting_v3's staggered entry — one row per
// scheduled tranche (1..numTranches), overwritten in place on every update,
// same "cheap small file, full rewrite" model as LegPositionCsv above.
// This is the ONLY thing that lets a restart know, PER TRANCHE, whether its
// target was reached before the process died — GS3's own PositionManager
// state does not survive a restart (see GammaShortV3Signal::onSetup), so
// without this file a restart has no way to tell "tranche 2 finished" apart
// from "tranche 2 never started".
class TranchePositionCsv {
public:
    bool init(const std::string& shortName, const std::string& filename) {
        std::string dir = LogTree::dayDir(shortName);
        if (dir.empty()) { _inited = false; return false; }
        _path = dir + "/" + filename;
        _inited = true;
        return true;
    }

    bool inited() const { return _inited; }
    const std::string& path() const { return _path; }

    // Overwrite the file with exactly these rows, ordered by trancheId.
    void save(const std::vector<TrancheRow>& rows) {
        if (!_inited) return;
        std::ofstream f(_path, std::ios::out | std::ios::trunc);
        if (!f.is_open()) return;
        f << "trancheId,schedHour,schedMin,targetQty,strike,ceSym,peSym,"
             "ceFilledQty,peFilledQty,complete,ceAvgPx,peAvgPx,trancheQty\n";
        for (auto& r : rows) {
            f << r.trancheId << "," << r.schedHour << "," << r.schedMin << ","
              << r.targetQty << "," << StrategyBase::str(r.strike) << ","
              << r.ceSym << "," << r.peSym << ","
              << r.ceFilledQty << "," << r.peFilledQty << ","
              << (r.complete ? 1 : 0) << ","
              << StrategyBase::str(r.ceAvgPx) << ","
              << StrategyBase::str(r.peAvgPx) << ","
              << r.trancheQty << "\n";
        }
        f.flush();
    }

    // Reads rows back. Returns false only if the file cannot be opened at all
    // (missing — first-ever run today, no restart history yet). An
    // existing-but-empty file returns true with an empty vector.
    static bool load(const std::string& path, std::vector<TrancheRow>& rows) {
        rows.clear();
        std::ifstream f(path);
        if (!f.is_open()) return false;
        std::string line;
        std::getline(f, line);   // header
        while (std::getline(f, line)) {
            if (line.empty()) continue;
            std::stringstream ss(line);
            std::string idS, hS, mS, tgtS, strikeS, ceS, peS, ceFS, peFS, compS,
                        ceAvgS, peAvgS, trancheQtyS;
            if (!std::getline(ss, idS, ','))     continue;
            if (!std::getline(ss, hS, ','))      continue;
            if (!std::getline(ss, mS, ','))      continue;
            if (!std::getline(ss, tgtS, ','))    continue;
            if (!std::getline(ss, strikeS, ',')) continue;
            if (!std::getline(ss, ceS, ','))     continue;
            if (!std::getline(ss, peS, ','))     continue;
            if (!std::getline(ss, ceFS, ','))    continue;
            if (!std::getline(ss, peFS, ','))    continue;
            if (!std::getline(ss, compS, ','))   continue;
            // Backward-compatible with the old ten-column file. Missing
            // averages stay zero because the historical cost basis is
            // unknowable; never invent one from later fills or market prices.
            std::getline(ss, ceAvgS, ',');
            std::getline(ss, peAvgS, ',');
            std::getline(ss, trancheQtyS, ',');
            try {
                TrancheRow r;
                r.trancheId   = std::stoi(idS);
                r.schedHour   = std::stoi(hS);
                r.schedMin    = std::stoi(mS);
                r.targetQty   = std::stoll(tgtS);
                r.strike      = std::stod(strikeS);
                r.ceSym       = std::stoll(ceS);
                r.peSym       = std::stoll(peS);
                r.ceFilledQty = std::stoll(ceFS);
                r.peFilledQty = std::stoll(peFS);
                r.complete    = std::stoi(compS) != 0;
                r.ceAvgPx     = ceAvgS.empty() ? 0.0 : std::stod(ceAvgS);
                r.peAvgPx     = peAvgS.empty() ? 0.0 : std::stod(peAvgS);
                r.trancheQty  = trancheQtyS.empty() ? 0 : std::stoll(trancheQtyS);
                r.legacyCumulative = trancheQtyS.empty();
                rows.push_back(r);
            } catch (...) {}
        }
        return true;
    }

private:
    std::string _path;
    bool        _inited = false;
};

// ── HedgeCloseLog ─────────────────────────────────────────────────────────
// Append-only record of hedge BUY events. V3 buys back an existing tranche
// leg rather than opening V1's synthetic-forward hedge, but these fills still
// form an independent virtual long book with their own weighted buy average.
// One row per fill records only the CE or PE actually hedged. Keeping this
// separate from tranche_position.csv ensures a hedge can never make a
// completed tranche look incomplete or change a later tranche's allocation.
struct HedgeCloseRow {
    std::string timestamp;
    int         trancheId       = 0;   // which tranche's leg this closed
    SIGNED_LONG sym             = 0;
    std::string right;                 // "CE" / "PE"
    double      strike          = 0.0;
    SIGNED_LONG qtyClosed       = 0;    // always positive — a BUY-to-close qty
    SIGNED_LONG resultingNetQty = 0;    // netQty at sym right after this fill
    double      resultingDelta  = 0.0;  // portfolio D immediately after (Dproj)
    double      fillPx          = 0.0;  // rupees; this hedge BUY fill price
    double      hedgeAvgPx      = 0.0;  // cumulative weighted BUY avg for this sym
};

class HedgeCloseLog {
public:
    bool init(const std::string& shortName, const std::string& filename) {
        std::string dir = LogTree::dayDir(shortName);
        if (dir.empty()) { _inited = false; return false; }
        _path = dir + "/" + filename;
        _inited = true;
        // Append-only: write the header once, only if the file doesn't
        // already exist today (a restart must not re-truncate history).
        std::ifstream probe(_path);
        bool existed = probe.good();
        probe.close();
        if (!existed) {
            std::ofstream f(_path, std::ios::out | std::ios::app);
            if (f.is_open())
                f << "timestamp,trancheId,sym,right,strike,qtyClosed,resultingNetQty,resultingDelta,fillPx,hedgeAvgPx\n";
        }
        return true;
    }

    bool inited() const { return _inited; }
    const std::string& path() const { return _path; }

    // Wipes the file back to header-only. The ONE deliberate exception to
    // "never truncates, never rewrites prior rows" (see append() below): a
    // squareoff is a terminal exit, so the hedge-close history that exists
    // purely to reconstruct an IN-PROGRESS tranche book on restart has
    // nothing left to reconstruct once flat. Left un-truncated, a restart
    // after squareoff would still sum this file's old qtyClosed rows into
    // _hedgeQtyBySym while the tranche side (tranche_position.csv) is
    // correctly cleared to empty — netting to a phantom LONG position that
    // was never real (a hedge close only ever reduces a short; it never
    // stands alone). Caller must also clear its own in-memory
    // _hedgeQtyBySym/_hedgeAvgBySym maps — this only resets the file.
    void truncate() {
        if (!_inited) return;
        std::ofstream f(_path, std::ios::out | std::ios::trunc);
        if (f.is_open())
            f << "timestamp,trancheId,sym,right,strike,qtyClosed,resultingNetQty,resultingDelta,fillPx,hedgeAvgPx\n";
    }

    // Appends ONE row — never truncates, never rewrites prior rows.
    void append(const HedgeCloseRow& r) {
        if (!_inited) return;
        std::ofstream f(_path, std::ios::out | std::ios::app);
        if (!f.is_open()) return;
        f << r.timestamp << "," << r.trancheId << "," << r.sym << ","
          << r.right << "," << StrategyBase::str(r.strike) << ","
          << r.qtyClosed << "," << r.resultingNetQty << ","
          << r.resultingDelta << "," << StrategyBase::str(r.fillPx) << ","
          << StrategyBase::str(r.hedgeAvgPx) << "\n";
        f.flush();
    }

    // Reads all rows back (restart recovery needs the FULL history — unlike
    // TranchePositionCsv::load's "current snapshot", this is an append-only
    // log, so every row matters for summing total qtyClosed per symbol).
    // Returns false only if the file cannot be opened at all.
    static bool load(const std::string& path, std::vector<HedgeCloseRow>& rows) {
        rows.clear();
        std::ifstream f(path);
        if (!f.is_open()) return false;
        std::string line;
        std::getline(f, line);   // header
        while (std::getline(f, line)) {
            if (line.empty()) continue;
            std::stringstream ss(line);
            std::string tsS, idS, symS, right, strikeS, qtyS, netS, deltaS,
                        fillPxS, hedgeAvgS;
            if (!std::getline(ss, tsS, ','))     continue;
            if (!std::getline(ss, idS, ','))     continue;
            if (!std::getline(ss, symS, ','))    continue;
            if (!std::getline(ss, right, ','))   continue;
            if (!std::getline(ss, strikeS, ',')) continue;
            if (!std::getline(ss, qtyS, ','))    continue;
            if (!std::getline(ss, netS, ','))    continue;
            if (!std::getline(ss, deltaS, ','))  continue;
            // Optional for compatibility with the old eight-column append log.
            std::getline(ss, fillPxS, ',');
            std::getline(ss, hedgeAvgS, ',');
            try {
                HedgeCloseRow r;
                r.timestamp       = tsS;
                r.trancheId       = std::stoi(idS);
                r.sym             = std::stoll(symS);
                r.right           = right;
                r.strike          = std::stod(strikeS);
                r.qtyClosed       = std::stoll(qtyS);
                r.resultingNetQty = std::stoll(netS);
                r.resultingDelta  = std::stod(deltaS);
                r.fillPx          = fillPxS.empty() ? 0.0 : std::stod(fillPxS);
                r.hedgeAvgPx      = hedgeAvgS.empty() ? 0.0 : std::stod(hedgeAvgS);
                rows.push_back(r);
            } catch (...) {}
        }
        return true;
    }

private:
    std::string _path;
    bool        _inited = false;
};
