#pragma once
/**
 * includes_Test/TestHarness.h
 *
 * Drives the REAL includes/StrategyBase.h and the REAL signal/decision/exit/
 * hedge blocks against MockExchange. Nothing in includes/ or the strategy
 * blocks is modified — not even drive(), which the harness simply bypasses:
 * it calls the onTimerEvent/onMarketDataEvent callbacks directly (they are
 * private overrides, but dispatch through API2::SGContext* is legal and
 * resolves to them; see mock_api/sgContext.h).
 *
 * ── Typical test ──────────────────────────────────────────────────────────────
 *   TestHarness h;
 *   h.symbols.buildChain("NIFTY", h.expiryInDays(14), 24000, 10, 50);
 *   h.setParam("symbolIdCEGammaShortingv5", h.symbols.ceId(24000));
 *   ...
 *   auto* sig = new GammaShortV5Signal();
 *   h.create();
 *   h.sb->addSignal(sig);
 *   h.sb->addDecision(new GammaShortV5Decision(*sig));
 *   ...
 *   h.quoteChain(24000, 0.15);   // parity-consistent quotes at spot=24000
 *   h.setup();                   // first timer tick -> _runSetup()
 *   h.tickAll();                 // one market-data pass over the chain
 *   CHECK_LT(h.netQty(GAMMA_SHORT_V5_ID, sig->activeTradeCE()), 0);
 *
 * ── Clock ─────────────────────────────────────────────────────────────────────
 * StrategyBase::pastTime() and dteYearsOf() read the WALL CLOCK, so tests must
 * not hardcode dates. expiryInDays(n) yields an expiry n days out, and
 * chainT() reproduces StrategyBase::dteYearsOf()'s exact (non-calendar) year
 * convention so the harness prices options on the SAME T the strategy computes
 * — without which put-call parity, and therefore GS5's spot, would not close.
 */
#include "MockClock.h"          // must come first: interposes time() for StrategyBase
#include "../mock_api/sgContext.h"
#include "SymbolMap.h"
#include "MarketCsv.h"

#include "../../includes/StrategyBase.h"
#include "../../includes/GreeksComp.h"

#include <cmath>
#include <cstdio>
#include <ctime>
#include <string>
#include <vector>

class TestHarness {
public:
    API2::UserParams         params;
    API2::StrategyParameters sp{&params};
    SymbolMap                symbols;
    MarketCsv                feed;
    StrategyBase*            sb = nullptr;

    TestHarness() {
        API2::MockExchange::instance().reset();
    }
    ~TestHarness() {
        delete sb;
        API2::MockExchange::instance().reset();
    }
    TestHarness(const TestHarness&)            = delete;
    TestHarness& operator=(const TestHarness&) = delete;

    static API2::MockExchange& ex() { return API2::MockExchange::instance(); }

    // ── Params ────────────────────────────────────────────────────────────────
    // Keys are exactly what frontend_params.h asks for, e.g.
    // "symbolIdCEGammaShortingv5" ( fieldName + STRATEGY_NAME ).
    void setParam(const std::string& key, SIGNED_LONG v) { params.set(key, v); }

    // ── Construction ──────────────────────────────────────────────────────────
    StrategyBase* create(const char* name = "TestStrategy") {
        sb = new StrategyBase(&sp, name);
        ex().attach(sb);
        return sb;
    }

    // First timer tick runs StrategyBase::_runSetup() (subscribe, build pools,
    // block onSetup). Quotes must already be in the book — onSetup prices the
    // chain to pick its anchor strike.
    void setup() { pumpTimer(); }

    // ── Event pumps ───────────────────────────────────────────────────────────
    // Each pump is followed by match(), which delivers the fill/cancel/reject
    // callbacks for whatever the strategy just sent. See sgContext.h for why
    // fills cannot be delivered inside newOrder().
    void pumpTimer() {
        if (!sb) return;
        static_cast<API2::SGContext*>(sb)->onTimerEvent();
        ex().match();
    }
    void pumpTick(SIGNED_LONG sym) {
        if (!sb) return;
        static_cast<API2::SGContext*>(sb)->onMarketDataEvent((UNSIGNED_LONG)sym);
        ex().match();
    }

    // One market-data pass over every quoted symbol — what the live feed does.
    void tickAll() {
        for (auto id : symbols.allIds())
            if (ex().quote(id)) pumpTick(id);
    }

    // Market-data pass over ONLY the given symbols.
    //
    // Why you want this for a long run: StrategyBase::_collect() re-runs EVERY
    // block for EVERY symbol it is ticked with, and the exit blocks recompute
    // portfolio greeks/PnL each time. Ticking a 51-leg chain therefore costs 51x
    // per market snapshot, and at a 10ms grid a full session is ~112M callbacks —
    // hours of CPU, mostly spent re-deriving the same decision from the same
    // chain. The strategies read whatever legs they need out of the chain on each
    // call, so ticking them with the legs they actually trade produces the same
    // decisions for a fraction of the work. See `mdMode` in the runner.
    void tickSymbols(const std::vector<SIGNED_LONG>& syms) {
        for (auto id : syms)
            if (ex().quote(id)) pumpTick(id);
    }

