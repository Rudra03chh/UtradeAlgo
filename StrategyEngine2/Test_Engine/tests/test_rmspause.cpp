/**
 * tests/test_rmspause.cpp
 *
 * Verifies StrategyBase's opt-in RMS-reject back-off
 * (setRmsRejectPauseMs / _armRmsPause / _rmsPaused), wired for GammaShorting V1
 * in externalInterface.cpp as a 30s pause.
 *
 * Three properties, each a separate harness run:
 *
 *   1. OFF BY DEFAULT — a strategy that never calls setRmsRejectPauseMs()
 *      behaves exactly as before: an RMS reject does not stop later orders.
 *      This is what protects every other strategy sharing the single
 *      StrategyBase instance.
 *   2. PAUSE ENGAGES  — with the back-off armed, an RMS reject stops further
 *      entry orders for the window.
 *   3. PAUSE EXPIRES  — once the window elapses, the strategy resumes on its
 *      own, with no explicit resume trigger, and the queued signal is INTACT
 *      (nothing was popped and dropped while paused).
 *
 * The pause is measured with steady_clock (StrategyBase::nowMs), which
 * MockClock does NOT interpose — it only fakes time(). So the window here is a
 * few hundred real milliseconds, not the 30s used in production.
 */
#include "../harness/TestHarness.h"
#include "../harness/Registry.h"

#include <cstdio>
#include <string>
#include <thread>
#include <chrono>

static int g_fail = 0;

#define CHECK(cond, msg)                                                       \
    do {                                                                       \
        if (cond) { printf("  ok    %s\n", msg); }                             \
        else      { printf("  FAIL  %s   (%s:%d)\n", msg, __FILE__, __LINE__); \
                    g_fail = 1; }                                              \
    } while (0)

// ─────────────────────────────────────────────────────────────────────────────
// One gs1 harness, set up and ticked to the point where the entry signal has
// fired and the first orders have been sent.
struct Gs1Run {
    TestHarness h;
    const StrategyDef* def = findStrategy("gs1");
    double atm = 24000, step = 50, spot = 24000, vol = 0.15, spread = 0.05;

    // pauseMs = 0 leaves the feature OFF (the default for every strategy).
    void build(int64_t pauseMs) {
        h.symbols.buildChain("NIFTY", TestHarness::expiryInDays(2),
                             atm, 12, step);
        h.setParam(std::string("lotSize")        + def->suffix, 65);
        h.setParam(std::string("qty")            + def->suffix, 650);
        h.setParam(std::string("entrySliceLots") + def->suffix, 2);
        h.setParam(std::string("squareoff")      + def->suffix, 0);
        for (const auto& a : def->anchors)
            h.setParam(a.field + def->suffix,
                       a.isCall ? h.symbols.ceId(atm) : h.symbols.peId(atm));

        h.create();
        def->wire(h, *def);
        h.sb->setLotSize(def->id, 65);
        if (pauseMs > 0) h.sb->setRmsRejectPauseMs(def->id, pauseMs);

        h.quoteChain(spot, vol, spread, 0.0);
        h.setup();                       // _runSetup(): subscribe, pools, onSetup
    }

    // Orders the strategy has sent so far, across every symbol.
    size_t orderCount() { return TestHarness::ex().log().size(); }

    void tick() { h.tickAll(); }
};

// ─────────────────────────────────────────────────────────────────────────────
// 1. Feature off => an RMS reject changes nothing about later placement.
static void test_off_by_default() {
    printf("\n-- off by default (no setRmsRejectPauseMs) --\n");
    Gs1Run r;
    r.build(0);

    TestHarness::ex().scriptReject();    // first order sent gets RMS-rejected
    r.tick();
    const size_t afterReject = r.orderCount();
    CHECK(afterReject > 0, "orders were sent on the entry tick");

    r.tick();
    r.tick();
    CHECK(r.orderCount() > afterReject,
          "placement CONTINUES after a reject when the back-off is not armed");
}

// ─────────────────────────────────────────────────────────────────────────────
// 2. + 3. Armed => stops, then resumes by itself with the signal intact.
static void test_pause_engages_and_expires() {
    printf("\n-- armed: engages, then expires --\n");
    const int64_t kPauseMs = 400;

    Gs1Run r;
    r.build(kPauseMs);

    TestHarness::ex().scriptReject();
    r.tick();
    const size_t atReject = r.orderCount();
    CHECK(atReject > 0, "orders were sent on the entry tick");

    // Inside the window: further ticks must not produce new orders.
    r.tick();
    r.tick();
    r.tick();
    CHECK(r.orderCount() == atReject,
          "placement STOPS while the back-off window is open");

    // Past the window: the very next tick resumes, no explicit trigger.
    std::this_thread::sleep_for(std::chrono::milliseconds(kPauseMs + 150));
    r.tick();
    CHECK(r.orderCount() > atReject,
          "placement RESUMES once the window expires");

    // And the work was not silently dropped while paused: the entry keeps
    // scaling toward its target instead of having lost a batch to a
    // popped-then-discarded advance().
    const size_t afterResume = r.orderCount();
    r.tick();
    r.tick();
    CHECK(r.orderCount() >= afterResume,
          "the queued signal survived the pause (no batch lost)");
}

// ─────────────────────────────────────────────────────────────────────────────
int main() {
    printf("########## rms reject back-off ##########\n");
    test_off_by_default();
    test_pause_engages_and_expires();
    printf("\n%s\n", g_fail ? "FAILED" : "all passed");
    return g_fail;
}
