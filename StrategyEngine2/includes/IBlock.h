// // #pragma once
// // /**
// //  * includes/IBlock.h
// //  * Pure interfaces for signal, hedge, and exit blocks.
// //  * Forward declares StrategyContext (defined in StrategyBase.h).
// //  * Forward declares StrategyBase (for readParams signature).
// //  */
// // #include "OrderReq.h"
// // #include <vector>

// // class StrategyContext;  // full definition in StrategyBase.h
// // class StrategyBase;     // full definition in StrategyBase.h

// // // =============================================================================
// // //  ISignalBlock — WHEN + WHAT to enter
// // // =============================================================================
// // class ISignalBlock {
// // public:
// //     virtual ~ISignalBlock() = default;

// //     // Unique strategy ID (from strategies/X/id.h)
// //     virtual int strategyId() const = 0;

// //     // ── Called automatically by StrategyBase::addSignal() ─────────────────────
// //     // Read ALL frontend params for this strategy here.
// //     // Label format: "fieldName-StrategyName"
// //     // Use sb.failInit("reason") if a required field is missing/invalid.
// //     //
// //     // One-liner when using X-macro frontend_params.h:
// //     //   GS::readParams(sb, _p);
// //     virtual void readParams(StrategyBase& sb) {}

// //     // ── Called once on first timer tick ───────────────────────────────────────
// //     // Subscribe symbols, build option chain maps, build order pools.
// //     virtual void onSetup(StrategyContext& ctx) {}

// //     // ── Called on every market data tick ──────────────────────────────────────
// //     // Return orders when entry conditions are met, empty vector otherwise.
// //     // Use waitForFill=true (default) for entry orders.
// //     virtual std::vector<OrderReq> onTick(SIGNED_LONG     sym,
// //                                           StrategyContext& ctx) { return {}; }

// //     // ── Called when a candle of 'periodMin' minutes closes ────────────────────
// //     // Use for candle-based strategies (breakout, MA crossover, etc.)
// //     virtual std::vector<OrderReq> onCandle(int             periodMin,
// //                                             const Candle&   c,
// //                                             StrategyContext& ctx) { return {}; }
// // };

// // // =============================================================================
// // //  IHedgeBlock — ongoing position management
// // // =============================================================================
// // class IHedgeBlock {
// // public:
// //     virtual ~IHedgeBlock() = default;

// //     virtual int  strategyId() const = 0;

// //     // Called automatically by StrategyBase::addHedge().
// //     // Usually empty — hedge shares params via signal's params() accessor.
// //     virtual void readParams(StrategyBase& sb) {}

// //     virtual void onSetup(StrategyContext& ctx) {}

// //     // Called on every tick. MUST set waitForFill=false in returned orders.
// //     virtual std::vector<OrderReq> onTick(SIGNED_LONG     sym,
// //                                           StrategyContext& ctx) { return {}; }
// // };

// // // =============================================================================
// // //  IExitBlock — when to close all positions for a strategy
// // // =============================================================================
// // class IExitBlock {
// // public:
// //     virtual ~IExitBlock() = default;

// //     virtual int  strategyId() const = 0;

// //     // Called automatically by StrategyBase::addExit().
// //     virtual void readParams(StrategyBase& sb) {}

// //     virtual void onSetup(StrategyContext& ctx) {}

// //     // Called after every fill. Return true to trigger square-off.
// //     virtual bool shouldExitOnFill(const FillInfo&              f,
// //                                    const std::vector<Position>& pos,
// //                                    StrategyContext&             ctx) { return false; }

// //     // Called on every market tick. Return true to trigger square-off.
// //     // Keep fast — no heavy computation here.
// //     virtual bool shouldExitOnTick(SIGNED_LONG                  sym,
// //                                    const std::vector<Position>& pos,
// //                                    StrategyContext&             ctx) { return false; }

// //     // Called every 500ms. Best for EOD time gates and daily loss limits.
// //     virtual bool shouldExitOnTimer(const std::vector<Position>& pos,
// //                                     StrategyContext&             ctx) { return false; }
// // };


// #pragma once
// /**
//  * includes/IBlock.h
//  *
//  * Four block interfaces:
//  *
//  *   ISignalBlock  — emits Signals (ENTER_STRADDLE etc.)
//  *   IHedgeBlock   — emits Signals (FORWARD_HEDGE etc.)
//  *   IDecisionBlock— reads signals from priority queue → returns OrderReqs
//  *   IExitBlock    — modifies order queue (same as before)
//  *
//  * Flow in onMarketDataEvent:
//  *   signal.onTick()     → vector<Signal>  ─┐
//  *   hedge.onTick()      → vector<Signal>   ├→ priority queue
//  *                                          ↓
//  *   decision.decide()   → vector<OrderReq> → order queue
//  *                                          ↓
//  *   exit.shouldExit...  → modifies order queue
//  *                                          ↓
//  *   OrderEngine::place()
//  */
// #include "OrderReq.h"
// #include "Signals.h"
// #include <vector>

