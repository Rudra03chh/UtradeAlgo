#pragma once
/**
 * includes/TradingCalendar.h
 *
 * Loads a holiday list CSV (NSE-style) and answers "how many trading
 * days between two dates" queries — excludes weekends AND the holidays
 * in the file.
 *
 * Expected CSV format (only the `date` column is used — column 2,
 * 0-indexed column 1 — everything else is ignored):
 *
 *   announced_on,date,day,description
 *   2025-12-12,2026-01-26,Monday,Republic Day
 *   2025-12-12,2026-03-03,Tuesday,Holi
 *   ...
 *
 * Tolerant of:
 *   - quoted description fields containing commas
 *   - malformed/unclosed-quote rows in the description column (these are
 *     skipped gracefully — only `date` needs to parse cleanly)
 *   - blank lines
 *
 * Usage:
 *   TradingCalendar cal;
 *   cal.load("/path/to/calendar.csv");
 *   int days = cal.tradingDaysBetween(todayDate, expiryDate);  // exclusive of today, inclusive of expiry
 */

#include <string>
#include <set>
#include <fstream>
#include <sstream>
#include <ctime>
#include <cstdio>
#include <cstring>

class TradingCalendar {
public:
    // Call once, typically in onSetup. Returns false if the file can't
    // be opened. Parse errors on individual rows are skipped, not fatal.
    bool load(const std::string& path) {
        std::ifstream f(path);
        if (!f.is_open()) {
            fprintf(stderr, "[TradingCalendar] cannot open: %s\n", path.c_str());
            return false;
        }

        std::string line;
        bool headerSkipped = false;
        int  lineNo = 0;
        int  loadedCount = 0;

        while (std::getline(f, line)) {
            ++lineNo;
            if (line.empty()) continue;

            if (!headerSkipped) {
                headerSkipped = true;
                continue;   // skip "announced_on,date,day,description" header
            }

            // We only need the 2nd comma-separated field (date). Take the
            // raw substring between the 1st and 2nd commas — do NOT try
            // to fully parse the rest of the row (description may contain
            // unbalanced quotes / embedded commas / literal newlines that
            // make a strict CSV parse fail; we don't care about those
            // fields here).
            size_t c1 = line.find(',');
            if (c1 == std::string::npos) continue;
            size_t c2 = line.find(',', c1 + 1);
            if (c2 == std::string::npos) continue;

            std::string dateStr = line.substr(c1 + 1, c2 - c1 - 1);
            dateStr = _trim(dateStr);

            int y, m, d;
            if (!_parseISODate(dateStr, y, m, d)) {
                fprintf(stderr, "[TradingCalendar] bad date on line %d: [%s]\n",
                        lineNo, dateStr.c_str());
                continue;
            }

            _holidays.insert(_dateKey(y, m, d));
            ++loadedCount;
        }

        _loaded = loadedCount > 0;
        fprintf(stderr, "[TradingCalendar] loaded %d holidays from %s\n",
                loadedCount, path.c_str());
        return _loaded;
    }

    bool loaded() const { return _loaded; }
    size_t holidayCount() const { return _holidays.size(); }

    bool isHoliday(int y, int m, int d) const {
        return _holidays.count(_dateKey(y, m, d)) > 0;
    }
    bool isHoliday(time_t ts) const {
        struct tm t = *localtime(&ts);
        return isHoliday(t.tm_year + 1900, t.tm_mon + 1, t.tm_mday);
    }

