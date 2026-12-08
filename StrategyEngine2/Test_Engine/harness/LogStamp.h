#pragma once
/**
 * includes_Test/LogStamp.h
 *
 * Prefixes every line the strategy writes to stderr with a timestamp, to
 * microsecond (6-decimal) precision — WITHOUT touching production code.
 *
 * ── Why a pipe ────────────────────────────────────────────────────────────────
 * StrategyBase::log() does a bare `fprintf(stderr, "%s\n", msg)`. There is no
 * hook, no format string we own, and we are not editing it. So we replace the
 * stderr FILE DESCRIPTOR with the write end of a pipe, and run a reader thread
 * that stamps each line and forwards it to the real stderr. Everything the
 * strategy (and StrategyBase, and the blocks) logs gets stamped — including the
 * fprintf calls that never go through log().
 *
 * ── The two clocks, and why both are printed ──────────────────────────────────
 *     real  — actual elapsed wall time, microsecond precision. This is the one
 *             you want for ordering and latency: it always moves forward.
 *     sim   — the SIMULATED session clock the strategy itself sees
 *             (MockClock — what pastTime()/timeReached()/dteYearsOf() read).
 *             It is constant within a tick, because every event in a tick
 *             genuinely happens at the same simulated instant.
 *
 *     [14:03:11.482913 | sim 09:20:00] [GS5 Dec] ENTER_STRADDLE zone=LOW ...
 *
 * Printing only `sim` would give you six decimals that never change; printing
 * only `real` would lose the session time the strategy is actually gating on.
 *
 * ── Usage ─────────────────────────────────────────────────────────────────────
 *     int main() {
 *         LogStamp stamp;        // stderr is stamped for this object's lifetime
 *         ...
 *     }                          // restores stderr, drains the pipe, joins
 */
#include "MockClock.h"

#include <atomic>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <string>
#include <thread>
#include <unistd.h>

class LogStamp {
public:
    /// path empty  -> stamped lines go to the real stderr.
    /// path given  -> stamped lines go to that FILE (e.g. a per-run debug.log),
    ///                keeping the console clean for the trade blotter.
    explicit LogStamp(const std::string& path = "") {
        if (::pipe(_fd) != 0) return;                 // give up quietly; logs stay raw
        _savedStderr = ::dup(STDERR_FILENO);
        if (_savedStderr < 0) { _close(); return; }

        ::fflush(stderr);
        if (::dup2(_fd[1], STDERR_FILENO) < 0) { _close(); return; }
        ::close(_fd[1]);
        _fd[1] = -1;

        if (path.empty()) {
            _out = ::fdopen(_savedStderr, "w");       // the ORIGINAL stderr
            _ownSaved = true;
        } else {
            _out = ::fopen(path.c_str(), "w");
        }
        if (!_out) { _restore(); return; }

        _active = true;
        _reader = std::thread([this] { _pump(); });
    }

    ~LogStamp() {
        if (!_active) return;
        ::fflush(stderr);
        _restore();                                   // closes the write end -> reader sees EOF
        if (_reader.joinable()) _reader.join();
        if (_out) { ::fflush(_out); ::fclose(_out); _out = nullptr; }
        // fclose(_out) already closed _savedStderr when we fdopen'd it.
        if (!_ownSaved && _savedStderr >= 0) { ::close(_savedStderr); _savedStderr = -1; }
    }

    LogStamp(const LogStamp&)            = delete;
    LogStamp& operator=(const LogStamp&) = delete;

private:
    void _pump() {
        std::string line;
        char        buf[4096];
        ssize_t     n;
        while ((n = ::read(_fd[0], buf, sizeof(buf))) > 0) {
            for (ssize_t i = 0; i < n; ++i) {
                if (buf[i] == '\n') { _emit(line); line.clear(); }
                else                 line.push_back(buf[i]);
            }
        }
        if (!line.empty()) _emit(line);               // unterminated tail
        ::close(_fd[0]);
        _fd[0] = -1;
    }

    void _emit(const std::string& line) {
        // REAL time, to the microsecond. clock_gettime, not time(), so MockClock's
        // interposed time() cannot flatten this to whole seconds.
        struct timespec ts;
        ::clock_gettime(CLOCK_REALTIME, &ts);
        struct tm rt;
        ::localtime_r(&ts.tv_sec, &rt);

        // SIMULATED session time — what the strategy's time gates actually read.
        // Milliseconds shown because a tick is 100ms: without them, every line in
        // a tick would carry the same second and you could not tell ticks apart.
        char sim[16];
        MockClock::hhmmssms(sim, sizeof(sim));

        ::fprintf(_out, "[%02d:%02d:%02d.%06ld | sim %s] %s\n",
                  rt.tm_hour, rt.tm_min, rt.tm_sec, ts.tv_nsec / 1000,
                  sim, line.c_str());

        // Flush periodically, NOT per line. The strategies log several lines per
        // symbol per tick, so a 2000-tick run over a 50-leg chain emits ~1M lines;
        // an fflush on each one dominates the runtime. The destructor flushes, so
        // a completed run always has a complete log — only a hard crash could lose
        // the last few hundred lines.
        if (++_sinceFlush >= 512) { ::fflush(_out); _sinceFlush = 0; }
    }

    void _restore() {
        ::fflush(stderr);
        if (_savedStderr >= 0) ::dup2(_savedStderr, STDERR_FILENO);
        if (_fd[1] >= 0) { ::close(_fd[1]); _fd[1] = -1; }
        _active = false;
    }
    void _close() {
        if (_fd[0] >= 0) { ::close(_fd[0]); _fd[0] = -1; }
        if (_fd[1] >= 0) { ::close(_fd[1]); _fd[1] = -1; }
    }

    int         _fd[2]       = {-1, -1};
    int         _savedStderr = -1;
    FILE*       _out         = nullptr;
    bool        _active      = false;
    bool        _ownSaved    = false;   // true if _out wraps _savedStderr
    int         _sinceFlush  = 0;
    std::thread _reader;
};
