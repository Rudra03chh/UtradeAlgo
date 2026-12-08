/**
 * includes_Test/tools/run.cpp
 *
 * ONE runner for every strategy. Drives the REAL signal/hedge/decision/exit
 * blocks through the REAL StrategyBase against a simulated exchange. Nothing in
 * includes/ or the strategy blocks is modified.
 *
 *     ./bin/run gs5                       # config comes from configs/gs5.cfg
 *     ./bin/run skew
 *     ./bin/run gs5 --qty 650 --ticks 400 # any config key can be overridden
 *     ./bin/run --list
 *
 * Each run creates its own output directory and writes:
 *
 *     out/<key>_<YYYYMMDD-HHMMSS>/
 *         trades.csv      one row per FILL   (what got done)
 *         positions.csv   one row per SYMBOL (where you ended up)
 *         debug.log       the strategy's own log, timestamped to the microsecond
 *         config.txt      the exact resolved settings this run used
 *
 * Strategies are registered in harness/Registry.h; params live in configs/.
 * Adding a strategy needs no change to this file.
 */
#include "../harness/TestHarness.h"
#include "../harness/Registry.h"
#include "../harness/Config.h"
#include "../harness/LogStamp.h"

#include <cmath>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <iomanip>
#include <map>
#include <memory>
#include <random>
#include <string>
#include <sys/stat.h>
#include <sys/types.h>

// ─────────────────────────────────────────────────────────────────────────────
//  Blotter — drains MockExchange's append-only order log into trades/positions
// ─────────────────────────────────────────────────────────────────────────────
class Blotter {
public:
    Blotter(const SymbolMap& syms, const std::string& outDir) : _syms(syms) {
        _trades.open(outDir + "/trades.csv");
        _trades << "tick,simTime,spot,tradingSymbol,symbolId,side,qty,price,"
                   "outcome,tag,orderType,validity,netQtyAfter\n";
        _trades << std::fixed << std::setprecision(2);
        _outDir = outDir;
    }

    void drain(const TestHarness& h, int tick, double spot) {
        const auto& log = h.orders();
        for (size_t i = _seen; i < log.size(); ++i) {
            const auto& o = log[i];

            if (o.outcome == "REJECTED") {
                char clk[8];
                printf("  %s t=%-4d %-22s  *** REJECTED ***\n",
                       MockClock::hhmm(clk, sizeof(clk)), tick, name(o.sym).c_str());
                ++_rejects;
                continue;
            }
            if (o.outcome != "FILLED" && o.outcome != "PARTIAL") continue;

            const double px  = o.fillPx / 100.0;
            const double qty = (double)o.filledQty;

            Leg& L = _legs[o.sym];
            if (o.isBuy) { L.buyQty  += o.filledQty; L.buyVal  += px * qty; L.net += o.filledQty; }
            else         { L.sellQty += o.filledQty; L.sellVal += px * qty; L.net -= o.filledQty; }
            L.cash += (o.isBuy ? -1.0 : 1.0) * px * qty;

            const char* kind =
                o.type == API2::CONSTANTS::CMD_OrderType_MARKET ? "MKT"
              : (o.validity == API2::CONSTANTS::CMD_OrderValidity_DAY ? "DAY" : "IOC");

            const std::string tag = o.tag.empty() ? "-" : o.tag;

            char clk[8];
            MockClock::hhmm(clk, sizeof(clk));
            printf("  %s t=%-5d %-22s %-4s %6lld @ %9.2f  %-8s %-4s %-18s net=%lld\n",
                   clk, tick, name(o.sym).c_str(), o.isBuy ? "BUY" : "SELL",
                   (long long)o.filledQty, px, o.outcome.c_str(), kind,
                   tag.c_str(), (long long)L.net);

            _trades << tick << ',' << clk << ',' << spot << ','
                    << name(o.sym) << ',' << o.sym << ','
                    << (o.isBuy ? "BUY" : "SELL") << ',' << o.filledQty << ','
                    << px << ',' << o.outcome << ',' << tag << ','
                    << (o.type == API2::CONSTANTS::CMD_OrderType_MARKET ? "MARKET" : "LIMIT") << ','
                    << (o.validity == API2::CONSTANTS::CMD_OrderValidity_DAY ? "DAY" : "IOC") << ','
                    << L.net << '\n';
            ++_fills;
            _byTag[tag].qty  += o.filledQty;
            _byTag[tag].cash += (o.isBuy ? -1.0 : 1.0) * px * qty;
            _byTag[tag].n    += 1;
        }
        _seen = log.size();
    }

