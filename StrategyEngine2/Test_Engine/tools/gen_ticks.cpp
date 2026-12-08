/**
 * includes_Test/tools/gen_ticks.cpp
 *
 * Generates market data for EVERY option in the chain, on a fixed TICK GRID,
 * from a SPOT PATH YOU CHOOSE.
 *
 *   data/symbols.csv   symbolId,underlying,expiry,strike,right,tradingSymbol
 *   data/ticks.csv     t,time,sym,bid,ask,ltp,spot
 *
 * Feed them back in:
 *   ./bin/gen_ticks --path trend --spot 24000 --spot-end 24400 --ticks 20000
 *   ./bin/run gs5 --symbolsCsv data/symbols.csv --ticksCsv data/ticks.csv --tickMs 100
 *
 * Columns:
 *   t     tick index. ALL rows sharing a t are ONE market snapshot, applied
 *         together, so a strategy never sees a half-updated chain.
 *   time  simulated wall time of that snapshot, HH:MM:SS.mmm. Informational —
 *         MarketCsv locates columns by NAME, so extra columns are ignored and
 *         column order does not matter.
 *   bid/ask/ltp/spot   RUPEES.
 *
 * Every leg is priced with Black-Scholes off the spot path, so the book satisfies
 * PUT-CALL PARITY exactly (C - P == S - K*exp(-rT)). That is not cosmetic:
 * GS5 recovers spot via StrategyBase::spotFromParity(), so a chain that does
 * not close parity sends them to the wrong strike, or to none at all. Swap in REAL
 * captured quotes any time — keep the column names and symbol ids and everything
 * downstream works unchanged.
 *
 * ═══ SHAPING THE MARKET  (--path) ════════════════════════════════════════════
 *
 *   walk    (default) random walk.                 --noise --drift
 *   trend             straight line --spot -> --spot-end plus --noise wobble.
 *                     This is the one you want for "a particular trend".
 *   vshape            --spot -> --spot-mid -> --spot-end, turning at --turn (0..1).
 *                     Crash-and-recover, or rally-and-fade.
 *   spike             flat, then a step of --spike-size at --spike-at (0..1) that
 *                     STAYS. Negative size = gap down.
 *   revert            mean-reverting (Ornstein-Uhlenbeck) around --spot, pull
 *                     strength --revert-k. Chop that always comes home.
 *   chop              sideways: no drift, just --noise. A "nothing happens" day.
 *   file              EXACT path from --spot-file: one spot per line, or any CSV
 *                     with a `spot` column. Tick count = number of rows. This is
 *                     the escape hatch — replay a real day, or any path you can
 *                     produce from Python/Excel/a capture.
 *
 * Examples:
 *   --path trend  --spot 24000 --spot-end 24500        steady rally
 *   --path trend  --spot 24000 --spot-end 23500        steady selloff
 *   --path vshape --spot 24000 --spot-mid 23600 --spot-end 24100   crash + recovery
 *   --path spike  --spot 24000 --spike-size -300 --spike-at 0.3    gap down at 30%
 *   --path revert --spot 24000 --revert-k 0.02         pinned to 24000
 *   --path chop   --spot 24000 --noise 20              choppy, going nowhere
 *   --path file   --spot-file myday.csv                your own path
 *
 * ═══ VOL ═════════════════════════════════════════════════════════════════════
 *   --vol <v>       IV at the start                    (default 0.15)
 *   --vol-end <v>   if given, IV ramps linearly to it across the run — a vol
 *                   crush or expansion, independent of what spot does.
 *
 * ═══ EVERYTHING ELSE ═════════════════════════════════════════════════════════
 *   --underlying <s>    default NIFTY
 *   --spot <px>         starting spot                      (default 24000)
 *   --strikes <n>       strikes each side of ATM           (default 12)
 *   --step <r>          strike ladder, rupees              (default 50)
 *   --expiry-days <n>   expiry, n days out                 (default 14)
 *   --ticks <n>         number of snapshots                (default 2000)
 *   --interval-ms <ms>  simulated gap between ticks        (default 100)
 *   --start-hour/-min   session start for the time column  (default 09:15)
 *   --rate <r>          risk-free rate                     (default 0.065)
 *   --spread <r>        HALF-spread in RUPEES, ABSOLUTE, MEAN (default 0.05)
 *   --spread-sigma <r>  per-leg-per-tick stddev around --spread (default 0.02)
 *                       drawn from N(--spread, --spread-sigma), refloored so
 *                       it never goes non-positive — see --spread-floor.
 *   --spread-floor <r>  minimum half-spread the draw can produce (default 0.01)
 *   --noise <r>         per-TICK sigma, rupees             (default 10)
 *   --drift <r>         per-TICK drift, rupees (walk only) (default 0)
 *   --decay <f>         fraction of T consumed over the run(default 0.02)
 *   --seed <s>          RNG seed                           (default 42)
 *   --outdir <path>     where the CSVs go                  (default data)
 *
 * NOISE IS PER TICK, so it must scale with the tick size, or the walk explodes:
 * a ~240-point day across N ticks is 240/sqrt(N) per tick.
 *   100ms grid (219k ticks/day) -> ~0.5     10ms grid (2.19M ticks/day) -> ~0.16
 * The default of 10 is deliberately lively for SHORT runs; turn it down for long
 * ones. gen_ticks prints the spot range it produced — check it looks sane.
 * 
 *  *   kurt
 *        high-kurtosis Brownian motion.
 *
 *        Spot follows:
 *
 *        dS/S = IV * sqrt(dt) * StudentT(nu)
 *
 *        Parameters:
 *
 *        --kurt-nu       degrees of freedom (default 5)
 *                       lower = fatter tails
 *
 *        --kurt-noise    extra rupee noise
 *
 *        Example:
 *
 *        ./bin/gen_ticks \
 *          --path kurt \
 *          --spot 24000 \
 *          --vol 0.15 \
 *          --kurt-nu 5
 *
 * SIZE: rows = ticks x symbols. A full 100ms session (219k ticks) over a 25-strike
 * chain is ~11M rows (~500 MB). Generate the slice you need — or skip the CSV
 * entirely and let ./bin/run generate quotes internally (that is what `make
 * fullday` does).
 */