// class StrategyContext;
// class StrategyBase;

// // =============================================================================
// //  ISignalBlock — WHEN conditions are met, emit a Signal
// //  Does NOT decide what order to place. That is the decision block's job.
// // =============================================================================
// class ISignalBlock {
// public:
//     virtual ~ISignalBlock() = default;
//     virtual int  strategyId() const = 0;

//     // Called by StrategyBase::addSignal()
//     virtual void readParams(StrategyBase& sb) {}

//     // Called once on first timer tick
//     virtual void onSetup(StrategyContext& ctx) {}

//     // Called on every market tick. Return signals when conditions met.
//     // Empty = no signal this tick.
//     virtual std::vector<Signal> onTick(SIGNED_LONG     sym,
//                                         StrategyContext& ctx) { return {}; }

//     // Called when a candle closes (periodMin matches)
//     virtual std::vector<Signal> onCandle(int             periodMin,
//                                           const Candle&   c,
//                                           StrategyContext& ctx) { return {}; }
// };

// // =============================================================================
// //  IHedgeBlock — monitors position Greeks, emits hedge Signals
// // =============================================================================
// class IHedgeBlock {
// public:
//     virtual ~IHedgeBlock() = default;
//     virtual int  strategyId() const = 0;

//     virtual void readParams(StrategyBase& sb) {}
//     virtual void onSetup(StrategyContext& ctx) {}

//     // Returns FORWARD_HEDGE, REVERSE_HEDGE, or empty
//     virtual std::vector<Signal> onTick(SIGNED_LONG     sym,
//                                         StrategyContext& ctx) { return {}; }
// };

// // =============================================================================
// //  IDecisionBlock — converts signals into orders
// //  Receives the sorted signal queue, full position state, and context.
// //  Decides WHAT orders to place and with what qty/price.
// // =============================================================================
// class IDecisionBlock {
// public:
//     virtual ~IDecisionBlock() = default;
//     virtual int  strategyId() const = 0;

//     virtual void readParams(StrategyBase& sb) {}
//     virtual void onSetup(StrategyContext& ctx) {}

//     // Called once per tick with ALL signals for this strategy (sorted by priority).
//     // Returns the orders to place.
//     virtual std::vector<OrderReq> decide(
//         const std::vector<Signal>& signals,
//         const std::vector<Position>& positions,
//         StrategyContext& ctx) { return {}; }
// };

// // =============================================================================
// //  IExitBlock — modifies the order queue after decision block
// //  Same interface as before — checks positions and can trigger squareoff.
// // =============================================================================
// class IExitBlock {
// public:
//     virtual ~IExitBlock() = default;
//     virtual int  strategyId() const = 0;

//     virtual void readParams(StrategyBase& sb) {}
//     virtual void onSetup(StrategyContext& ctx) {}

//     virtual bool shouldExitOnFill(const FillInfo&              fi,
//                                    const std::vector<Position>& pos,
//                                    StrategyContext&             ctx) { return false; }

//     virtual bool shouldExitOnTick(SIGNED_LONG                  sym,
//                                    const std::vector<Position>& pos,
//                                    StrategyContext&             ctx) { return false; }

//     virtual bool shouldExitOnTimer(const std::vector<Position>& pos,
//                                     StrategyContext&             ctx) { return false; }
// };

#pragma once
/**
 * includes/IBlock.h
 *
 * Block interfaces for the serial-queue architecture.
 *
 * SignalMeta controls how a signal is queued and executed:
 *   isStatic    = orders frozen at signal time via decision.onSignal()
 *   isExclusive = validator(ctx) checked before execution; discard if stale
 *   batchLots   = max lots per execution step (0 = no cap)
 *   validator   = called with current StrategyContext at execution time
 *
 * Block types:
 *   ISignalBlock  → onTick/onCandle  → entry signals (STATIC + EXCLUSIVE)
 *   IHedgeBlock   → onTick           → hedge signals  (STATIC, not exclusive)
 *   IExitBlock    → onTick/onTimer/onFill → exit signals (DYNAMIC, not exclusive)
 *   IDecisionBlock→ onSignal (at signal time, STATIC)
 *                   onExecute (at exec time, DYNAMIC, called per batch)
 */
#include "OrderReq.h"
#include "Signals.h"
#include <vector>
#include <functional>

class StrategyContext;
class StrategyBase;

// ── Signal metadata ───────────────────────────────────────────────────────────
struct SignalMeta {
    bool isStatic    = true;   // false = DYNAMIC
    bool isExclusive = false;  // true  = validate before executing
    int  batchLots   = 0;      // 0 = no cap; >0 = max lots per exec step

    // Validator receives current context → false = discard signal
    // Captured by value (no dangling refs) — called at execution time
    std::function<bool(StrategyContext&)> validator;
};