    // Counts trading days strictly AFTER `fromTs` (exclusive) up to and
    // INCLUDING the day of `toTs`, skipping weekends and holidays.
    // If fromTs's own day is itself a trading day, the caller is expected
    // to add back the fractional remainder of that day separately (this
    // mirrors how dteYearsOf() used to add back fracElapsedToday) —
    // this function only counts whole days.
    int tradingDaysBetween(time_t fromTs, time_t toTs) const {
        struct tm fromDay = *localtime(&fromTs);
        fromDay.tm_hour = 0; fromDay.tm_min = 0; fromDay.tm_sec = 0;
        time_t fromMidnight = mktime(&fromDay);

        struct tm toDay = *localtime(&toTs);
        toDay.tm_hour = 0; toDay.tm_min = 0; toDay.tm_sec = 0;
        time_t toMidnight = mktime(&toDay);

        if (toMidnight <= fromMidnight) return 0;

        int count = 0;
        struct tm cur = fromDay;
        time_t curTs = fromMidnight;

        // Walk day-by-day from the day AFTER fromTs, through and
        // including toTs's day.
        cur.tm_mday += 1;
        curTs = mktime(&cur);

        while (curTs <= toMidnight) {
            int wday = cur.tm_wday;   // 0=Sun, 6=Sat
            bool isWeekend = (wday == 0 || wday == 6);
            bool isHol = isHoliday(cur.tm_year + 1900, cur.tm_mon + 1, cur.tm_mday);
            if (!isWeekend && !isHol) ++count;

            cur.tm_mday += 1;
            curTs = mktime(&cur);
        }
        return count;
    }

    // Mirror of tradingDaysBetween(): same day range (day after `fromTs`
    // through and including `toTs`'s day), but counts weekends+holidays
    // instead of trading days.
    int nonTradingDaysBetween(time_t fromTs, time_t toTs) const {
        struct tm fromDay = *localtime(&fromTs);
        fromDay.tm_hour = 0; fromDay.tm_min = 0; fromDay.tm_sec = 0;
        time_t fromMidnight = mktime(&fromDay);

        struct tm toDay = *localtime(&toTs);
        toDay.tm_hour = 0; toDay.tm_min = 0; toDay.tm_sec = 0;
        time_t toMidnight = mktime(&toDay);

        if (toMidnight <= fromMidnight) return 0;

        int count = 0;
        struct tm cur = fromDay;
        cur.tm_mday += 1;
        time_t curTs = mktime(&cur);

        while (curTs <= toMidnight) {
            int wday = cur.tm_wday;   // 0=Sun, 6=Sat
            bool isWeekend = (wday == 0 || wday == 6);
            bool isHol = isHoliday(cur.tm_year + 1900, cur.tm_mon + 1, cur.tm_mday);
            if (isWeekend || isHol) ++count;

            cur.tm_mday += 1;
            curTs = mktime(&cur);
        }
        return count;
    }

    // Convenience: is the given day (y,m,d) itself a trading day
    // (not weekend, not holiday)?
    bool isTradingDay(int y, int m, int d) const {
        struct tm t = {};
        t.tm_year = y - 1900; t.tm_mon = m - 1; t.tm_mday = d;
        t.tm_hour = 12;   // noon, avoid DST edge issues
        time_t ts = mktime(&t);
        struct tm norm = *localtime(&ts);
        int wday = norm.tm_wday;
        if (wday == 0 || wday == 6) return false;
        return !isHoliday(y, m, d);
    }

private:
    std::set<long> _holidays;   // encoded as y*10000+m*100+d
    bool _loaded = false;

    static long _dateKey(int y, int m, int d) {
        return (long)y * 10000 + (long)m * 100 + d;
    }

    static std::string _trim(const std::string& s) {
        size_t a = s.find_first_not_of(" \t\r\n\"");
        size_t b = s.find_last_not_of(" \t\r\n\"");
        return (a == std::string::npos) ? "" : s.substr(a, b - a + 1);
    }

    // Parses "YYYY-MM-DD" strictly. Returns false on any deviation
    // (wrong length, non-numeric, wrong separators) rather than
    // guessing — malformed rows are skipped, not corrected.
    static bool _parseISODate(const std::string& s, int& y, int& m, int& d) {
        if (s.size() != 10) return false;
        if (s[4] != '-' || s[7] != '-') return false;
        for (int i = 0; i < 10; ++i) {
            if (i == 4 || i == 7) continue;
            if (!isdigit((unsigned char)s[i])) return false;
        }
        y = std::atoi(s.substr(0, 4).c_str());
        m = std::atoi(s.substr(5, 2).c_str());
        d = std::atoi(s.substr(8, 2).c_str());
        if (m < 1 || m > 12 || d < 1 || d > 31) return false;
        return true;
    }
};