    // Re-run matching only (no new market data): lets a resting DAY order fill
    // once the book has moved under it.
    void settle() { ex().match(); }

    /**
     * An aggressive buyer lifts (or seller hits) whatever is resting on `sym`,
     * taking `qty` at the resting order's own limit price. qty < 0 = all of it.
     *
     * This is how you fill a PASSIVE leg. Moving the quote will not do it: a
     * resting sell sits AT the ask, and GS5's exit block chases it back to the
     * current ask on every tick, so the book's own bid can never reach it. Use
     * this to say "the offer got taken", then let the callbacks cascade.
     */
    void hitResting(SIGNED_LONG sym, SIGNED_LONG qty = -1) {
        ex().hitResting(sym, qty);
        ex().match();   // let onFilled -> leg-sync -> the market catch-up settle
    }

    // ── CSV replay ────────────────────────────────────────────────────────────
    bool loadTicks(const std::string& path) { return feed.load(path); }

    // Apply CSV snapshot i, then fire onMarketDataEvent for each symbol it moved.
    void step(size_t i) {
        for (auto sym : feed.apply(i)) pumpTick(sym);
    }
    void replay(size_t from = 0, size_t to = (size_t)-1) {
        size_t end = std::min(to, feed.tickCount());
        for (size_t i = from; i < end; ++i) step(i);
    }

    // ── Quote generation ──────────────────────────────────────────────────────
    // Prices EVERY strike in the chain with Black-Scholes at `spot`, so the
    // book satisfies put-call parity exactly: C - P == S - K*exp(-rT). That is
    // what makes StrategyBase::spotFromParity() recover `spot`, which GS5
    // depends on for strike selection. Hand-written quotes will not do this.
    //
    // halfSpreadRupees is each side's distance from mid, in RUPEES — an ABSOLUTE
    // (tick-based) spread, like a real NSE option book, NOT a percentage of mid.
    // This matters: GS5's decision block assigns each leg an ASK or BID role from
    // the CE/PE spread RATIO (both rest only when it lands in [0.8, 1.2]). A
    // spread proportional to mid would make that ratio track the CE/PE price
    // ratio, so an ordinary ATM straddle — where the call is worth more than the
    // put — would silently drift out of the band and the strategy would rest only
    // one leg. Equal absolute spreads give ratio == 1.0. Widen ONE leg with
    // setQuote() when you want to exercise the asymmetric BID-role path.
    void quoteChain(double spot, double iv = 0.15, double halfSpreadRupees = 0.05,
                    double r = 0.065) {
        const double T = chainT();
        for (auto id : symbols.allIds()) {
            const auto* c = symbols.byId(id);
            if (!c) continue;

            double mid;
            if (c->right == "FUT") {
                mid = spot;                     // spotFromFutures() reads ltp
            } else {
                mid = bsPrice(spot, c->strike, T, r, iv, c->right == "CE");
                if (mid < 0.05) mid = 0.05;     // exchange tick floor
            }
            const double half = halfSpreadRupees;
            const double bid  = std::max(0.05, mid - half);
            ex().setQuote(id,
                          (SIGNED_LONG)std::llround(bid * 100.0),
                          (SIGNED_LONG)std::llround((mid + half) * 100.0),
                          (SIGNED_LONG)std::llround(mid * 100.0),
                          (SIGNED_LONG)std::llround(spot * 100.0));
        }
        _lastSpot = spot;
    }

    // Move the market and deliver it: re-quote at a new spot, then tick.
    void moveSpot(double spot, double iv = 0.15, double halfSpreadRupees = 0.05) {
        quoteChain(spot, iv, halfSpreadRupees);
        tickAll();
    }

    // Override one leg's quote (e.g. to make a resting SELL marketable by
    // lifting the bid above it, or to widen a spread past slippageDiffPct).
    void setQuote(SIGNED_LONG sym, double bid, double ask, double ltp) {
        ex().setQuote(sym,
                      (SIGNED_LONG)std::llround(bid * 100.0),
                      (SIGNED_LONG)std::llround(ask * 100.0),
                      (SIGNED_LONG)std::llround(ltp * 100.0));
    }

    // The `spot` column carried alongside a leg's quote, in rupees. StrategyBase
    // never reads this (it derives spot from parity/futures) — it is here so a
    // replay can report the spot the CSV actually said.
    double spotOf(SIGNED_LONG sym) const {
        auto* q = ex().quote(sym);
        return q ? q->spot / 100.0 : 0.0;
    }