#include "../harness/TestHarness.h"

#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iomanip>
#include <random>
#include <sstream>
#include <random>
#include <string>
#include <sys/stat.h>
#include <sys/types.h>
#include <vector>

static double argD(int c, char** v, const char* k, double def) {
    for (int i = 1; i + 1 < c; ++i) if (!strcmp(v[i], k)) return atof(v[i + 1]);
    return def;
}
static const char* argS(int c, char** v, const char* k, const char* def) {
    for (int i = 1; i + 1 < c; ++i) if (!strcmp(v[i], k)) return v[i + 1];
    return def;
}
static bool hasArg(int c, char** v, const char* k) {
    for (int i = 1; i < c; ++i) if (!strcmp(v[i], k)) return true;
    return false;
}

// ─────────────────────────────────────────────────────────────────────────────
//  --path file : read an exact spot series
//  Accepts a bare list of numbers (one per line) or any CSV with a `spot` column.
// ─────────────────────────────────────────────────────────────────────────────
static std::vector<double> loadSpotFile(const std::string& path) {
    std::vector<double> out;
    std::ifstream f(path);
    if (!f) { fprintf(stderr, "[gen_ticks] cannot open --spot-file %s\n", path.c_str()); return out; }

    std::string line;
    int  spotCol = -1;
    bool first   = true;
    while (std::getline(f, line)) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        if (line.empty() || line[0] == '#') continue;

        std::vector<std::string> cells;
        { std::stringstream ss(line); std::string c;
          while (std::getline(ss, c, ',')) cells.push_back(c); }
        if (cells.empty()) continue;

        if (first) {
            first = false;
            for (size_t i = 0; i < cells.size(); ++i)
                if (cells[i] == "spot") spotCol = (int)i;
            if (spotCol >= 0) continue;              // that row was a header
            spotCol = (int)cells.size() - 1;         // no header: use the last column
        }
        if (spotCol < (int)cells.size()) {
            try { out.push_back(std::stod(cells[spotCol])); } catch (...) {}
        }
    }
    fprintf(stderr, "[gen_ticks] loaded %zu spot points from %s\n", out.size(), path.c_str());
    return out;
}