// Helper to create common meta types
inline SignalMeta staticMeta(int batchLots=0) {
    return {true, false, batchLots, nullptr};
}
inline SignalMeta staticExclusive(std::function<bool(StrategyContext&)> v,
                                   int batchLots=0) {
    return {true, true, batchLots, std::move(v)};
}
inline SignalMeta dynamicMeta(int batchLots=20) {
    return {false, false, batchLots, nullptr};
}
inline SignalMeta dynamicExclusive(std::function<bool(StrategyContext&)> v,
                                   int batchLots=20) {
    return {false, true, batchLots, std::move(v)};
}

// =============================================================================
class ISignalBlock {
public:
    virtual ~ISignalBlock() = default;
    virtual int  strategyId() const = 0;
    virtual void readParams(StrategyBase&)  {}
    virtual void onSetup(StrategyContext&)  {}

    // ── Frontend MODIFY (two-stage, mirrors SampleClearingAlgo) ─────────────
    // stageModifiedParams: called SYNCHRONOUSLY inside onCMDModifyStrategy's
    // callback, while the incoming params object is still guaranteed valid.
    // Must copy every field's VALUE out into a staging copy — never retain
    // any pointer into the incoming params past this call returns.
    virtual void stageModifiedParams(StrategyBase&) {}
    // applyStagedParams: called on the NEXT timer tick (trading thread), well
    // after the incoming params object may have been freed. Just assigns the
    // already-staged values into the live Params struct — cheap, safe, never
    // touches anything from the modify callback.
    virtual void applyStagedParams() {}

    virtual std::vector<std::pair<Signal,SignalMeta>>
    onTick(SIGNED_LONG sym, StrategyContext& ctx) { return {}; }

    virtual std::vector<std::pair<Signal,SignalMeta>>
    onCandle(int p, const Candle& c, StrategyContext& ctx) { return {}; }

    // ── Called every ~2s from StrategyBase::onTimerEvent(), independent of
    // market ticks ───────────────────────────────────────────────────────────
    // Default no-op: existing signal blocks (tick-only entry conditions) are
    // unaffected unless they override it. Added for entry logic that must
    // fire reliably at a scheduled wall-clock time even when no tick arrives
    // exactly then (e.g. GammaShorting_v3's tranche schedule) — onTick alone
    // can silently miss/delay a scheduled fire if ticks are sparse.
    virtual std::vector<std::pair<Signal,SignalMeta>>
    onTimer(StrategyContext& ctx) { return {}; }
};

// =============================================================================
class IHedgeBlock {
public:
    virtual ~IHedgeBlock() = default;
    virtual int  strategyId() const = 0;
    virtual void readParams(StrategyBase&)  {}
    virtual void onSetup(StrategyContext&)  {}

    virtual std::vector<std::pair<Signal,SignalMeta>>
    onTick(SIGNED_LONG sym, StrategyContext& ctx) { return {}; }

    // ── Called every ~2s from StrategyBase::onTimerEvent(), independent of
    // market ticks ───────────────────────────────────────────────────────────
    // Default no-op: existing hedge blocks are unaffected unless they
    // override it. Added so Greeks computation + frontend displayFields
    // push (see GammaShortHedge::onTick in hedge/GammaShorting_v1.h) can run
    // on a reliable cadence instead of only when a market tick happens to
    // land on a symbol this block cares about — tick-only meant the
    // frontend's delta/gamma/theta/pointsOut fields went stale (or looked
    // like they only ever update "when a hedge fires") whenever ticks were
    // sparse.
    virtual std::vector<std::pair<Signal,SignalMeta>>
    onTimer(StrategyContext& ctx) { return {}; }
};

// =============================================================================
class IExitBlock {
public:
    virtual ~IExitBlock() = default;
    virtual int  strategyId() const = 0;
    virtual void readParams(StrategyBase&)  {}
    virtual void onSetup(StrategyContext&)  {}

    virtual std::vector<std::pair<Signal,SignalMeta>>
    onTick(SIGNED_LONG sym, const std::vector<Position>& pos,
           StrategyContext& ctx) { return {}; }

    virtual std::vector<std::pair<Signal,SignalMeta>>
    onTimer(const std::vector<Position>& pos,
            StrategyContext& ctx) { return {}; }

    virtual std::vector<std::pair<Signal,SignalMeta>>
    onFill(const FillInfo& fi, const std::vector<Position>& pos,
           StrategyContext& ctx) { return {}; }
};

// =============================================================================
class IDecisionBlock {
public:
    virtual ~IDecisionBlock() = default;
    virtual int  strategyId() const = 0;
    virtual void readParams(StrategyBase&)  {}
    virtual void onSetup(StrategyContext&)  {}

    // STATIC: freeze order structure at signal time
    // Return empty to reject the signal (won't be queued)
    virtual std::vector<OrderReq>
    onSignal(const Signal& sig, const std::vector<Position>& pos,
             StrategyContext& ctx) { return {}; }

    // DYNAMIC: compute orders from current PM at execution time
    // Called repeatedly per batch until returns empty → signal done
    virtual std::vector<OrderReq>
    onExecute(const Signal& sig, const std::vector<Position>& pos,
              StrategyContext& ctx) { return {}; }
};