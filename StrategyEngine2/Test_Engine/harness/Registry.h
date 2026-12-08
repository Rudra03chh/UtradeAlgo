#pragma once
/**
 * includes_Test/harness/Registry.h
 *
 * Maps a short CLI key ("gs5", "skew") to a strategy: its id, its frontend-param
 * suffix, and the code that wires its four blocks into StrategyBase — the same
 * wiring externalInterface.cpp does in production.
 *
 * ── Adding a strategy ─────────────────────────────────────────────────────────
 *   1. #include its four block headers below.
 *   2. Add one WIRE(...) line to registry().
 *   3. Drop a configs/<key>.cfg next to the others.
 * No change to the runner.
 *
 * ── Why strategies/GammaShorting (the legacy one, id=1) is absent ─────────────
 * It declares GammaShortSignal / GammaShortHedge / GammaShortDecision /
 * GammaShortExit — the SAME class names as GammaShorting_v1. The two headers
 * cannot coexist in one translation unit. externalInterface.cpp has the same
 * constraint and also builds only v1..v5 + Skew, so we match it.
 *
 * ── The param suffix ──────────────────────────────────────────────────────────
 * Each strategy reads its params as `<fieldName><STRATEGY_NAME>`, e.g.
 * "lotSize" + "GammaShortingv5". `suffix` below is that STRATEGY_NAME, taken
 * verbatim from the strategy's frontend_params.h. Config files store the bare
 * field name; the runner joins the two.
 */
#include "TestHarness.h"
#include "Config.h"

#include <functional>
#include <string>
#include <vector>

// ── GammaShorting v1..v5 ─────────────────────────────────────────────────────
#include "../../signal/GammaShorting_v1.h"
#include "../../hedge/GammaShorting_v1.h"
#include "../../decision/GammaShorting_v1.h"
#include "../../exit/GammaShorting_v1.h"
#include "../../strategies/GammaShorting_v1/id.h"

#include "../../signal/GammaShorting_v2.h"
#include "../../hedge/GammaShorting_v2.h"
#include "../../decision/GammaShorting_v2.h"
#include "../../exit/GammaShorting_v2.h"
#include "../../strategies/GammaShorting_v2/id.h"

#include "../../signal/GammaShorting_v3.h"
#include "../../hedge/GammaShorting_v3.h"
#include "../../decision/GammaShorting_v3.h"
#include "../../exit/GammaShorting_v3.h"
#include "../../strategies/GammaShorting_v3/id.h"

#include "../../signal/GammaShorting_v4.h"
#include "../../hedge/GammaShorting_v4.h"
#include "../../decision/GammaShorting_v4.h"
#include "../../exit/GammaShorting_v4.h"
#include "../../strategies/GammaShorting_v4/id.h"

#include "../../signal/GammaShorting_v5.h"
#include "../../hedge/GammaShorting_v5.h"
#include "../../decision/GammaShorting_v5.h"
#include "../../exit/GammaShorting_v5.h"
#include "../../strategies/GammaShorting_v5/id.h"


// ── Skew (no hedge block) ────────────────────────────────────────────────────
#include "../../signal/Skew.h"
#include "../../decision/Skew.h"
#include "../../exit/Skew.h"
#include "../../strategies/Skew/id.h"

/**
 * The frontend fields that carry the ANCHOR contract the strategy is pointed at.
 * The runner fills these from the generated chain (at the `atm` strike) unless
 * the config names them explicitly — which is what you would do when running
 * against a real symbols.csv.
 *
 * They are NOT the same field for every strategy: GammaShorting takes a CE and a
 * PE (symbolIdCE / symbolIdPE); Skew takes a single leg (entrySymId). Hardcoding
 * "symbolIdCE" in the runner would silently leave Skew's anchor at 0, and it
 * would refuse to start.
 */
struct AnchorField {
    std::string field;   // e.g. "symbolIdCE"
    bool        isCall;  // pull the CE (true) or the PE (false) at `atm`
};

struct StrategyDef {
    std::string key;        // CLI name:            "gs5"
    std::string suffix;     // frontend-param name: "GammaShortingv5"
    std::string label;      // human readable
    int         id = 0;     // strategyId from strategies/<X>/id.h
    std::vector<AnchorField> anchors;

    // Wires the blocks into h.sb. Runs AFTER the params are staged, because
    // addSignal() triggers readParams() immediately.
    std::function<void(TestHarness&, const StrategyDef&)> wire;
};

// GammaShorting v1..v5 all anchor on a CE + PE pair at the ATM strike.
inline std::vector<AnchorField> gsAnchors() {
    return { {"symbolIdCE", true}, {"symbolIdPE", false} };
}

// Every strategy has the same block shape: Signal(), Hedge(sig), Decision(sig),
// Exit(sig) — so one template covers all of them.
template <class Sig, class Hdg, class Dec, class Ext>
static void wireFour(TestHarness& h, const StrategyDef& d) {
    auto* sig = new Sig();
    h.sb->addSignal  (sig);
    h.sb->addHedge   (new Hdg(*sig));
    h.sb->addDecision(new Dec(*sig));
    h.sb->addExit    (new Ext(*sig));
}

// Skew has no hedge block.
template <class Sig, class Dec, class Ext>
static void wireThree(TestHarness& h, const StrategyDef& d) {
    auto* sig = new Sig();
    h.sb->addSignal  (sig);
    h.sb->addDecision(new Dec(*sig));
    h.sb->addExit    (new Ext(*sig));
}

inline const std::vector<StrategyDef>& registry() {
    static const std::vector<StrategyDef> r = {
        { "gs1", "GSv1", "GammaShorting V1", GAMMA_SHORT_V1_ID, gsAnchors(),
          wireFour<GammaShortSignal,   GammaShortHedge,   GammaShortDecision,   GammaShortExit>   },
        { "gs2", "GammaShortingv2", "GammaShorting V2", GAMMA_SHORT_V2_ID, gsAnchors(),
          wireFour<GammaShortV2Signal, GammaShortV2Hedge, GammaShortV2Decision, GammaShortV2Exit> },
        { "gs3", "GammaShortingv3", "GammaShorting V3", GAMMA_SHORT_V3_ID, gsAnchors(),
          wireFour<GammaShortV3Signal, GammaShortV3Hedge, GammaShortV3Decision, GammaShortV3Exit> },
        { "gs4", "GammaShortingv4", "GammaShorting V4", GAMMA_SHORT_V4_ID, gsAnchors(),
          wireFour<GammaShortV4Signal, GammaShortV4Hedge, GammaShortV4Decision, GammaShortV4Exit> },
        { "gs5", "GammaShortingv5", "GammaShorting V5", GAMMA_SHORT_V5_ID, gsAnchors(),
          wireFour<GammaShortV5Signal, GammaShortV5Hedge, GammaShortV5Decision, GammaShortV5Exit> },
        // Skew: single anchor leg, and no hedge block.
        { "skew", "Skew",           "Skew",             SKEW_ID, {{"entrySymId", true}},
          wireThree<SkewSignal, SkewDecision, SkewExit> },
    };
    return r;
}

inline const StrategyDef* findStrategy(const std::string& key) {
    for (const auto& d : registry())
        if (d.key == key) return &d;
    return nullptr;
}

inline std::string strategyKeys() {
    std::string s;
    for (const auto& d : registry()) { if (!s.empty()) s += ", "; s += d.key; }
    return s;
}