    // ── Clock ─────────────────────────────────────────────────────────────────
    // Expiry n days from today, as YYYYMMDD. Never hardcode a date in a test —
    // dteYearsOf() reads the wall clock and a past expiry silently yields T=0,
    // which zeroes every greek.
    static std::string expiryInDays(int n) {
        time_t t = ::time(nullptr) + (time_t)n * 86400;
        struct tm lt = *localtime(&t);
        char buf[16];
        snprintf(buf, sizeof(buf), "%04d%02d%02d",
                 1900 + lt.tm_year, 1 + lt.tm_mon, lt.tm_mday);
        return buf;
    }

    // Byte-for-byte the same convention as StrategyBase::dteYearsOf() — NOT
    // calendar years (it strips 63900 non-trading seconds per day and divides
    // by 8212500). Harness and strategy must agree or parity will not close.
    double chainT() const {
        const std::string& e = symbols.expiry();
        if (e.size() != 8) return 0.0;
        struct tm t = {};
        t.tm_year = std::stoi(e.substr(0, 4)) - 1900;
        t.tm_mon  = std::stoi(e.substr(4, 2)) - 1;
        t.tm_mday = std::stoi(e.substr(6, 2));
        t.tm_hour = 15; t.tm_min = 30;
        double s = (double)mktime(&t) - (double)::time(nullptr);
        s -= std::floor(s / 86400.0) * 63900.0;
        return s > 0 ? s / 8212500.0 : 0.0;
    }

    // Black-Scholes price. GreeksComp.h exposes greeks and IV but no price.
    static double bsPrice(double S, double K, double T, double r,
                          double sigma, bool isCall) {
        if (T <= 0 || sigma <= 0 || S <= 0 || K <= 0)
            return isCall ? std::max(S - K, 0.0) : std::max(K - S, 0.0);
        const double sq = std::sqrt(T);
        const double d1 = (std::log(S / K) + (r + 0.5 * sigma * sigma) * T) / (sigma * sq);
        const double d2 = d1 - sigma * sq;
        const double disc = std::exp(-r * T) * K;
        return isCall ?  S * norm_cdf(d1)  - disc * norm_cdf(d2)
                      :  disc * norm_cdf(-d2) - S * norm_cdf(-d1);
    }

    // ── Assertion surface ─────────────────────────────────────────────────────
    SIGNED_LONG netQty(int sid, SIGNED_LONG sym) const { return sb->netQty(sid, sym); }
    bool hasPending(int sid, SIGNED_LONG sym) const    { return sb->hasPending(sid, sym); }

    const std::vector<API2::OrderRecord>& orders() const { return ex().orders(); }

    std::vector<API2::OrderRecord> ordersFor(SIGNED_LONG sym) const {
        std::vector<API2::OrderRecord> v;
        for (auto& o : ex().orders()) if (o.sym == sym) v.push_back(o);
        return v;
    }
    // Signed filled qty for a symbol across every order (+buy, -sell).
    SIGNED_LONG filledQty(SIGNED_LONG sym) const {
        SIGNED_LONG q = 0;
        for (auto& o : ex().orders())
            if (o.sym == sym) q += (o.isBuy ? o.filledQty : -o.filledQty);
        return q;
    }
    size_t orderCount(SIGNED_LONG sym) const { return ordersFor(sym).size(); }
    size_t restingOrders() const             { return ex().liveCount(); }
    void   clearOrderLog()                   { ex().clearLog(); }

    // Did any order carry a tag starting with `prefix` ("hedge_", "entry_",
    // "squareoff", "leg_sync_market")? Use this to prove a test actually
    // exercised the path it claims to — a test that never triggers the hedge
    // will happily "pass" an assertion about hedging.
    bool sawTag(const std::string& prefix) const {
        for (const auto& o : ex().orders())
            if (o.tag.rfind(prefix, 0) == 0) return true;
        return false;
    }
    size_t countTag(const std::string& prefix) const {
        size_t n = 0;
        for (const auto& o : ex().orders())
            if (o.tag.rfind(prefix, 0) == 0) ++n;
        return n;
    }

    // Fill scripting — see API2::MockExchange.
    void scriptPartial(double frac) { ex().scriptPartial(frac); }
    void scriptCancel()             { ex().scriptCancel(); }
    void scriptReject()             { ex().scriptReject(); }

    void dumpOrders() const {
        fprintf(stderr, "--- %zu orders ---\n", ex().orders().size());
        for (auto& o : ex().orders())
            fprintf(stderr, "  sym=%lld %s px=%.2f qty=%lld filled=%lld @%.2f %s%s\n",
                    (long long)o.sym, o.isBuy ? "BUY " : "SELL",
                    o.px / 100.0, (long long)o.qty, (long long)o.filledQty,
                    o.fillPx / 100.0, o.outcome.c_str(),
                    o.validity == API2::CONSTANTS::CMD_OrderValidity_DAY ? " [DAY]" : "");
    }

    double lastSpot() const { return _lastSpot; }

private:
    double _lastSpot = 0.0;
};