    // ── Running state, for the hourly progress line ───────────────────────────
    size_t fills()   const { return _fills; }
    size_t rejects() const { return _rejects; }

    // Cash exchanged + mark-to-market of whatever is still open.
    double pnl(TestHarness& h) const {
        double total = 0;
        for (const auto& [sym, L] : _legs)
            total += L.cash + (double)L.net * h.sb->mid(sym);
        return total;
    }
    // Compact "CE:-1300 PE:-1300" of the legs still open.
    std::string openLegs() const {
        std::string s;
        for (const auto& [sym, L] : _legs) {
            if (L.net == 0) continue;
            if (!s.empty()) s += " ";
            s += name(sym) + ":" + std::to_string((long long)L.net);
        }
        return s.empty() ? std::string("flat") : s;
    }

    void finish(TestHarness& h, double spot) {
        if (_trades.is_open()) _trades.close();

        std::ofstream pf(_outDir + "/positions.csv");
        pf << "tradingSymbol,symbolId,netQty,buyQty,avgBuyPx,sellQty,avgSellPx,"
              "cashFlow,markPx,pnl\n";
        pf << std::fixed << std::setprecision(2);

        printf("\n=== POSITIONS ===\n");
        printf("  %-22s %8s %8s %10s %8s %10s %12s %12s\n",
               "symbol", "net", "buyQty", "avgBuy", "sellQty", "avgSell", "mark", "pnl");

        double total = 0;
        for (auto& [sym, L] : _legs) {
            const double avgBuy  = L.buyQty  ? L.buyVal  / (double)L.buyQty  : 0.0;
            const double avgSell = L.sellQty ? L.sellVal / (double)L.sellQty : 0.0;
            const double mark    = h.sb->mid(sym);
            // Total PnL = cash actually exchanged + mark-to-market of whatever is
            // still open. Covers realized and unrealized in one number; when the
            // leg is flat (net==0) the mark term vanishes and this is pure realized.
            const double pnl     = L.cash + (double)L.net * mark;
            total += pnl;

            printf("  %-22s %8lld %8lld %10.2f %8lld %10.2f %12.2f %12.2f\n",
                   name(sym).c_str(), (long long)L.net,
                   (long long)L.buyQty, avgBuy, (long long)L.sellQty, avgSell, mark, pnl);

            pf << name(sym) << ',' << sym << ',' << L.net << ','
               << L.buyQty << ',' << avgBuy << ',' << L.sellQty << ',' << avgSell << ','
               << L.cash << ',' << mark << ',' << pnl << '\n';
        }
        // Transaction costs — the SAME formula every GammaShorting exit block
        // (exit/GammaShorting_v1..v5.h's onFill/_totalPnl) applies to its own
        // realized/unrealized total, computed portfolio-wide (not per-leg,
        // since STT/GST/stamp duty are turnover-based, not symbol-based).
        // Without this, `total` above is GROSS cash+mark — it matches what
        // the strategy would show BEFORE costs, not the `total` column the
        // strategy itself logs to trades.csv, which is net of these charges.
        double buyValueTotal = 0, sellValueTotal = 0;
        for (auto& [sym, L] : _legs) { buyValueTotal += L.buyVal; sellValueTotal += L.sellVal; }
        double txnBuy  = 0.0003503 * buyValueTotal;
        double txnSell = 0.0003503 * sellValueTotal;
        double sebi    = 0.000001  * sellValueTotal;
        double cost    = 0.0015    * sellValueTotal + txnBuy + txnSell + sebi
                       + 0.18 * (txnBuy + txnSell + sebi) + 0.00003 * buyValueTotal;
        double netTotal = total - cost;

        pf << ",,,,,,,TOTAL(gross)," << total << '\n';
        pf << ",,,,,,,cost," << cost << '\n';
        pf << ",,,,,,,TOTAL(net)," << netTotal << '\n';
        pf.close();

        printf("  %-22s %8s %8s %10s %8s %10s %12s %12.2f\n",
               "TOTAL (gross)", "", "", "", "", "", "", total);
        printf("  %-22s %8s %8s %10s %8s %10s %12s %12.2f\n",
               "  - cost (STT/txn/GST/stamp)", "", "", "", "", "", "", cost);
        printf("  %-22s %8s %8s %10s %8s %10s %12s %12.2f\n",
               "TOTAL (net, matches strategy's own log)", "", "", "", "", "", "", netTotal);

        // What the strategy actually DID, grouped by the tag each order carried:
        // entry_ce / entry_pe, hedge_short_ce, leg_sync_market, squareoff, ...
        printf("\n=== BY TAG ===\n");
        printf("  %-22s %6s %8s %14s\n", "tag", "fills", "qty", "cashFlow");
        std::ofstream tf(_outDir + "/tags.csv");
        tf << "tag,fills,qty,cashFlow\n" << std::fixed << std::setprecision(2);
        for (const auto& [tag, t] : _byTag) {
            printf("  %-22s %6zu %8lld %14.2f\n",
                   tag.c_str(), t.n, (long long)t.qty, t.cash);
            tf << tag << ',' << t.n << ',' << t.qty << ',' << t.cash << '\n';
        }
        tf.close();

        printf("\n  fills=%zu  rejects=%zu  orders=%zu  stillResting=%zu  finalSpot=%.2f\n",
               _fills, _rejects, h.orders().size(), h.restingOrders(), spot);
    }

private:
    struct Leg {
        SIGNED_LONG net = 0, buyQty = 0, sellQty = 0;
        double      buyVal = 0, sellVal = 0, cash = 0;
    };
    struct TagStat {
        size_t      n   = 0;
        SIGNED_LONG qty = 0;
        double      cash = 0;
    };

