# StrategyEngine

A C++ options/derivatives **strategy engine** that plugs into the muTrade
platform. It provides a small, block-based framework on top of the platform's
`SGContext` callbacks so a trading strategy is expressed as a handful of
focused pieces — *when to enter*, *what orders to place*, *how to hedge*, and
*when to exit* — instead of one monolithic algo.

This document is meant to be **read start to finish** by anyone (human or
agent) who needs to write a new strategy, modify an existing one, or use the
offline test harness. It is deliberately thorough — the "Gotchas" section at
the end in particular encodes hard-won debugging knowledge that isn't
discoverable just by reading the code.

The engine currently ships a family of short-gamma straddle/strangle variants
(**GammaShorting v1–v5**) and an IV-**Skew** mean-reversion strategy.

**Two companion LaTeX documents** go deeper than this file, with diagrams:
`Unified_Execution_Layer.tex` (architecture/block reference — the "how it
works" doc) and `Dev_Guide.tex` (task playbook — checklists, a debugging
table keyed off real symptoms, and a full command reference — the "what to
do" doc).

---

## 1. Architecture

A strategy is assembled from four kinds of **blocks**, all defined in
[`includes/IBlock.h`](includes/IBlock.h):

| Block | Interface | Job | Produces |
|---|---|---|---|
| **Signal** | `ISignalBlock` | Detect *when* entry conditions are met | `Signal` (e.g. `ENTER_STRADDLE`) |
| **Hedge** | `IHedgeBlock` | Ongoing delta management | hedge `Signal`s (`FORWARD_HEDGE`/`REVERSE_HEDGE`) |
| **Decision** | `IDecisionBlock` | Turn a signal into concrete orders | `OrderReq`s |
| **Exit** | `IExitBlock` | Decide *when* to close, and log everything | exit `Signal`s + trade/position logs |

Everything runs through **`StrategyBase`**
([`includes/StrategyBase.h`](includes/StrategyBase.h)) — the engine core that
owns the position manager, order engine, market-data cache, holiday calendar,
frontend-param handling, and the muTrade callbacks (`onTimerEvent`,
`onMarketDataEvent`, `onCMDModifyStrategy`, `onFilled`/`onPartialFill`/
`onCanceled`).

Blocks never touch `StrategyBase` directly — they use **`StrategyContext`
(`ctx`)**, a thin wrapper `StrategyBase` hands to each block call. See
[§3](#3-strategycontext--everything-a-block-can-do) for its full method
surface.

### Signal flow (per market-data tick / 20ms timer)

```
signal.onTick()   \
hedge.onTick()      >--> priority queue (Signal)  --> decision.onSignal()/onExecute() --> OrderEngine::place()
exit.onTick()      /              |                            (OrderReq)                    (live orders)
  onTimer/onFill                  v
                          sorted by SignalMeta.priority
                          (EXIT=50 > HEDGE=100... see below)
```

A `Signal` carries a `SignalMeta` (`includes/IBlock.h`) describing how it is
executed:

```cpp
struct SignalMeta {
    bool isStatic    = true;   // false = DYNAMIC
    bool isExclusive = false;  // true  = re-validate before executing
    int  batchLots   = 0;      // 0 = no cap; >0 = max lots per exec step
    std::function<bool(StrategyContext&)> validator;  // isExclusive only
};
staticMeta(batchLots=0)                    // STATIC, no cap
staticExclusive(validatorFn, batchLots=0)  // STATIC, re-validated
dynamicMeta(batchLots=20)                  // DYNAMIC
dynamicExclusive(validatorFn, batchLots=20)
```

- **STATIC** (`isStatic=true`): the decision block's `onSignal(sig, pos, ctx)`
  fires **once**, at signal time, and freezes the order structure. Used for
  hedge orders and anything where "what to place" is fully determined the
  instant the signal fires.
- **DYNAMIC** (`isStatic=false`): the decision block's `onExecute(sig, pos,
  ctx)` is called **repeatedly**, once per execution batch, until it returns
  an empty vector (signal done). Each call recomputes orders fresh from the
  *current* `PositionManager` state — this is what lets `entrySliceLots`/
  `batchLots` slice a large target quantity into several batches over time.
  Used for `ENTER_STRADDLE` (trackTarget entries) and squareoff (ratio
  unwind, remainder dump).

Signal priorities (`includes/Signals.h`) — **higher processed first**:

```cpp
SIG_PRIORITY_HEDGE  = 100   // before entry
SIG_PRIORITY_EXIT   = 50    // ahead of entry, behind hedge
SIG_PRIORITY_ENTRY  = 10
SIG_PRIORITY_INFO   = 0     // never generates orders
```

### One signal active per strategy at a time

`StrategySignalQueue` (`includes/SignalQueue.h`) processes **one signal
serially** per `strategyId` — a new signal can't jump the queue ahead of one
still executing. `ordersPending()` blocks further dynamic execution while any
order handle for that strategy is unconfirmed. A watchdog
(`StrategyBase::_purgeStaleHandles`, `kIocStaleMs=5000`) force-clears any
handle that's been pending >5s with no fill/cancel confirmation, so a single
lost confirmation can't wedge the queue forever — this only force-clears
**non-resting** handles (an IOC/market order really should resolve near-
instantly); genuinely resting DAY orders are excluded since they're *meant*
to sit for a long time.

---

## 2. Directory layout

```
StrategyEngine/
├── externalInterface.cpp        muTrade entry point — wires blocks together for the ACTIVE strategy
├── signal/    <Strategy>.h       ISignalBlock   implementations (entry detection)
├── hedge/     <Strategy>.h       IHedgeBlock    implementations
├── decision/  <Strategy>.h       IDecisionBlock implementations (order generation / squareoff)
├── exit/      <Strategy>.h       IExitBlock     implementations (stop-loss / EOD / trade+position log)
├── strategies/<Strategy>/
│   ├── frontend_params.h         X-macro param list -> Params struct + readParams()
│   └── id.h                      unique strategy id (+ instance-id scheme, if multi-instance)
├── includes/                     framework headers (see below)
├── Params/    params_*.txt       human-readable frontend param SCHEMAS
├── P_outs/    p_*.txt            hex-encoded frontend blobs (generated from Params/)
├── build_deploy.py               select-strategy -> build -> version -> deploy helper
├── param.py                      regenerate P_outs/p_<n>.txt from Params/params_<n>.txt
├── tools/                        one-off generator scripts (e.g. gen_gs5_params.py)
└── Test_Engine/                  offline test harness — runs the REAL blocks (see §10)
```

Key framework headers in [`includes/`](includes/):

| Header | What it is |
|---|---|
| `StrategyEngine.h` | **Umbrella header** — `#include "../includes/StrategyEngine.h"` pulls in `StrategyBase.h` + `IBlock.h` + `PositionLogger.h` + `PositionStateLog.h` + `ExpiryUtil.h` + `IVCurve.h` in one line, instead of hand-picking headers. Optional — existing strategy files still include individually; new ones can use either style. |
| `StrategyBase.h` | The engine (largest file). `StrategyBase`, `StrategyContext`, `OrderEngine::place`, `TradingCalendar` wiring. |
| `IBlock.h` | The four block interfaces + `SignalMeta`. |
| `OrderReq.h` | `OrderReq`, `Position`, `FillInfo`, `StrikePair`, `Candle`, `BurstResult`. No muTrade dependency. |
| `Signals.h` | `SignalType` enum, `SIG_PRIORITY_*`, `Signal` struct. |
| `PositionManager.h` | Tracks net qty/avg price per (strategyId, symbol); fill/partial/cancel bookkeeping. |
| `SignalQueue.h` | Per-strategy serial signal execution, stale-handle watchdog. |
| `InternalNetter.h` | Nets cross-strategy same-symbol orders before they reach the market. |
| `PositionLogger.h` | `LogTree` namespace (structured log-dir tree) + `PositionLogger` class (params+position text file). |
| `PositionStateLog.h` | Overnight position persistence/recovery (used by Skew). |
| `TradingCalender.h` | `TradingCalendar` class — trading-day-aware (weekend+holiday-excluding) DTE math. |
| `ExpiryUtil.h` | Current monthly expiry (last **Tuesday**) computation. |
| `OrderSnapshot.h` | Order-time greeks/spot snapshot, read back at fill time for the trade log. |
| `GreeksComp.h` / `PortfolioGreeks.h` | Pure Black-Scholes math (`bsmGreeks`, `impliedVol`) and `netGreeks()` over a leg list. No muTrade dependency — this is why `Test_Engine` can reuse it unmodified. |
| `CircularOrderPool.h` | Pre-allocated, reusable `OrderWrapper` pools (see §4). |
| `ExitHelpers.h` | `ExitHelpers::` namespace — `totalPnl`, `wallClockNow`, `snapshotOrderNow`, `liveSnapshot`, `makeExit`. The exit-block mechanics shared across every strategy's exit block (see §7); include this alongside `StrategyEngine.h` in a new exit block. |

---

## 3. `StrategyContext` — everything a block can do

`ctx` is a thin forwarding wrapper (`StrategyBase.h:1572`) — every method just
calls through to `StrategyBase`/`PositionManager`. Grouped by purpose:

**Market data**
```cpp
double ltp(sym), bid(sym), ask(sym), mid(sym);          // rupees
SIGNED_LONG getLTP(sym), getBid(sym), getAsk(sym);       // paise
double spotFromFutures(futSym);
double spotFromParity(ceSym, peSym, K, r, T);            // put-call parity spot
```

**Symbol/contract metadata**
```cpp
double strikeOf(sym); std::string expOf(sym);
double dteYearsOf(sym);            // trading-day-aware years to expiry (see §9)
std::string instrumentNameOf(sym); // e.g. "NIFTY" (underlying, parsed off the symbol's own static data)
std::string optionRightOf(sym);    // "CE" / "PE" / ""
SIGNED_LONG subscribeInstrument(const std::string& s);
SIGNED_LONG subscribeInstrument(SIGNED_LONG s);
void subscribeOptionRange(underlying, anchorSym, atmStrike, range, step, StrikeCB cb);
```

**Greeks**
```cpp
double impliedVol(px, S, K, T, r, isCall, seed=0.20);
BSMGreeks computeGreeks(S, K, T, r, iv, isCall);
PortfolioGreeks netGreeks(const std::vector<OptionLeg>& legs);  // {D, G, Thet, V, x}
```

**Order pools** (must be pre-built, typically in `onSetup`, before any order
into that pool/symbol/side can be placed — see §4)
```cpp
void buildOrderPool      (sid, sym, isBuy, depth=50);  // LIMIT + IOC (marketable-at-touch)
void buildOrderPoolDay   (sid, sym, isBuy, depth=50);  // LIMIT + DAY (rests in the book)
void buildOrderPoolMarket(sid, sym, isBuy, depth=50);  // MARKET + IOC (sweeps the book)
void buildBurstPool      (sid, s1, b1, s2, b2, depth=50);        // 2-leg atomic combo
void buildBurstPool3     (sid, s1, b1, s2, b2, s3, b3, depth=50); // 3-leg atomic combo
```

**Live order control** (for a resting/pending order already in flight)
```cpp
void reducePending(sid, sym, byQty);          // walks every pending handle, cancels/shrinks
void reducePendingResting(sid, sym, byQty);   // RESTING-only — won't touch a market catch-up in flight
void repriceResting(sid, sym, newPxRupees);   // replaceOrder on a live resting order
void sendAggressive(sid, sym, isBuy, qty, tag); // fire a true MARKET+IOC order right now
```

**Position / pending queries**
```cpp
SIGNED_LONG netQty(sid, sym);
std::vector<Position> positions(sid);
bool hasPending(sid, sym);  bool hasPending(sym);       // per-strategy vs symbol-wide
bool hasRestingPending(sid, sym);                        // true only for a genuinely RESTING order
bool hasAnyPending(sid);
SIGNED_LONG pendingQty(sid, sym), pendingQtyResting(sid, sym), pendingQtyMarket(sid, sym);
void injectPosition(sid, sym, qty, avgPxRupees);         // RESTART RECOVERY ONLY — seed the PositionManager directly
```

> `injectPosition` bypasses fill tracking to seed the `PositionManager`
> straight from a persisted qty/avgPx. A fresh process starts every symbol
> at `netQty=0` regardless of what a strategy's recovery file says, so
> without calling this before the first tick, `ctx.positions()` reports
> "flat" even on a genuinely open overnight position — this is exactly the
> bug that used to make Skew abandon a recovered position (see §11).

**Time**
```cpp
int64_t nowMs();                      // steady_clock — for cooldowns/throttles, NOT wall-clock
bool pastTime(hour, min);             // true once wall-clock local time has passed hour:min
bool timeReached(hour, min);          // same check, used for EOD-style gates
```

**Snapshot / log**
```cpp
void snapshotOrder(sid, spot, delta, gamma, theta, po, signalName); // freeze a greeks snapshot NOW
const OrderSnapshot& lastOrderSnapshot(sid);   // read back the frozen snapshot at fill time
void log(const std::string& msg);              // -> StrategyBase::log() -> stderr (stamped in Test_Engine)
```

**Candles/indicators** — `lastCandle`, `candleReady`, `candleCount`,
`candlesReady`, `candleLatest`, `candleAgo`, `candleHistory`, `trackEMA/SMA/BB`,
`ema/sma/bbUpper/bbLower/bbMid`, `indicatorReady`, `warmupIndicators` — for
candle-based strategies (`ISignalBlock::onCandle`). None of the shipped
GammaShorting/Skew strategies use these; there is no in-tree example
strategy calling them right now.

---

## 4. Order placement: pools, `OrderReq` flags, and combos

Every order goes through a **pre-built pool** — you cannot place an order
against a `(strategyId, symbol, side)` combination that hasn't had a matching
`buildOrderPool*` call, almost always in `onSetup`'s `subscribeOptionRange`
callback. Pools are cheap, reusable `OrderWrapper` objects
(`CircularOrderPool.h`) — building one just pre-allocates `depth` of them; it
sends nothing.

`OrderReq` (`includes/OrderReq.h`) is what signal/decision/exit/hedge blocks
return; `OrderEngine::place` resolves it to a concrete pool + wrapper:

```cpp
struct OrderReq {
    int         strategyId;
    SIGNED_LONG symbol;
    int         lotMultiple;  // +N buy N lots, -N sell N lots
    SIGNED_LONG exactQty;     // >0 overrides lotMultiple (squareoff / trackTarget)
    SIGNED_LONG limitPx;      // paise; 0 = auto bid/ask
    bool        waitForFill;  // false = always place (hedge default)
    std::string tag;          // shows up in the trade log; leg-sync/logic often keys off this
    int         priority;
    bool        trackTarget;  // see below
    bool        restingDay;   // -> buildOrderPoolDay's pool (LIMIT+DAY)
    bool        marketOrder;  // -> buildOrderPoolMarket's pool (MARKET+IOC), mutually exclusive w/ restingDay
};
```

Three order-type buckets, selected purely by which flag is set (neither set =
default):

| Flags | Pool used | Behavior |
|---|---|---|
| neither | `buildOrderPool` | **LIMIT + IOC** — marketable-limit at the current touch price; unfilled remainder cancels immediately. The default for everything: hedge legs, squareoff legs, one entry-leg role in v1-v4. |
| `restingDay=true` | `buildOrderPoolDay` | **LIMIT + DAY** — sits in the book at `limitPx` instead of cancelling. Used by V5's passive ask-role entry leg (repriced every tick via `ctx.repriceResting`). |
| `marketOrder=true` | `buildOrderPoolMarket` | **true MARKET + IOC** — no price ceiling/floor, sweeps the book for the full qty right now. Used almost exclusively by `sendAggressive`'s leg-sync catch-up, where guaranteeing the fill matters more than price. |

`trackTarget=true` tells `StrategyBase` to treat `exactQty` as a **target**,
not a one-shot amount: it computes `remaining = exactQty - |netQty|` fresh
each batch and caps the placed qty to `min(batchLots*lotSize, remaining)`,
recursing (via the DYNAMIC `onExecute` re-invocation) until `remaining==0`.
Used for entry orders; leave `false` for squareoff/hedge (those are already
expressed as the delta to apply, not a target).

### Combo orders (2 or 3 legs in one atomic `newOrder()` call)

If — and only if — `buildBurstPool`/`buildBurstPool3` was pre-built for the
**exact** `(strategyId, sym1, buy1, sym2, buy2[, sym3, buy3])` tuple a batch
of consecutive `OrderReq`s resolves to, `OrderEngine::place`
(`StrategyBase.h`, the combo-check ladder before the plain-burst fallback)
sends them as **one wrapper, one `newOrder()` call** instead of separate
single-leg sends. This is what Skew uses for its 50CE/W1CE/W2CE entry
(`signal/Skew.h` pre-builds the 3-leg pool). **G5/G6 never call
`buildBurstPool*`** — their entry legs are always two independent
single-leg sends (`sendBurst`, not a true combo), which is *why* they need
`_syncLegRace` at all: a combo wrapper doesn't make legs fill together
either (each leg still confirms independently once resting), but at least
Skew's *submission* is atomic. Don't add leg-sync logic assuming a combo
buys you fill-atomicity — it doesn't, for either path.

---

## 5. Strategies shipped

### GammaShorting v1–v5 (short straddle/strangle)

Short-gamma income strategies. **Zone-based entry**: at entry time find the
two strikes bracketing spot, split the gap into quarters, and sell a straddle
at `K_low` / a strangle across `K_low`+`K_high` / a straddle at `K_high`
depending on where spot sits. Spot is derived via put-call parity — no
separate futures subscription needed for pricing. Delta drift is managed by
forward hedges (`FORWARD_HEDGE`/`REVERSE_HEDGE`, synthetic-forward CE+PE at
the current ATM strike). Exit on EOD, stop-loss, or time-value
(`TV < theta/10` on expiry day, DTE<1).

The variants differ mainly in **how each entry leg gets filled**:

- **v1–v4** — progressively refined entry/hedge/exit logic (v1 is the base;
  near-identical exit-block structure across all four).
- **v5** — spread-ratio ask/bid entry: the costlier-to-cross leg rests at the
  ask (DAY, repriced every tick via `askBidSpreadPct` — "chasing"), the cheaper
  leg is withheld and crossed at MARKET the instant the resting leg records any
  fill (`_syncLegRace` in `exit/GammaShorting_v5.h` — **whitelisted** to only
  fire on `entry_ce`/`entry_pe` tags, never on hedge or squareoff fills — see
  Gotchas). Decision publishes the resolved per-leg target via
  `_sig.setEntryTargetQty(...)`; once a leg's `|netQty|` reaches that target,
  `_chaseRestingPrice` **force-cancels** any still-resting qty instead of
  repricing it forever (fixes an orphaned-order double-fill risk — see §11).
  Exit supports a **ratio squareoff** (freezes small:big leg
  identity + `k=ceil(bigLots/smallLots)` on the first exit batch, unwinds
  `1:k` per batch, dumps the remainder once a full ratio batch can't be
  sustained). V5 also supports **multiple concurrent instances** in one
  process — see §6.

### Skew (IV skew mean-reversion)

Trades the **volatility skew**: selects three CALL legs — the 50Δ ATM and two
~25Δ wings (W1/W2) — and goes short-50/long-25 (`SELL_SKEW`) when the 50Δ IV
is rich vs the wings, or the mirror (`BUY_SKEW`) when cheap, judged against a
historical mean±std curve. Exits via `SKEW_REVERT` (IV reverts to the
entry-frozen mean — cyclic, can re-enter) or `EXIT_EOD` (terminal — manual
squareoff or expiry day). Only strategy with no hedge block (delta isn't
actively managed) and a **3-leg, calls-only** position — its trade-log schema
differs from GS1-5 (no delta/gamma/theta columns; has skew/IV columns instead
— see §7).

- **Fixed mean/std per run**: the `(dte, atmIVPercent)` coordinates used to
  look up the historical mean/std curve are **frozen** on the first computable
  tick of each run and reused until the book next goes flat (a new entry then
  re-picks them). Without this, mean/std silently drifted every tick as live
  ATM IV moved. The observed skew still updates live and is compared against
  the now-fixed band.
- **Multi-day hold + restart recovery**: the position is recovered from a
  single `<base>/Skew/<instanceId>/position.txt` (position table + META block:
  leg mapping / entry-frozen mean / PnL accumulators), loaded in `onSetup` via
  `_loadState` (signal) / `_recoverPnlState` (exit) **before any tick**.
  Recovery **seeds the `PositionManager` itself** via `ctx.injectPosition(...)`
  for each recovered leg — restoring only internal state left the PM at
  `netQty=0`, so `onTick` saw a false "flat" and wiped the position (see §11).
  `position.txt` is written in place and **never renamed** on exit.
- **Logging**: three flat files in `<base>/Skew/<instanceId>/` — `position.txt`
  (overall run position, above), `trades.csv` (every fill ever, append-only,
  with a leading `date` column), and `Skew_logger.csv` (rolling
  `date,timestamp,obs,iv50,iv25interp,mean,std`, appended ≤ once/0.5s). All of
  Skew's `ctx.log()`/`sb.log()` diagnostic calls are commented out — it is
  file-log-only. See §7.

`strategies/_Template/` + `signal|decision|exit/_Template.h` are the starting
scaffold for a brand-new strategy; `strategies/GammaShorting/` (id=1, no
version suffix) is legacy/experimental and not deployed.

---

## 6. Writing a new strategy, step by step

Use `strategies/_Template/` as your starting point; the concrete example
below mirrors what GS1-V5 actually do.

### 6.1 `strategies/MyStrat/id.h`

```cpp
#pragma once
constexpr int MY_STRAT_ID = 11;   // must be globally unique — check every strategies/*/id.h first
```

Current ids in use: `GammaShorting`=1, `Skew`=3, `GammaShorting_v1..v5`=4..8,
`GammaShorting_V5_stocks`=10 (2 and 9 are free — previously `TrendStrategy`
and `GammaShorting_v6`, both since removed). GS5 also reserves 80+ for its
multi-instance extension (see §6.7) — pick a fresh id outside both ranges.

### 6.2 `strategies/MyStrat/frontend_params.h`

One X-macro list is the single source of truth for both the C++ `Params`
struct and the frontend key names:

```cpp
#pragma once
#include "apiDataTypes.h"
#include "../../includes/StrategyBase.h"
#include "id.h"

#define MY_PARAM_LIST(F)                                            \
    F(SIGNED_LONG, symbolIdCE,   0)                                 \
    F(SIGNED_LONG, symbolIdPE,   0)                                 \
    F(SIGNED_LONG, qty,          65)                                \
    F(SIGNED_LONG, lotSize,      65)                                \
    F(SIGNED_LONG, exitHour,     15)                                \
    F(SIGNED_LONG, exitMin,      20)

// Self-descriptive checkbox key — read WITHOUT the strategy-name suffix.
#define MY_PARAM_LIST_NOSUFFIX(F)                                    \
    F(SIGNED_LONG, squareoffMyStrat, 0)

#define MY_STRATEGY_NAME "MyStrat"

namespace MYS {
struct Params {
#define F(type, name, def) type name = def;
    MY_PARAM_LIST(F)
    MY_PARAM_LIST_NOSUFFIX(F)
#undef F
    API2::AccountDetail account;
};

inline void readParams(StrategyBase& sb, Params& p) {
#define F(type, name, def) sb.readParam(#name "" MY_STRATEGY_NAME, p.name);
    MY_PARAM_LIST(F)
#undef F
#define F(type, name, def) sb.readParam(#name, p.name);
    MY_PARAM_LIST_NOSUFFIX(F)
#undef F
    sb.readParam("Acc Detail 1", p.account);
}
} // namespace MYS
```

Frontend keys are `fieldName + STRATEGY_NAME` (e.g. `qtyMyStrat`) except the
`_NOSUFFIX` list, read verbatim. **Checkbox fields must be C++ `bool`** if the
frontend schema type is `BOOL` — the platform's `getValue()` does a strict
type match; a mismatched C++ type silently keeps the field at its default
with no error.

### 6.3 `signal/MyStrat.h` — `ISignalBlock`

`#include "../includes/StrategyEngine.h"` instead of hand-picking
`StrategyBase.h`/`IBlock.h`/etc. individually — one line, same result (see
§2's header table). Existing strategies aren't required to switch to this;
it's just less typing for a new one.

```cpp
class MyStratSignal : public ISignalBlock {
public:
    int strategyId() const override { return MY_STRAT_ID; }

    void readParams(StrategyBase& sb) override {
        MYS::readParams(sb, _p);
        if (!_p.symbolIdCE || !_p.symbolIdPE) sb.failInit("MyStrat: symbols not set");
    }

    void onSetup(StrategyContext& ctx) override {
        std::string underlying = ctx.instrumentNameOf(_p.symbolIdCE);
        double atm = ctx.strikeOf(_p.symbolIdCE);
        ctx.subscribeOptionRange(underlying, _p.symbolIdCE, atm, /*range*/10, /*step*/50,
            [this, &ctx](double K, SIGNED_LONG ce, SIGNED_LONG pe) {
                _chain[K] = {ce, pe};
                ctx.buildOrderPool(MY_STRAT_ID, ce, false);   // sell
                ctx.buildOrderPool(MY_STRAT_ID, ce, true);    // buy (for exit/hedge)
                ctx.buildOrderPool(MY_STRAT_ID, pe, false);
                ctx.buildOrderPool(MY_STRAT_ID, pe, true);
            });
    }

    std::vector<std::pair<Signal,SignalMeta>>
    onTick(SIGNED_LONG sym, StrategyContext& ctx) override {
        if (_hasEntered) return {};
        if (ctx.netQty(MY_STRAT_ID, _p.symbolIdCE) != 0) return {};
        // ... your entry condition ...
        Signal sig; sig.type = SignalType::ENTER_STRADDLE; sig.strategyId = MY_STRAT_ID;
        sig.priority = SIG_PRIORITY_ENTRY;
        _hasEntered = true;
        return {{sig, dynamicMeta(/*batchLots*/20)}};   // DYNAMIC -> decision.onExecute()
    }

    const std::map<double,StrikePair>& chain() const { return _chain; }
    const MYS::Params& params() const { return _p; }

private:
    MYS::Params _p;
    bool _hasEntered = false;
    std::map<double,StrikePair> _chain;
};
```

### 6.4 `decision/MyStrat.h` — `IDecisionBlock`

```cpp
class MyStratDecision : public IDecisionBlock {
public:
    explicit MyStratDecision(MyStratSignal& sig) : _p(sig.params()), _sig(sig) {}
    int strategyId() const override { return MY_STRAT_ID; }

    // DYNAMIC signals (ENTER_STRADDLE used dynamicMeta above) come through HERE,
    // called repeatedly per batch until it returns empty.
    std::vector<OrderReq> onExecute(const Signal& sig, const std::vector<Position>& pos,
                                     StrategyContext& ctx) override {
        if (sig.type != SignalType::ENTER_STRADDLE) return {};
        double K = ctx.strikeOf(_p.symbolIdCE);
        auto it = _sig.chain().find(K);
        if (it == _sig.chain().end()) return {};
        OrderReq ce{MY_STRAT_ID, it->second.ceId, -1, _p.qty, 0, true, "entry_ce", SIG_PRIORITY_ENTRY, /*trackTarget*/true};
        OrderReq pe{MY_STRAT_ID, it->second.peId, -1, _p.qty, 0, true, "entry_pe", SIG_PRIORITY_ENTRY, /*trackTarget*/true};
        return {ce, pe};
    }
};
```

### 6.5 `exit/MyStrat.h` — `IExitBlock`

This is also where the trade/position log lives. **Copy the unified-logging
pattern from `exit/GammaShorting_v1.h` verbatim** (header with `row_type`,
throttled `TICK` rows in `onTimer`, `TRADE` rows in `onFill`) rather than
reinventing it — see §7 for the exact schema and why it looks the way it
does. `#include "../includes/ExitHelpers.h"` and use
`ExitHelpers::totalPnl/wallClockNow/snapshotOrderNow/liveSnapshot/makeExit`
for `_totalPnl`/`_wallClockNow`/`_snapshotNow`/`_liveSnapshot`/`_make` —
every shipped exit block's versions of these five are now thin one-line
wrappers around the shared implementation; don't hand-write a sixth copy.

```cpp
class MyStratExit : public IExitBlock {
public:
    explicit MyStratExit(const MyStratSignal& sig) : _p(sig.params()), _sig(sig) {}
    int strategyId() const override { return MY_STRAT_ID; }

    void onSetup(StrategyContext& ctx) override { /* nothing — logs open lazily, see below */ }

    void _ensureCycleLogs(StrategyContext& ctx) {
        if (_tradeCsv.is_open()) return;
        std::string dir = LogTree::entryDir("MYS");   // <base>/MYS/<date>/<time>/
        _tradeCsv.open(dir + "/trades.csv", std::ios::out | std::ios::trunc);
        _tradeCsv << "timestamp,strategy,row_type,sym,instrument,right,strike,spot,side,qty,price,tag,signal,"
                     "delta,gamma,theta,po,liveDelta,liveGamma,liveTheta,livePo,"
                     "realized,unrealized,cost,total,legs\n";
        _posLog.initAt(dir, "position.csv", "MYS");
    }

    std::vector<std::pair<Signal,SignalMeta>>
    onTimer(const std::vector<Position>& pos, StrategyContext& ctx) override {
        if (pos.empty()) return {};
        if (!ctx.timeReached((int)_p.exitHour, (int)_p.exitMin)) return {};
        Signal sig; sig.type = SignalType::EXIT_EOD; sig.strategyId = MY_STRAT_ID;
        sig.priority = SIG_PRIORITY_EXIT;
        return {{sig, dynamicMeta(20)}};
    }

    std::vector<std::pair<Signal,SignalMeta>>
    onFill(const FillInfo& fi, const std::vector<Position>& pos, StrategyContext& ctx) override {
        _ensureCycleLogs(ctx);
        // ... accumulate realized/cost, write a TRADE row ... (see exit/GammaShorting_v1.h)
        return {};
    }

private:
    const MYS::Params&  _p;
    const MyStratSignal& _sig;
    std::ofstream _tradeCsv;
    PositionLogger _posLog;
};
```

### 6.6 Wire it into `externalInterface.cpp`

Find the `getDriver()` function and add a new commented-out activation block,
following the exact shape of the existing ones:

```cpp
// ── MyStrat ──────────────────────────────────────────────────────────────
// auto* mysSignal = new MyStratSignal();
// sb->addSignal  (mysSignal);
// sb->addDecision(new MyStratDecision(*mysSignal));
// sb->addExit    (new MyStratExit    (*mysSignal));
// sb->setLotSize(MY_STRAT_ID, (int)mysSignal->params().lotSize);
```

`sb->addSignal/addHedge/addDecision/addExit` (`StrategyBase.h:85-104`) each
call `b->readParams(*this)` immediately, then register the block and
`_ensureQueue(strategyId())`. Wiring order between strategies doesn't matter
— but **within** one strategy, `readParams()` firing on `addSignal` must have
already populated `_p` before `addHedge`/`addDecision`/`addExit` read it via
`sig.params()`, so always `addSignal` first.

⚠️ **`build_deploy.py`'s toggle mechanism is line-based text matching, not a
parser** — see §8 and Gotchas. If you ever need a real loop instead of a flat
block (multi-instance pattern, §6.7), read that section before writing it, or
`build_deploy.py` will silently fail to disable your strategy when another
one is selected.

### 6.7 (Optional) Supporting multiple concurrent instances

If your strategy might need to run several independent copies in one process
(different symbols/accounts, same `.so`), don't hardcode the strategy id as a
macro used directly in the blocks. Instead:

1. Add a runtime `int strategyId` field to your `Params` struct (not part of
   the X-macro list — set explicitly, never frontend-read).
2. `readParams(sb, p, instance=1)` builds frontend keys with an instance
   suffix (`""` for instance 1 — back-compat with any already-deployed
   single-instance config — `"_2".."_N"` for the rest) and sets
   `p.strategyId` from an instance→id formula in `id.h`.
3. Replace every `MY_STRAT_ID` literal used *inside* the 4 block `.h` files
   with `_p.strategyId`.
4. Give the Signal block's constructor an `int instance=1` argument.
5. In `externalInterface.cpp`, wire a **real bounded loop** (not N hand-copied
   blocks) — but give the loop header and closing brace a trailing
   `// sb->mysSignal`-style marker comment so `build_deploy.py`'s toggle
   still recognizes and disables the whole region when a different strategy
   is selected (see Gotchas — this is not optional, skipping it leaks a
   stray empty loop into every future deploy).
6. Regenerate `Params/params_mystrat.txt` with one field-group per instance,
   separated by literal `SEPARATOR=1` lines (renders as visually distinct
   groups in the frontend), sequential `Order Mode N`/`Acc Detail N` numbers
   across the whole `[SYMBOL]` section.
7. Guard unconfigured instances: only **instance 1** should `sb.failInit(...)`
   on a missing required field (matches legacy single-instance behavior);
   instances 2+ with an unset symbol should just mark themselves inactive
   (a `bool _configured` flag checked at the top of `onSetup`/`onTick`) and
   no-op — never fail the *whole* engine over one unused instance slot.

`strategies/GammaShorting_v5/id.h`, `strategies/GammaShorting_v5/
frontend_params.h`, and `tools/gen_gs5_params.py` are the reference
implementation of this whole pattern — copy them rather than re-deriving it.

### 6.8 Frontend deployment

1. Write `Params/params_mystrat.txt` — INI-ish schema, two sections:
   ```
   [SYMBOL]
   symbolIdCEMyStrat=UINT64:O:1:symbolIdCEMyStrat
   Order Mode 1=UCHAR:0:0
   Acc Detail 1=ACCOUNT
   symbolIdPEMyStrat=UINT64:O:1:symbolIdPEMyStrat
   Order Mode 2=UCHAR:0:0
   Acc Detail 2=ACCOUNT

   [STRATEGY_PARAMS]
   qtyMyStrat=UINT64:SPINBOX:0:999999:65:Q:Quantity:0:0:0
   lotSizeMyStrat=UINT64:SPINBOX:0:99:65:0:SpinBox:0:0:0
   exitHourMyStrat=UINT64:SPINBOX:0:99:15:0:SpinBox:0:0:0
   exitMinMyStrat=UINT64:SPINBOX:0:99:20:0:SpinBox:0:0:0
   squareoffMyStrat=UINT64:SPINBOX:0:2:0:0:SpinBox:1:0:0

   [OTHER]
   ```
   `Order Mode N`/`Acc Detail N` numbers are **sequential across the whole
   file**, not reset per symbol group. Stacking two strategies' fields in one
   deployed blob works the same way — separate their `[SYMBOL]`/
   `[STRATEGY_PARAMS]` groups with a literal `SEPARATOR=1` line and keep
   numbering the `Order Mode`/`Acc Detail` fields on from where the previous
   strategy's left off.
2. `python3 param.py mystrat` — hex-dumps it into `P_outs/p_mystrat.txt`. You
   need to add your strategy to `param.py`'s `STRATS` dict first.
3. Add your strategy to `build_deploy.py`'s `STRATS` dict too (signal-var
   name, token, P_outs filename).
4. `python3 build_deploy.py mystrat` — splices the blob into
   `externalInterface.cpp`, uncomments only your activation block, builds,
   versions, copies the `.so` to the muTrade deploy dir. **This is a
   live-deploy action** — confirm before running it for real (there's a
   `--dry-run` flag that only shows a diff).

---

## 7. Logging & observability

### The unified trade log

Every GS1-6 exit block writes **one CSV per entry cycle**
(`LogTree::entryDir(strat)` → `<base>/<STRAT>/<date>/<time>/trades.csv`),
combining what used to be three separate things — fill events, live
mark-to-market greeks, and PnL — into one row schema:

```
timestamp,strategy,row_type,sym,instrument,right,strike,spot,side,qty,price,tag,signal,
delta,gamma,theta,po,liveDelta,liveGamma,liveTheta,livePo,
realized,unrealized,cost,total,legs
```

- **`row_type`**: `TRADE` (one row per fill) or `TICK` (periodic
  mark-to-market snapshot, throttled to **~1/min** — `onTimer` itself fires
  every ~20ms, so an unthrottled row-per-tick would flood the file).
- **`instrument`**: underlying name for the row's symbol
  (`ctx.instrumentNameOf`, e.g. `NIFTY`/`RELIANCE`), right after `sym`. On a
  `TICK` row (no single symbol) it's filled from the strategy's own
  `symbolIdCE` underlying so the column is never blank.
- **`delta/gamma/theta/po`**: the **frozen, signal-time** snapshot (via
  `OrderSnapshot`/`ctx.snapshotOrder`) — what justified the trade. Blank on
  `TICK` rows (no specific trade to justify).
- **`liveDelta/liveGamma/liveTheta/livePo`**: recomputed **fresh every row**
  from current market prices ("mark-to-market") — present on both `TRADE`
  and `TICK` rows.
- **`legs`**: every currently-open position (not just the one symbol a fill
  happens to involve), pipe-separated as `sym:RIGHT@strike:netQty@avgEntryPx`.
- **`realized/unrealized/cost/total`**: `total = realized + unrealized -
  cost`. `cost` is the STT/NSE-transaction/SEBI/GST/stamp-duty model,
  computed portfolio-wide (turnover-based, not per-symbol). The formula
  itself now lives **once**, in `includes/ExitHelpers.h`
  (`ExitHelpers::totalPnl`) — every exit block's `_totalPnl(pos, ctx)` is a
  one-line wrapper around it (GS1-6/V5_stocks call it with defaults; Skew
  passes `markToLtpFallback=true` for its mid-then-ltp-fallback behavior —
  see `ExitHelpers.h`'s own comment for why that matters). **New
  strategies should call `ExitHelpers::totalPnl(...)` rather than
  reinventing the formula.** `Test_Engine/tools/run.cpp`'s own harness
  summary is a separate, still-independent copy of the same formula (not
  touched by this — it's the harness's own cross-check, not part of any
  strategy's code), kept in sync by hand so the harness's printed total
  matches what the strategy itself believes its PnL to be.

  The onFill `[TRADE]`-row and onTimer `TICK`-row CSV-writing code still
  computes `unrealizedPnl`/`cost` inline rather than through
  `ExitHelpers::totalPnl` — those need the *intermediate* values as
  separate CSV columns, not just the final total, so they aren't (yet) a
  single shared call.

`ExitHelpers.h` also centralizes `_wallClockNow`, `_snapshotNow`,
`_liveSnapshot`, and `_make` (the exit-Signal constructor) — every exit
block's versions of these are now thin wrappers around
`ExitHelpers::wallClockNow/snapshotOrderNow/liveSnapshot/makeExit`. Copy
this pattern rather than hand-writing a new copy of any of them.

**Skew's logging differs in both schema and layout** (multi-day, 3-leg,
calls-only). Instead of a fresh per-cycle folder it keeps **three files flat
in one instance-level directory** (`<base>/Skew/<instanceId>/`):

- `position.txt` — the *overall* run position (params + position table + META
  block: leg mapping / entry-frozen mean / PnL accumulators). Rewritten in
  place on every tick/timer/fill; **never renamed** on exit; the ONE file
  loaded on restart for recovery.
- `trades.csv` — *every* fill this instance has ever made (opened once in
  **append** mode, never truncated). Schema is
  `date,timestamp,strategy,sym,instrument,right,strike,spot,side,qty,price,tag,signal,theta,obs,iv50,ivw1,ivw2,mean,std,realized,unrealized,cost,total,stale`
  (skew/IV columns instead of delta/gamma; leading `date` because it spans
  many days).
- `Skew_logger.csv` — rolling skew metric, appended ≤ once/0.5s:
  `date,timestamp,obs,iv50,iv25interp,mean,std`.

The old per-cycle `position.csv`, per-day `Skew_logger_<id>.csv`, and
per-trade `trade_skm_*.csv` dumps are gone. Don't force a new strategy's
schema/layout to match GS1-6's if its position shape is genuinely different —
just be explicit about it.

### `PositionLogger` / `LogTree`

Separate from the trade CSV: a small text file, **rewritten in full** on
every update (params block once at init, position table + net-PnL summary
refreshed on every fill *and* every timer tick — cheap since it's tiny, not
append-only).

```cpp
LogTree::entryDir(strat, subDir="")       // <base>/<strat>/[subDir/]<date>/<time>/  (per-cycle, mkdir -p'd)
LogTree::instanceDir(strat, instanceId)   // <base>/<strat>/<instanceId>/            (persists ACROSS cycles/days)
LogTree::dayDir(strat, subDir="")         // <base>/<strat>/[subDir/]<date>/         (per-day, rolls at midnight)
PositionLogger::init(shortName, instanceId="", dir=default)   // fresh timestamped file, or stable if instanceId given
PositionLogger::initAt(dir, filename, shortName)               // exact path (used inside an entryDir folder)
```

Use `instanceId` (both `LogTree::instanceDir` and `PositionLogger::init`'s
non-empty branch) for anything that must survive a restart with the *same*
file — Skew's overnight position recovery (all three of its files use
`instanceDir`). Use plain `entryDir`/`initAt` for same-day, one-shot intraday
strategies (GS1-6) where a fresh file per entry cycle is correct.

> `PositionLogger`'s "as of"/"updated" header timestamps are `HH:MM:SS.mmm`
> only (no date prefix), matching the timestamp format of every trade CSV.
> This is shared framework code — every strategy's position file uses it.

**V5/V5+ (multi-instance) sub-directories by runtime `strategyId`**:
`LogTree::entryDir("GS5", "id" + str(_p.strategyId))` — so concurrent
instances never race on the same file.

### `GS_LOG_TEST_MODE`

`LogTree::base()` returns a different root depending on a compile-time macro:
- **Live build** (macro undefined): `.../configs_bg/Logs`
- **`Test_Engine`** (`-DGS_LOG_TEST_MODE` in its `Makefile`): `.../configs_bg/Test`
  — a **sibling** folder, not nested inside `Logs`, so a recursive
  `find`/`grep` over live logs never picks up test output.

This exists because `Test_Engine` compiles the real, unmodified `exit/*.h`
files — without the split, a replay run would write straight into the same
directory live production reads from.

### The `::time(nullptr)` / `MockClock` trap

`Test_Engine/harness/MockClock.h` interposes the global `time()` symbol so
`pastTime()`/`timeReached()`/`dteYearsOf()` see the *simulated* session
clock, not real wall time — correct and necessary for those. But **every
simulated session starts at the same time-of-day** (e.g. 09:20:00), so
anything else that calls `::time(nullptr)` for "give me a unique-per-run
timestamp" (log folder naming, timestamped filenames) gets the *identical*
value on every separate run — collapsing every run of the same strategy on
the same day onto one shared file/folder, with each new run's
`std::ios::trunc` silently wiping the previous run's rows.

**Fix**: use `clock_gettime(CLOCK_REALTIME, &ts)` instead — confirmed *not*
interposed by `MockClock` (see its own header comment: "not time(), or we
would recurse"). `LogTree::entryDir` and `PositionLogger::init`'s
auto-timestamp branch already do this. **If you add any new "unique filename per run" logic
anywhere, use `clock_gettime(CLOCK_REALTIME,...)`, never `::time(nullptr)`,
or it will silently break the moment it's compiled into `Test_Engine`.**

---

## 8. Build & deploy (live)

Builds via [`install.sh`](../../install.sh) (repo root) into a shared object
the muTrade platform loads.

### `build_deploy.py` — select / build / version / deploy

```bash
python3 build_deploy.py 5        # GammaShorting v5
python3 build_deploy.py sk       # Skew
python3 build_deploy.py 1 --dry-run   # preview the diff, build/deploy nothing
```

Splices the chosen strategy's `P_outs/p_<n>.txt` frontend blob into
`externalInterface.cpp`, **uncomments only that strategy's activation
block** (commenting every other one), runs `install.sh`, renames the built
`.so` to `libSE_<strat>_v<version>.so` (auto-incrementing per-strategy
counter), copies it into the muTrade deploy dir, puts the filename on the
clipboard.

Toggle mechanism (`toggle_blocks()`/`_activation_var()`) is **pure line-based
text matching** — a line is an "activation line" for variable `V` if it
contains `V` as a substring **and** contains `"sb->"` or `"auto*"`/`"auto
*"`. This has real implications — see Gotchas.

> A compiled strategy loads its `.so` once at process start — after
> deploying, the running strategy process must be **restarted** to pick up
> new code.

### `param.py` — regenerate a frontend blob

```bash
python3 param.py 5     # Params/params_v5.txt -> P_outs/p_v5.txt
```

Copies `Params/params_<n>.txt` → `params.txt`, runs `paramBinaryConvert.sh`
(`xxd -i`), writes the `{ 0x.. }; params_txt_len = N;` blob to
`P_outs/p_<n>.txt`. Edit the human-readable schema, run this, then deploy.

---

## 9. Calendar-aware DTE

`ctx.dteYearsOf(sym)` (`StrategyBase.h`) — shared by every strategy —
computes T-in-years for Black-Scholes/greeks, and now **excludes weekends and
holidays**:

```cpp
double s = expiryTs - nowTs;                          // raw seconds remaining
long x = TradingCalendar::nonTradingDaysBetween(now, expiry); // weekends+holidays in that span
s -= x * 86400.0;                                       // drop their full 24h each
s -= floor(s/86400.0) * 63900;                           // (unchanged) strip nightly non-session hours/day
return s>0 ? s/8212500.0 : 0.0;                          // (unchanged) ÷ trading-seconds-per-year
```

`8212500 = 22500 (one 9:15-15:30 session, seconds) × 365`. The holiday list
loads **once**, lazily, on first call, from:

```
./configs_bg/Udit_logs/calender.csv
```

(relative path, resolved against the live process's working directory;
lowercase `Udit_logs`, and yes, "calender" — not a typo in this doc, that's
the actual on-disk spelling). Format: `announced_on,date,day,description`,
only the `date` column (2nd) is read. If the file can't be opened, the
holiday set is simply empty and `dteYearsOf` transparently degrades to
weekday-only counting — no crash, no hard failure.

`TradingCalendar` (`includes/TradingCalender.h`) is a small, standalone,
reusable class (`load`, `tradingDaysBetween`, `nonTradingDaysBetween`,
`isTradingDay`, `isHoliday`) — use it directly if you need calendar-aware day
math anywhere else.

---

## 10. Testing — `Test_Engine/`

Runs the **real, unmodified** `signal/decision/exit/hedge/<Strategy>.h`
against a mock `SGContext` (`Test_Engine/mock_api/sgContext.h`) — no vendor
SDK, no market hours, any time of day. This is the harness to use for
testing a strategy's actual trading logic — the strategy blocks are never
modified for testing, only what they call into is swapped out underneath them.

```bash
cd Test_Engine
make list                              # show registered strategies
make run S=gs5                         # replay configs/gs5.cfg, print trade log
make run S=gs5 A="--qty 650 --ticks 4000"   # override any config key
make replay S=gs5                      # generate synthetic data first, then replay off it
make fullday S=gs1                     # full 09:20->15:25 session at a real tick rate
make data G="--ticks 5000"             # generate data/{symbols,ticks}.csv via gen_ticks
```

Each run writes `out/<key>_<timestamp>/{trades.csv, positions.csv, tags.csv,
config.txt, debug.log}` — this is the **harness's own** blotter (drained
straight from the mock exchange's order log), separate from the strategy's
own unified trade log under `configs_bg/Test/<STRAT>/...` (§7). The harness's
`positions.csv`/terminal summary reports both `TOTAL (gross)` and `TOTAL
(net, matches strategy's own log)` — the latter applies the identical
cost formula the strategy itself uses, specifically so the two numbers
reconcile.

**Adding a strategy to the harness** (`Test_Engine/harness/Registry.h`):
1. `#include` its four block headers.
2. Add one entry to `registry()`: `{ "mystrat", "MyStrat", "My Strategy Label", MY_STRAT_ID, gsAnchors(), wireFour<MyStratSignal, MyStratHedge, MyStratDecision, MyStratExit> }` (use `wireThree<...>` if there's no hedge block, like Skew; use a custom anchor list if it's not a plain CE+PE pair).
3. Drop `configs/mystrat.cfg` next to the others — field names are the bare
   (unsuffixed) names from your `frontend_params.h`'s X-macro list; the
   runner appends the strategy suffix itself.

No change to `tools/run.cpp` needed for a new strategy.

Also present: `harness/MockClock.h` (simulated session clock, see the
`::time()` trap in §7), `harness/LogStamp.h` (stamps every `stderr` line with
`[realHH:MM:SS.uuuuuu | sim HH:MM:SS] ...`, redirecting into `debug.log`),
`tools/gen_ticks.cpp` (synthetic option-chain/spot generator — GBM spot path
by default, configurable spread/noise/liquidity).

---

## 11. Gotchas (read this before touching anything non-trivial)

- **`build_deploy.py`'s toggle is a naive line-scanner, not a parser.** A
  line is toggled if it contains a registered signal-var name (e.g.
  `"gs5Signal"`) **and** `"sb->"` or `"auto*"`. This has two sharp edges:
  (1) a documentation comment that happens to mention both substrings on one
  line gets toggled right along with real code — word your comments to avoid
  spelling them adjacently, or split across lines; (2) a real `for` loop's
  header/closing-brace contain neither by default and will **never** get
  disabled when another strategy is selected, unless you add a trailing
  marker comment (`// sb->gs5Signal`) to those two lines specifically (see
  §6.7). Always `python3 build_deploy.py <n> --dry-run` after touching
  `externalInterface.cpp` near an activation block to sanity-check the diff.

- **`_syncLegRace` (V5) must be a whitelist, not a blacklist.** It used to
  exclude specific tags; the ratio squareoff's `"squareoff"` tag was missing
  from that blacklist, so a fill mid-exit could trigger a leg-sync
  MARKET-buy that **re-opened** exactly the position being closed. A
  whitelist (only `entry_ce`/`entry_pe` may trigger it) makes the safe case
  the default — any new tag added later can't silently re-arm this.

- **Leg-sync should never fire on hedge fills.** Hedge legs are intentionally
  allowed to end up imbalanced/independent; forcing them into lockstep via
  leg-sync fights the hedge's own sizing logic.

- **The chase can orphan a resting order — cancel it once the leg is at target
  (V5/V5-stocks).** The leg-race sync fires a MARKET catch-up on the other leg
  and *tries* to cancel that leg's resting order first — but the cancel can
  fail (`Original Order's OrderStatus: 0`: the resting order isn't acked by the
  exchange yet), while the MARKET order fires anyway and fills the target,
  leaving a live never-cancelled resting order orphaned in the book. Repricing
  it forever (old `_chaseRestingPrice` behavior) keeps it fillable — a real
  double-fill risk. Fix: decision publishes the entry target via
  `_sig.setEntryTargetQty(totalQty)`; `_chaseRestingPrice` checks
  `|netQty(sym)| >= entryTargetQty()` and `reducePendingResting`-cancels the
  stray remainder instead of chasing. Don't recompute the target from a fresh
  live spot in exit — spot drift since entry would make it diverge from what
  decision actually targeted.

- **Restart recovery must seed the `PositionManager`, not just strategy state.**
  A fresh process starts every symbol at `netQty=0`. Restoring only a
  strategy's own internal state from its recovery file (leg mapping, frozen
  mean, PnL accumulators) leaves `ctx.positions()` reporting "flat", so a
  flat-detection branch (Skew's "position flat → reset for fresh selection")
  fires and wipes the recovered position. Recovery must also call
  `ctx.injectPosition(sid, sym, qty, avgPx)` for each recovered leg, **before
  any tick**, so the `PositionManager` reflects the real book (see §3, §5).

- **IOC vs MARKET are not interchangeable, and the choice is deliberate per
  call site.** Squareoff/hedge default to LIMIT+IOC (bounded worst-case
  price, unfilled remainder retried next batch — safe now that the stale-
  handle watchdog exists). Only `sendAggressive`'s leg-sync catch-up uses
  true MARKET+IOC, where "guarantee the fill right now" outweighs price risk.
  Don't "upgrade" a squareoff to MARKET without a specific reason — it
  reintroduces unbounded execution-price risk that IOC-at-touch avoids.

- **A combo pool (`buildBurstPool*`) does not make legs fill atomically.**
  It only atomically *submits* — once resting, legs can still fill
  independently, same as separate wrappers. Don't assume combo-order strategies
  are exempt from needing their own leg-sync/parity logic if they ever go
  resting.

- **`Test_Engine` and the live build share every header verbatim.** Any bug
  fix or behavior change to `includes/*.h` or a strategy block applies to
  both automatically — this is intentional (that's what makes `Test_Engine`
  trustworthy), but it also means a `Test_Engine`-only workaround belongs
  behind `#ifdef GS_LOG_TEST_MODE` (or an equivalent macro), never as an
  unconditional change to shared code.

- **`::time(nullptr)` inside anything compiled into `Test_Engine` returns
  simulated time, not wall-clock.** See §7. Use `clock_gettime(CLOCK_REALTIME,
  ...)` for anything that needs genuine per-run uniqueness.

- **`Position` doesn't carry strike/right/isCall** — only `sym, netQty,
  avgEntryPx, pendingQty`. Every exit block reconstructs option legs (for
  greeks) by walking the signal block's `chain()` map and matching
  `ctx.netQty(sid, ceId/peId)`, not by iterating `pos` directly. `pos` is
  fine for qty/PnL math; use the chain for anything needing strike/right.

- **Checkbox frontend fields need `bool` in C++, not `int`.** The platform's
  `getValue()` requires an exact type match; a silently-defaulted field with
  no error is a very confusing bug to chase down.

- **Two-stage MODIFY (`stageModifiedParams`/`applyStagedParams`)** exists to
  avoid a use-after-free: the incoming params object from
  `onCMDModifyStrategy` is only valid inside that synchronous callback.
  `stageModifiedParams` must copy every field's *value* out immediately;
  never retain a pointer/reference into the incoming object past that call.
  `applyStagedParams` runs later, on the next timer tick, and only ever
  touches the already-staged copy.

- **`LogTree::base()` (`includes/PositionLogger.h`) hardcodes an absolute
  path** (`/home/utrade/Utrade/muTrade_3.0_Linux_Converge/configs_bg/
  Logs`, both the live and `GS_LOG_TEST_MODE` variants), and the
  top-level `CMakeLists.txt` hardcodes `Boost_INCLUDE_PATH` too (a
  commented-out alternate path next to it is evidence this has already
  broken once moving between machines). Every strategy's logging depends
  on the former; the build depends on the latter. Cloning this repo onto a
  different machine — including just running `Test_Engine`, which is
  otherwise fully vendor-SDK-free — will not work until both are pointed
  at paths that exist there. Neither is currently configurable via an env
  var or CMake cache variable.
