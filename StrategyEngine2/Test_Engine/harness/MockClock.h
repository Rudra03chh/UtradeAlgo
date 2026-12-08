#pragma once
/**
 * includes_Test/harness/MockClock.h
 *
 * A controllable wall clock for the strategy code — WITHOUT touching production.
 *
 * ── Why this is necessary ─────────────────────────────────────────────────────
 * StrategyBase reads the REAL clock, not the replay's tick index:
 *     pastTime()   / timeReached()  -> ::time(nullptr) + localtime()
 *     dteYearsOf() / dteYears()     -> ::time(nullptr)
 * So a replay would inherit whatever time you happened to run it at. Run it after
 * 15:20 and GS5's EOD exit fires the moment it has a position — the strategy
 * squares off instantly and the day never plays out. Run it before 09:17 and it
 * never enters at all. Results would depend on the wall clock.
 *
 * ── How it works ──────────────────────────────────────────────────────────────
 * We define `time()` in the test binary itself. On Linux the executable's
 * definition interposes ahead of libc's for every call made from our code, so
 * StrategyBase's `::time(nullptr)` lands here and gets our simulated epoch. The
 * real clock is read via clock_gettime(), so there is no recursion back into us.
 *
 * localtime() is NOT overridden and does not need to be: StrategyBase always
 * feeds it the value it just got from time(), so it derives the right tm from
 * our simulated epoch on its own.
 *
 * ── Resolution ────────────────────────────────────────────────────────────────
 * Held in MILLISECONDS, because a tick is 100ms — whole-second resolution would
 * quantise ten ticks onto the same instant. time() still returns whole seconds
 * (that is its contract, and all StrategyBase does with the value is compare it
 * against hh:mm gates and the expiry), while nowMs()/hhmmssms() expose the
 * sub-second part for logging and advanceMs() moves the clock a fraction of a
 * second at a time.
 *
 * ── Usage ─────────────────────────────────────────────────────────────────────
 *     MockClock::setTimeOfDay(9, 20);   // today, 09:20 local — entry armed
 *     MockClock::advanceMs(100);        // one 100ms tick
 *     MockClock::useRealClock();        // back to normal
 *
 * Include in exactly ONE translation unit per binary (TestHarness.h does that for
 * you) — `time()` below is a definition, not an inline.
 */
#include <cstdint>
#include <cstdio>
#include <ctime>

namespace MockClock {

// Simulated epoch in MILLISECONDS. 0 = pass through to the real clock.
inline int64_t& _ms() { static int64_t v = 0; return v; }

inline int64_t realNowMs() {
    struct timespec ts;
    clock_gettime(CLOCK_REALTIME, &ts);   // not time(), or we would recurse
    return (int64_t)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

inline bool    isMocked()            { return _ms() != 0; }
inline void    useRealClock()        { _ms() = 0; }
inline int64_t nowMs()               { return isMocked() ? _ms() : realNowMs(); }
inline time_t  now()                 { return (time_t)(nowMs() / 1000); }
inline time_t  realNow()             { return (time_t)(realNowMs() / 1000); }

inline void    setMs(int64_t ms)     { _ms() = ms; }
inline void    set(time_t t)         { _ms() = (int64_t)t * 1000; }
inline void    advanceMs(int64_t ms) { if (isMocked()) _ms() += ms; }
inline void    advance(int secs)     { advanceMs((int64_t)secs * 1000); }

/// Pin the clock to TODAY at hour:min local time.
inline void setTimeOfDay(int hour, int min, int sec = 0) {
    const time_t real = realNow();
    struct tm    lt   = *localtime(&real);
    lt.tm_hour  = hour; lt.tm_min = min; lt.tm_sec = sec;
    lt.tm_isdst = -1;                     // let mktime resolve DST
    set(mktime(&lt));
}

/// Minutes since midnight, simulated.
inline int minutesOfDay() {
    const time_t t  = now();
    struct tm    lt = *localtime(&t);
    return lt.tm_hour * 60 + lt.tm_min;
}

/// Simulated hour of day (0-23) — used to emit one progress line per hour.
inline int hourOfDay() {
    const time_t t  = now();
    struct tm    lt = *localtime(&t);
    return lt.tm_hour;
}

/// "HH:MM" — compact blotter column.
inline const char* hhmm(char* buf, size_t n) {
    const time_t t  = now();
    struct tm    lt = *localtime(&t);
    snprintf(buf, n, "%02d:%02d", lt.tm_hour, lt.tm_min);
    return buf;
}

/// "HH:MM:SS.mmm" — the sub-second part is what matters at a 100ms tick.
inline const char* hhmmssms(char* buf, size_t n) {
    const int64_t ms = nowMs();
    const time_t  t  = (time_t)(ms / 1000);
    struct tm     lt = *localtime(&t);
    snprintf(buf, n, "%02d:%02d:%02d.%03d",
             lt.tm_hour, lt.tm_min, lt.tm_sec, (int)(ms % 1000));
    return buf;
}

} // namespace MockClock

// ── The interposed libc symbol ────────────────────────────────────────────────
// StrategyBase's ::time(nullptr) resolves here instead of libc's.
extern "C" time_t time(time_t* out) {
    const time_t t = MockClock::now();
    if (out) *out = t;
    return t;
}