    std::string name(SIGNED_LONG sym) const {
        const auto* c = _syms.byId(sym);
        return c ? c->tradingSymbol : ("sym" + std::to_string((long long)sym));
    }

    const SymbolMap&                _syms;
    std::map<SIGNED_LONG, Leg>      _legs;
    std::map<std::string, TagStat>  _byTag;
    std::ofstream                   _trades;
    std::string                     _outDir;
    size_t _seen = 0, _fills = 0, _rejects = 0;
};

// ─────────────────────────────────────────────────────────────────────────────
// Milliseconds, not seconds: two runs launched back to back (e.g. `make run`
// immediately followed by `make fullday` in the same shell) easily land in the
// same wall-clock SECOND. At second resolution that collision was silent and
// serious — LogStamp opens debug.log with "w" (truncate), and the CSVs are
// std::ofstream (also truncate-on-open), so the second run wiped out the
// first run's entire output with no warning.
static std::string timestampDir() {
    const int64_t ms = MockClock::realNowMs();   // real clock: names the run, not the sim
    const time_t  t  = (time_t)(ms / 1000);
    struct tm lt;
    localtime_r(&t, &lt);
    char buf[40];
    snprintf(buf, sizeof(buf), "%04d%02d%02d-%02d%02d%02d.%03d",
             1900 + lt.tm_year, 1 + lt.tm_mon, lt.tm_mday,
             lt.tm_hour, lt.tm_min, lt.tm_sec, (int)(ms % 1000));
    return buf;
}
static bool exists(const std::string& p) {
    struct stat st;
    return ::stat(p.c_str(), &st) == 0;
}
// Belt-and-suspenders on top of the millisecond timestamp above: if the
// directory somehow already exists (clock skew, a filesystem with coarser
// mtime granularity, whatever), suffix with -2, -3, ... rather than silently
// reusing — writing INTO an existing run's directory must never happen again.
static std::string uniqueDir(const std::string& base) {
    if (!exists(base)) return base;
    for (int n = 2; ; ++n) {
        std::string candidate = base + "-" + std::to_string(n);
        if (!exists(candidate)) return candidate;
    }
}
static void mkdirp(const std::string& p) {
    std::string cur;
    for (size_t i = 0; i <= p.size(); ++i) {
        if (i == p.size() || p[i] == '/') {
            if (!cur.empty()) ::mkdir(cur.c_str(), 0755);   // EEXIST is fine
        }
        if (i < p.size()) cur.push_back(p[i]);
    }
}