int main(int argc, char** argv) {
    const std::string ul       = argS(argc, argv, "--underlying", "NIFTY");
    const std::string mode     = argS(argc, argv, "--path", "walk");
    const std::string spotFile = argS(argc, argv, "--spot-file", "");
    double         spot0      = argD(argc, argv, "--spot",         24000);
    const int      nStrikes   = (int)argD(argc, argv, "--strikes",    20);
    const double   step       = argD(argc, argv, "--step",            50);
    const int      expDays    = (int)argD(argc, argv, "--expiry-days",4);
    int            nTicks     = (int)argD(argc, argv, "--ticks",    2000);
    const int      intervalMs = (int)argD(argc, argv, "--interval-ms", 100);
    const int      startH     = (int)argD(argc, argv, "--start-hour",  9);
    const int      startM     = (int)argD(argc, argv, "--start-min",  15);
    const double   vol0       = argD(argc, argv, "--vol",           0.15);
    const double   volEnd     = hasArg(argc, argv, "--vol-end")
                              ? argD(argc, argv, "--vol-end", vol0) : vol0;
    const double   rate       = argD(argc, argv, "--rate",         0.0);
    const double   halfSpread = argD(argc, argv, "--spread",        0.05);
    const double   spreadSigma= argD(argc, argv, "--spread-sigma",  0.02);
    const double   spreadFloor= argD(argc, argv, "--spread-floor",  0.01);
    const double   noise      = argD(argc, argv, "--noise",           10);
    const double   drift      = argD(argc, argv, "--drift",          0.0);
    const double   decay      = argD(argc, argv, "--decay",         0.02);
    // --path kurt knobs (see the KURT block in the path loop below)
    const double   kurtNu     = argD(argc, argv, "--kurt-nu",        5.0);
    const double kurtNoise  = argD(argc, argv, "--kurt-noise",     0.0);
    const double   ivNoise    = argD(argc, argv, "--iv-noise",       0.0);
    const double   yearSecs   = argD(argc, argv, "--year-seconds",
                                     365.0 * 24.0 * 3600.0);
    const unsigned seed       = (unsigned)argD(argc, argv, "--seed",  42);
    const std::string outdir  = argS(argc, argv, "--outdir", "data");

    // Path-shape knobs
    const double spotEnd   = argD(argc, argv, "--spot-end",  spot0);
    const double spotMid   = argD(argc, argv, "--spot-mid",  spot0);
    const double turn      = argD(argc, argv, "--turn",         0.5);
    const double spikeAt   = argD(argc, argv, "--spike-at",     0.5);
    const double spikeSize = argD(argc, argv, "--spike-size", 200.0);
    const double revertK   = argD(argc, argv, "--revert-k",    0.01);

    // ── Build the whole spot path up front ────────────────────────────────────
    // Doing this before any pricing keeps "what kind of day is this" in ONE place,
    // and lets us report (and sanity-check) the range it actually covers.
    std::mt19937 rng(seed);
    std::normal_distribution<double> g(0.0, 1.0);
    std::student_t_distribution<double> td(kurtNu);
    std::vector<double> spots;

    if (mode == "file") {
        if (spotFile.empty()) { fprintf(stderr, "--path file needs --spot-file <path>\n"); return 1; }
        spots = loadSpotFile(spotFile);
        if (spots.empty()) return 1;
        nTicks = (int)spots.size();      // the file defines the length
        spot0  = spots.front();
    } else {
        spots.resize(nTicks);
        double s = spot0;
        for (int t = 0; t < nTicks; ++t) {
            const double f = (nTicks > 1) ? (double)t / (double)(nTicks - 1) : 0.0;  // 0..1
            const double w = noise * g(rng);                                          // this tick's shock

            if (mode == "trend") {

                s = spot0 + (spotEnd - spot0) * f + w;


            } else if (mode == "kurt") {

                /*
                    High kurtosis Brownian motion.

                    dS/S = sigma * sqrt(dt) * Z

                    Z = normalized Student-t random variable.

                    nu controls kurtosis:
                        nu -> infinity : Gaussian
                        nu = 5         : fat tails
                        nu = 3         : extreme tails
                */

                double dt =
                    (double)intervalMs / 1000.0 / yearSecs;


                // Student-t shock
                double z = td(rng);


                // normalize variance to 1
                if (kurtNu > 2.0)
                    z *= std::sqrt((kurtNu - 2.0) / kurtNu);


                // volatility diffusion
                double ret =
                    vol0 * std::sqrt(dt) * z;


                // additional user noise
                ret +=
                    (kurtNoise / std::max(s, 1.0)) * g(rng);


                // log-normal price update
                s *= std::exp(ret);


            } else if (mode == "vshape") {
                double base;
                if (f <= turn) base = spot0   + (spotMid - spot0)  * (turn > 0 ? f / turn : 0.0);
                else           base = spotMid + (spotEnd - spotMid) *
                                      ((1.0 - turn) > 0 ? (f - turn) / (1.0 - turn) : 0.0);
                s = base + w;

            } else if (mode == "spike") {
                s = spot0 + (f >= spikeAt ? spikeSize : 0.0) + w;      // step that stays

            } else if (mode == "revert") {
                s += revertK * (spot0 - s) + w;                        // Ornstein-Uhlenbeck

            } else if (mode == "chop") {
                s += w;                                                // no drift at all

            } else {                                                   // "walk"
                s += drift + w;
            }
            spots[t] = s;
        }
    }

    ::mkdir(outdir.c_str(), 0755);   // EEXIST is fine

    // The chain is centred on the STARTING spot, so a strong trend can walk right
    // off the end of it. Warn rather than silently produce a chain the strategy
    // cannot trade in.
    TestHarness h;
    const std::string expiry  = TestHarness::expiryInDays(expDays);
    const double      centre  = std::round(spot0 / step) * step;
    h.symbols.buildChain(ul, expiry, centre, nStrikes, step);

    double lo = spots.front(), hi = spots.front();
    for (double s : spots) { lo = std::min(lo, s); hi = std::max(hi, s); }
    const double kLo = centre - nStrikes * step, kHi = centre + nStrikes * step;
    if (lo < kLo || hi > kHi)
        fprintf(stderr, "[gen_ticks] WARNING: spot ranges %.0f..%.0f but the chain only covers "
                        "%.0f..%.0f — widen --strikes, or the strategy runs off the chain\n",
                lo, hi, kLo, kHi);

    // ── symbols.csv ───────────────────────────────────────────────────────────
    const std::string symPath = outdir + "/symbols.csv";
    std::ofstream sf(symPath);
    if (!sf) { fprintf(stderr, "cannot write %s\n", symPath.c_str()); return 1; }
    sf << "symbolId,underlying,expiry,strike,right,tradingSymbol\n";
    for (auto id : h.symbols.allIds()) {
        const auto* c = h.symbols.byId(id);
        sf << c->symbolId << ',' << c->underlying << ',' << c->expiry << ','
           << (long long)c->strike << ',' << c->right << ',' << c->tradingSymbol << '\n';
    }
    sf.close();

    // ── ticks.csv ─────────────────────────────────────────────────────────────
    const std::string tickPath = outdir + "/ticks.csv";
    std::ofstream tf(tickPath);
    if (!tf) { fprintf(stderr, "cannot write %s\n", tickPath.c_str()); return 1; }
    tf << "t,time,sym,bid,ask,ltp,spot\n";
    tf << std::fixed << std::setprecision(2);

    const double T0 = h.chainT();               // same convention as dteYearsOf()
    MockClock::setTimeOfDay(startH, startM);    // drives the `time` column only

    long rows = 0;
    char clk[16];

    for (int t = 0; t < nTicks; ++t) {
        if (t > 0) MockClock::advanceMs(intervalMs);
        MockClock::hhmmssms(clk, sizeof(clk));

        const double f    = (nTicks > 1) ? (double)t / (double)(nTicks - 1) : 0.0;
        const double spot = spots[t];
        const double T    = std::max(T0 * (1.0 - decay * f), 1e-6);   // theta bleeds
        const double iv   = vol0 + (volEnd - vol0) * f;               // vol regime ramp

        for (auto id : h.symbols.allIds()) {
            const auto* c = h.symbols.byId(id);

            double mid;
            if (c->right == "FUT") {
                mid = spot;                       // spotFromFutures() reads ltp
            } else {
                mid = TestHarness::bsPrice(spot, c->strike, T, rate, iv, c->right == "CE");
                if (mid < 0.05) mid = 0.05;       // exchange tick floor
            }
            // ABSOLUTE half-spread, drawn per-leg-per-tick from N(halfSpread,
            // spreadSigma) instead of a fixed constant — real spreads widen
            // and narrow tick to tick. Refloored at spreadFloor so a
            // low/negative draw can never invert bid>=ask. Still ABSOLUTE,
            // not a % of mid: GS5's decision block picks each leg's ASK/BID
            // role from the CE/PE spread RATIO and rests both legs only when
            // it lands in [0.8, 1.2] — a proportional spread would make that
            // ratio track the CE/PE price ratio, so an ordinary ATM straddle
            // drifts out of the band and only one leg ever rests.
            const double spreadNow = std::max(spreadFloor, halfSpread + spreadSigma * g(rng));
            const double bid = std::max(0.05, mid - spreadNow);
            const double ask = mid + spreadNow;

            tf << t << ',' << clk << ',' << c->symbolId << ','
               << bid << ',' << ask << ',' << mid << ',' << spot << '\n';
            ++rows;
        }
    }
    tf.close();
    MockClock::useRealClock();

    const double spanSec = (double)(nTicks - 1) * intervalMs / 1000.0;
    printf("wrote %s   (%zu contracts: %d strikes x CE/PE + 1 future)\n",
           symPath.c_str(), h.symbols.size(), 2 * nStrikes + 1);
    printf("wrote %s   (%ld rows = %d ticks x %zu symbols)\n",
           tickPath.c_str(), rows, nTicks, h.symbols.size());
    printf("\n  path      : %-7s  spot %.2f -> %.2f   (range %.0f .. %.0f)\n",
           mode.c_str(), spots.front(), spots.back(), lo, hi);
    printf("  chain     : %.0f .. %.0f   (%d strikes each side of %.0f, step %.0f)\n",
           kLo, kHi, nStrikes, centre, step);
    printf("  tick grid : %d ms  -> %.1f s of session (%02d:%02d -> %s)\n",
           intervalMs, spanSec, startH, startM, clk);
    printf("  vol       : %.3f -> %.3f     T: %.4f -> %.4f yr   expiry %s\n",
           vol0, volEnd, T0, T0 * (1.0 - decay), expiry.c_str());
    printf("\nreplay it:\n"
           "  ./bin/run gs5 --symbolsCsv %s --ticksCsv %s --tickMs %d\n",
           symPath.c_str(), tickPath.c_str(), intervalMs);
    return 0;
}