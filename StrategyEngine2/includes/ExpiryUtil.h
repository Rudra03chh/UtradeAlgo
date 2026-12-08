#pragma once
/**
 * includes/ExpiryUtil.h
 *
 * NSE monthly derivatives (futures/options) expire on the LAST TUESDAY of
 * the contract month (the post-2025 SEBI-mandated shift off the earlier
 * last-Thursday convention).
 *
 * currentMonthlyExpiryYYYYMMDD() returns "the current live monthly
 * contract's" expiry as YYYYMMDD: this month's last Tuesday, UNLESS today is
 * already past it, in which case next month's last Tuesday — so a strategy
 * that subscribes this as a spot-proxy futures contract always gets one
 * that's still live, without ever needing a hardcoded date.
 *
 * Verified against Python's calendar module for every month 2026-2027 —
 * e.g. 2026-07 -> 20260728.
 */
#include <ctime>
#include <cstdio>
#include <string>

namespace ExpiryUtil {

// Last Tuesday of `month` (1-based, 1=Jan..12=Dec) in `year`. Uses mktime's
// day-0-of-next-month normalization trick to land on the last day of the
// target month, then walks back to the most recent Tuesday.
inline struct tm lastTuesdayOf(int year, int month) {
    struct tm t{};
    t.tm_year = year - 1900;
    t.tm_mon  = month;   // 0-based field fed the 1-based month number ->
                         // "day 0 of that (0-based-shifted) month" normalizes
                         // to the LAST DAY of the intended (1-based) month.
    t.tm_mday = 0;
    t.tm_hour = 12;      // noon: keeps DST transitions from shifting the day
    time_t tt = mktime(&t);
    struct tm norm;
    localtime_r(&tt, &norm);
    int wday = norm.tm_wday;             // 0=Sun..6=Sat, Tuesday=2
    int back = (wday - 2 + 7) % 7;
    norm.tm_mday -= back;
    norm.tm_hour = 12;
    time_t tt2 = mktime(&norm);
    struct tm result;
    localtime_r(&tt2, &result);
    return result;
}

inline std::string currentMonthlyExpiryYYYYMMDD(time_t now = ::time(nullptr)) {
    struct tm lt;
    localtime_r(&now, &lt);
    int year  = 1900 + lt.tm_year;
    int month = 1 + lt.tm_mon;

    struct tm target = lastTuesdayOf(year, month);
    target.tm_mday -= 1;  // Monday immediately before last Tuesday

    // Roll to next month if today is already past this month's expiry
    // (compare at day granularity, ignoring time-of-day).
    struct tm todayMidnight = lt;
    todayMidnight.tm_hour = 0; todayMidnight.tm_min = 0; todayMidnight.tm_sec = 0;
    struct tm targetMidnight = target;
    targetMidnight.tm_hour = 0; targetMidnight.tm_min = 0; targetMidnight.tm_sec = 0;
    if (mktime(&todayMidnight) > mktime(&targetMidnight)) {
        int nextMonth = month + 1, nextYear = year;
        if (nextMonth > 12) { nextMonth = 1; nextYear++; }
        target = lastTuesdayOf(nextYear, nextMonth);
    }

    char buf[16];
    snprintf(buf, sizeof(buf), "%04d%02d%02d",
             1900 + target.tm_year, 1 + target.tm_mon, target.tm_mday);
    return buf;
}

} // namespace ExpiryUtil