// ─────────────────────────────────────────────────────────────────────────────
int main(int argc, char** argv) {
    if (argc < 2 || !strcmp(argv[1], "--list") || !strcmp(argv[1], "-h")) {
        printf("usage: run <strategy> [--key value ...]\n\n");
        printf("strategies:\n");
        for (const auto& d : registry())
            printf("   %-6s  id=%-2d  params=<field>%-16s  config=configs/%s.cfg\n",
                   d.key.c_str(), d.id, d.suffix.c_str(), d.key.c_str());
        printf("\nAny key in the config file can be overridden: run gs5 --qty 650\n");
        return argc < 2 ? 1 : 0;
    }

    const std::string key = argv[1];
    const StrategyDef* def = findStrategy(key);
    if (!def) {
        fprintf(stderr, "unknown strategy '%s' — known: %s\n",
                key.c_str(), strategyKeys().c_str());
        return 1;
    }

    // ── Config ────────────────────────────────────────────────────────────────
    Config cfg;
    const std::string cfgPath = "configs/" + key + ".cfg";
    if (!cfg.load(cfgPath)) {
        fprintf(stderr, "no config at %s\n", cfgPath.c_str());
        return 1;
    }
    cfg.applyOverrides(argc, argv);

    // ── Run settings ──────────────────────────────────────────────────────────
    const std::string underlying = cfg.getS("underlying", "NIFTY");
    const int     expiryDays = (int)cfg.get("expiryDays", 2);
    const int     nStrikes   = (int)cfg.get("strikes",    12);
    const double  step       = cfg.getD("step",           50);
    const double  spot0      = cfg.getD("spot",           24000);
    const double  atm        = cfg.getD("atm", std::round(spot0 / step) * step);
    const int     nTicks     = (int)cfg.get("ticks",      200);
    const double  vol        = cfg.getD("vol",            0.15);
    const double  rate       = cfg.getD("rate",           0.0);
    const double  spread     = cfg.getD("spread",         0.05);
    const double  noise      = cfg.getD("noise",          12.0);
    const double  drift      = cfg.getD("drift",          0.0);
    const unsigned seed      = (unsigned)cfg.get("seed",  42);
    const double  liquidity  = cfg.getD("liquidity",      0.25);
    const int     startH     = (int)cfg.get("startHour",  9);
    const int     startM     = (int)cfg.get("startMin",   20);
    const int     endH       = (int)cfg.get("endHour",    15);
    const int     endM       = (int)cfg.get("endMin",     25);
    const std::string symsCsv  = cfg.getS("symbolsCsv", "");
    const std::string ticksCsv = cfg.getS("ticksCsv",   "");

    // ── Output directory, one per run ─────────────────────────────────────────
    const std::string outRoot = cfg.getS("outDir", "out");
    const std::string outDir  = uniqueDir(outRoot + "/" + key + "_" + timestampDir());
    mkdirp(outDir);

    // ── Logging ───────────────────────────────────────────────────────────────
    // quiet=1 discards the strategy's stderr entirely. For a full-day run this is
    // not optional: the blocks log several lines per SYMBOL per tick, so a 10ms
    // session emits on the order of 10^8-10^9 lines. Keeping debug.log is for
    // short diagnostic runs.
    const bool quiet = cfg.get("quiet", 0) != 0;
    std::unique_ptr<LogStamp> stamp;
    if (quiet) {
        // Point stderr at /dev/null. The strategy still builds its log strings
        // (that happens inside production code we do not touch), but nothing is
        // formatted, timestamped, piped or written.
        if (!freopen("/dev/null", "w", stderr)) { /* keep going regardless */ }
    } else {
        // Every stderr line gets [real HH:MM:SS.uuuuuu | sim HH:MM:SS.mmm]
        // and lands in this run's debug.log.
        stamp = std::make_unique<LogStamp>(outDir + "/debug.log");
    }

    // ── Simulated session clock ───────────────────────────────────────────────
    // The strategies gate on the WALL clock (pastTime/timeReached/dteYearsOf),
    // not on the tick index. Left alone, a run started after the configured
    // exitHour would EOD-squareoff the instant it had a position, and one started
    // before entryHour would never enter — results would depend on when you
    // happened to run it. So pin the clock to the open and walk it to the close.
    MockClock::setTimeOfDay(startH, startM);

    TestHarness h;

    // ── Chain ─────────────────────────────────────────────────────────────────
    if (!symsCsv.empty()) {
        if (!h.symbols.loadCsv(symsCsv)) return 1;
    } else {
        h.symbols.buildChain(underlying, TestHarness::expiryInDays(expiryDays),
                             atm, nStrikes, step);
    }
    if (!h.symbols.ceId(atm) || !h.symbols.peId(atm)) {
        fprintf(stderr, "no CE/PE at atm=%.0f in the chain — set `atm` in %s\n",
                atm, cfgPath.c_str());
        return 1;
    }

    // ── Frontend params ───────────────────────────────────────────────────────
    // Everything in the config that is not a run setting is forwarded verbatim,
    // with the strategy's suffix appended: lotSize -> lotSizeGammaShortingv5.
    for (const auto& [field, value] : cfg.params())
        h.setParam(field + def->suffix, value);

    // Anchor contract(s), resolved from the chain unless the config names them
    // explicitly (what you would do against a real symbols.csv). Which field(s)
    // these are is per-strategy — GammaShorting wants a CE and a PE, Skew wants a
    // single entrySymId — so it comes from the registry, not from a hardcode.
    for (const auto& a : def->anchors) {
        if (cfg.has(a.field)) continue;
        const SIGNED_LONG id = a.isCall ? h.symbols.ceId(atm) : h.symbols.peId(atm);
        h.setParam(a.field + def->suffix, id);
    }
    // The squareoff checkbox is declared in the NOSUFFIX list of frontend_params.h,
    // but its NAME already carries the suffix ("squareoffGammaShortingv5"), so the
    // key we send is the same either way.
    h.setParam("squareoff" + def->suffix, cfg.get("squareoff", 0));

    h.create();
    def->wire(h, *def);                                   // the four blocks
    h.sb->setLotSize(def->id, (int)cfg.get("lotSize", 65));

    // ── Feed ──────────────────────────────────────────────────────────────────
    // Must exist BEFORE setup(): _runSetup() prices the chain to choose its
    // anchor strike, so it has to see the real opening book.
    const bool useCsv = !ticksCsv.empty() && h.loadTicks(ticksCsv);
    double spot = spot0;
    if (useCsv) h.feed.apply(0);
    else        h.quoteChain(spot, vol, spread, rate);

    const int steps = useCsv ? (int)h.feed.tickCount() : nTicks;

    // The tick grid: how much SIMULATED time each tick consumes. 100 ms is the
    // feed's real cadence, and it is the default.
    //
    // Consequence worth knowing: at 100 ms, `ticks` ticks only cover
    // ticks/10 seconds of session, so a few thousand ticks will NOT reach a
    // 15:20 EOD exit. To watch the whole day, either run the real number of
    // ticks (09:20->15:25 is 219,000 of them) or set `tickMs = 0`, which
    // compresses the configured session evenly across however many ticks you
    // have — useful for exercising EOD/stop-loss without a huge run.
    int tickMs = (int)cfg.get("tickMs", 100);
    if (tickMs <= 0) {
        const int64_t sessionMs =
            (int64_t)((endH * 60 + endM) - (startH * 60 + startM)) * 60 * 1000;
        tickMs = (steps > 1 && sessionMs > 0) ? (int)(sessionMs / (steps - 1)) : 0;
    }

    // ── Banner + the exact settings used ──────────────────────────────────────
    printf("=== %s  (id=%d) ===\n", def->label.c_str(), def->id);
    printf("  chain      : %s  %s  expiry=%s  atm=%.0f  T=%.4f yr\n",
           useCsv ? "CSV" : "generated", underlying.c_str(),
           h.symbols.expiry().c_str(), atm, h.chainT());
    printf("  session    : starts %02d:%02d   %d ticks x %d ms = %.1f s of session\n",
           startH, startM, steps, tickMs, (double)(steps - 1) * tickMs / 1000.0);
    printf("  market     : spot=%.0f vol=%.2f spread=%.2f noise=%.1f liquidity=%.2f seed=%u\n",
           spot0, vol, spread, noise, liquidity, seed);
    printf("  md/logging : mdMode=%s  quiet=%d\n",
           cfg.getS("mdMode", "all").c_str(), (int)quiet);
    printf("  out        : %s/\n\n", outDir.c_str());

    { std::ofstream cf(outDir + "/config.txt");
      cf << "strategy = " << def->key << "  (id=" << def->id
         << ", suffix=" << def->suffix << ")\n";
      cf << "outDir   = " << outDir << "\n\n";
      for (const auto& [k, v] : cfg.params()) cf << k << " = " << v << "\n"; }

    h.setup();                                  // first timer tick -> _runSetup()

    Blotter blot(h.symbols, outDir);
    std::mt19937                           rng(seed);
    std::normal_distribution<double>       jump(drift, noise);
    std::uniform_real_distribution<double> coin(0.0, 1.0);

    // ── Which symbols get a market-data callback each tick ────────────────────
    // "all"    — every leg in the chain, like the live feed. 51x the work.
    // "traded" — the anchor CE/PE plus any leg currently held or resting.
    //            _collect() re-runs every block for every symbol it is ticked
    //            with, and the strategies re-read whatever chain legs they need on
    //            each call, so this reaches the same decisions far cheaper. It is
    //            the only way a full-day 10ms run finishes in reasonable time.
    const std::string mdMode = cfg.getS("mdMode", "all");
    const bool        mdAll  = (mdMode != "traded");

    auto mdSymbols = [&]() {
        std::vector<SIGNED_LONG> v{ h.symbols.ceId(atm), h.symbols.peId(atm) };
        for (auto id : h.symbols.allIds())
            if (h.netQty(def->id, id) != 0 || h.hasPending(def->id, id))
                if (id != v[0] && id != v[1]) v.push_back(id);
        return v;
    };

    // One progress line each time the SIMULATED clock rolls into a new hour, so a
    // multi-million-tick run tells you where it is in the trading day rather than
    // going silent. Shows what the book looks like at the top of each hour.
    int lastHour = -1;
    auto hourMark = [&](Blotter& b, int t, double sp) {
        const int hr = MockClock::hourOfDay();
        if (hr == lastHour) return;
        if (lastHour >= 0) {
            char clk[16];
            printf("  --- %s  %3d%% (t=%d/%d)  spot=%.2f  fills=%zu  pnl=%.0f  %s\n",
                   MockClock::hhmmssms(clk, sizeof(clk)),
                   (int)(100.0 * t / steps), t, steps, sp,
                   b.fills(), b.pnl(h), b.openLegs().c_str());
            fflush(stdout);
        }
        lastHour = hr;
    };

    printf("=== TRADES ===\n");
    for (int t = 0; t < steps; ++t) {
        if (t > 0) MockClock::advanceMs(tickMs);          // the session moves on
        hourMark(blot, t, spot);

        if (useCsv) {
            h.step(t);
            spot = h.spotOf(h.symbols.ceId(atm));
        } else {
            spot += jump(rng);
            h.quoteChain(spot, vol, spread, rate);
            if (mdAll) h.tickAll();
            else       h.tickSymbols(mdSymbols());
        }


        // Passive liquidity. A leg that rests AT the ask (GS5's entry) can
        // only fill when an aggressive buyer LIFTS THE OFFER — the book's own bid
        // never reaches it, and the exit block chases it back to the ask every
        // tick. `liquidity` is the per-tick chance that happens. At 0 such a
        // strategy correctly rests forever and never gets a position.
        if (liquidity > 0 && coin(rng) < liquidity) {
            for (auto id : h.symbols.allIds())
                if (h.hasPending(def->id, id)) {
                    const SIGNED_LONG lot = cfg.get("lotSize", 65);
                    h.hitResting(id, lot * (SIGNED_LONG)(1 + rng() % 3));  // a random slice
                    break;                                 // one leg per tick — that IS the race
                }
        }

        h.pumpTimer();                                     // exit onTimer: reprice / EOD / stop-loss
        blot.drain(h, t, spot);
    }

    blot.finish(h, spot);
    printf("\n  %s/{trades.csv, positions.csv, tags.csv, config.txt%s}\n",
           outDir.c_str(), quiet ? "" : ", debug.log");
    if (quiet)
        printf("  (quiet=1 — no debug.log; drop it for a short diagnostic run)\n");
    return 0;
}
