# StrategyEngine2 New Strategy Development Guide

This guide explains how to create, build, validate, and deploy a strategy with
`StrategyEngine2`. It is written against the interfaces currently present in
this repository. It includes a complete `DummyEngineBuy` example and an
end-to-end walkthrough of the existing `GammaShorting_v1` strategy.

> Trading safety: compile and test a new strategy with the offline harness and
> a non-production environment before loading it into a live process. A valid
> `.so` proves only that the code compiled and linked; it does not prove that
> the order logic, quantities, risk controls, or runtime configuration are
> correct.

## 1. Important repository facts

Read these points before copying any existing file:

1. `src/DummyBuy` is a standalone, legacy-style `API2::SGContext` strategy.
   It owns an `OrderWrapper` directly and implements platform callbacks itself.
   A `StrategyEngine2` strategy normally does not do that. It implements engine
   blocks and lets `StrategyBase` own callbacks, positions, queues, and order
   wrappers.
2. The live block API is defined in `../includes/IBlock.h`. Some files under
   `../signal/_Template.h`, `../decision/_Template.h`, `../exit/_Template.h`,
   and `../hedge/_Template.h` still demonstrate an older API. In particular,
   old methods such as `decide()`, `shouldExitOnTimer()`, and direct
   `std::vector<OrderReq>` returns from signal blocks do not match the current
   interfaces. Use this guide and `IBlock.h` as the source of truth.
3. The parent `src/CMakeLists.txt` currently has
   `add_subdirectory(StrategyEngine2)` commented out. Until it is enabled, the
   parent build does not create `bin/libStrategyEngine.so` for this engine.
4. `build_deploy.py` is not build-only. Without `--dry-run`, it edits
   `externalInterface.cpp`, builds, renames the module, copies it to the
   configured muTrade directory, and increments a version counter.
5. Strategy IDs currently used in this tree are `1`, `3`, `4` through `8`, and
   `10` through `13`. The dummy below uses `14`, but re-scan every `id.h` before
   using it in real work.

Useful ID check:

```bash
rg -n "constexpr int .*_ID" src/StrategyEngine2/strategies/*/id.h
```

## 2. Architecture and runtime flow

One `StrategyBase` object can host one or more strategies. Each strategy is
split into focused blocks:

| Block | Interface | Responsibility |
|---|---|---|
| Signal | `ISignalBlock` | Detect entry conditions and emit a `Signal` |
| Hedge | `IHedgeBlock` | Monitor risk and emit hedge signals; optional |
| Decision | `IDecisionBlock` | Convert signals into `OrderReq` objects |
| Exit | `IExitBlock` | Detect exit conditions, consume fills, and log state |

The main flow is:

```text
muTrade loads .so
  -> getFrontEndDesign() supplies the frontend schema
  -> getDriver(params) creates StrategyBase and registers blocks
  -> first timer callback calls every block's onSetup()
  -> market/timer callbacks ask blocks for (Signal, SignalMeta)
  -> per-strategy serial queue orders signals by priority
  -> IDecisionBlock creates OrderReq objects
  -> OrderEngine selects a pre-built order pool and sends orders
  -> fill/cancel/reject callbacks update PositionManager and the queue
  -> IExitBlock::onFill() receives fill details and current positions
```

The important separation is:

- A signal says what event occurred, such as `ENTER_STRADDLE` or `EXIT_EOD`.
- A decision says what order that event requires.
- `StrategyBase` owns order lifecycle and position accounting.
- A block should not create or manage `API2::COMMON::OrderWrapper` directly.

### 2.1 Static and dynamic signals

Every emitted signal is paired with `SignalMeta`:

| Helper | Meaning |
|---|---|
| `staticMeta()` | Build orders once with `onSignal()` |
| `staticExclusive(validator)` | Static signal, discarded if its validator is false before execution |
| `dynamicMeta(batchLots)` | Re-run `onExecute()` from current positions for each batch |
| `dynamicExclusive(validator, batchLots)` | Dynamic signal with a pre-execution validity check |

Use a static signal when its order structure must be frozen at signal time.
Use a dynamic signal for target building or square-off because the remaining
quantity must be recomputed after each fill or cancel.

The current priority constants are:

```cpp
SIG_PRIORITY_HEDGE = 100;
SIG_PRIORITY_EXIT  = 50;
SIG_PRIORITY_ENTRY = 10;
SIG_PRIORITY_INFO  = 0;
```

Higher values are handled first, subject to the rule that one active signal is
executed serially per strategy ID.

## 3. Files required for a new strategy

For a strategy named `DummyEngineBuy`, create or update these files:

```text
src/StrategyEngine2/
├── strategies/DummyEngineBuy/
│   ├── id.h
│   └── frontend_params.h
├── signal/DummyEngineBuy.h
├── hedge/DummyEngineBuy.h          optional; no-op in this example
├── decision/DummyEngineBuy.h
├── exit/DummyEngineBuy.h
├── Params/params_dummy_engine_buy.txt
├── P_outs/p_dummy_engine_buy.txt   generated, not handwritten
├── param.py                        add a strategy mapping
├── build_deploy.py                 add selection/version mapping
└── externalInterface.cpp           include and register the blocks
```

The framework itself normally needs no change. Add a new `SignalType` to
`../includes/Signals.h` only when none of the existing semantic signal types
fits. If a new enum is added, also update `signalName()`.

## 4. Complete dummy strategy

The dummy behavior is deliberately small but complete:

- Read one symbol, quantity, lot size, entry time, exit time, and account.
- Subscribe the symbol and build both buy and sell IOC order pools.
- At or after entry time, wait for a non-zero ask and emit one entry signal.
- Buy up to the configured target quantity in one-lot batches.
- At exit time, emit a dynamic exit signal and sell the actual open quantity.
- Log fills.
- Do no hedging.

`Quantity` is expressed in units, not lots, and must be an exact multiple of
`LotSize`.

### 4.1 `strategies/DummyEngineBuy/id.h`

```cpp
#pragma once

// Must be unique across every strategy registered in this StrategyBase.
constexpr int DUMMY_ENGINE_BUY_ID = 14;
```

### 4.2 `strategies/DummyEngineBuy/frontend_params.h`

The C++ keys must exactly match the labels in the frontend schema in section
4.7. `BOOL` frontend fields require C++ `bool`; numeric `UINT64` fields in this
repository are normally read into `SIGNED_LONG`.

```cpp
#pragma once

#include "apiDataTypes.h"
#include "../../includes/StrategyBase.h"

namespace DEB {

struct Params {
    SIGNED_LONG symbol    = 0;
    SIGNED_LONG quantity  = 0;
    SIGNED_LONG lotSize   = 1;
    SIGNED_LONG entryHour = 9;
    SIGNED_LONG entryMin  = 20;
    SIGNED_LONG exitHour  = 15;
    SIGNED_LONG exitMin   = 20;
    API2::AccountDetail account;
};

inline void readParams(StrategyBase& sb, Params& p) {
    sb.readParam("SYMBOL LEG1", p.symbol);
    sb.readParam("Quantity",     p.quantity);
    sb.readParam("LotSize",      p.lotSize);
    sb.readParam("EntryHour",    p.entryHour);
    sb.readParam("EntryMin",     p.entryMin);
    sb.readParam("ExitHour",     p.exitHour);
    sb.readParam("ExitMin",      p.exitMin);
    sb.readParam("Acc Detail 1", p.account);
}

} // namespace DEB
```

`StrategyBase` currently reads `Acc Detail 1` into its own account object
during engine setup; its `readParam()` overload for `AccountDetail` is a no-op.
Keeping the account field in the strategy parameter structure matches the
other strategies and the frontend schema, but order pools use the engine-owned
account.

### 4.3 `signal/DummyEngineBuy.h`

The signal block owns the parameters. Other blocks keep a reference to this
object so there is only one live parameter state.

```cpp
#pragma once

#include "../includes/StrategyEngine.h"
#include "../strategies/DummyEngineBuy/frontend_params.h"
#include "../strategies/DummyEngineBuy/id.h"

class DummyEngineBuySignal : public ISignalBlock {
public:
    int strategyId() const override { return DUMMY_ENGINE_BUY_ID; }

    void readParams(StrategyBase& sb) override {
        DEB::readParams(sb, _p);

        if (_p.symbol <= 0)
            sb.failInit("DummyEngineBuy: SYMBOL LEG1 is not configured");
        if (_p.lotSize <= 0)
            sb.failInit("DummyEngineBuy: LotSize must be positive");
        if (_p.quantity <= 0 || _p.quantity % _p.lotSize != 0)
            sb.failInit("DummyEngineBuy: Quantity must be a positive LotSize multiple");
    }

    void onSetup(StrategyContext& ctx) override {
        _symbol = ctx.subscribeInstrument(_p.symbol);
        if (_symbol <= 0) {
            ctx.log("[DummyEngineBuy] setup failed: cannot subscribe symbol");
            return;
        }

        // Default OrderReq routing uses LIMIT + IOC pools. Build every side
        // the strategy can send: BUY for entry and SELL for square-off.
        ctx.buildOrderPool(DUMMY_ENGINE_BUY_ID, _symbol, true);
        ctx.buildOrderPool(DUMMY_ENGINE_BUY_ID, _symbol, false);

        ctx.log("[DummyEngineBuy] setup symbol=" +
                StrategyBase::str(_symbol) +
                " quantity=" + StrategyBase::str(_p.quantity) +
                " lotSize=" + StrategyBase::str(_p.lotSize));
    }

    std::vector<std::pair<Signal, SignalMeta>>
    onTick(SIGNED_LONG sym, StrategyContext& ctx) override {
        if (_entryEmitted || sym != _symbol) return {};
        if (!ctx.timeReached((int)_p.entryHour, (int)_p.entryMin)) return {};
        if (ctx.ask(_symbol) <= 0.0) return {};
        if (ctx.netQty(DUMMY_ENGINE_BUY_ID, _symbol) != 0) return {};
        if (ctx.hasPending(DUMMY_ENGINE_BUY_ID, _symbol)) return {};

        Signal s = Signal::entry(
            DUMMY_ENGINE_BUY_ID,
            SignalType::ENTER_LONG_FORWARD,
            ctx.ltp(_symbol),
            "dummy timed buy");
        s.sym   = _symbol;
        s.value = (double)_p.quantity;

        // Latch before returning so repeated market ticks cannot enqueue the
        // same entry twice. The dynamic queue owns retries for any remainder.
        _entryEmitted = true;
        return {{s, dynamicMeta(1)}};
    }

    const DEB::Params& params() const { return _p; }
    SIGNED_LONG symbol() const { return _symbol; }

private:
    DEB::Params _p;
    SIGNED_LONG _symbol = 0;
    bool _entryEmitted = false;
};
```

Why `ENTER_LONG_FORWARD` is used: it is the closest existing semantic signal
for a one-leg long entry. If the production strategy needs a distinct event,
add `DUMMY_BUY` or a domain-specific type to `SignalType` and handle it in
`signalName()` and the decision block.

### 4.4 `hedge/DummyEngineBuy.h`

This no-op block is included only to demonstrate the full four-block shape.
It can be omitted, along with `addHedge()`, because this dummy has no hedge.

```cpp
#pragma once

#include "../includes/StrategyEngine.h"
#include "../strategies/DummyEngineBuy/id.h"
#include "../signal/DummyEngineBuy.h"

class DummyEngineBuyHedge : public IHedgeBlock {
public:
    explicit DummyEngineBuyHedge(const DummyEngineBuySignal& signal)
        : _signal(signal) {}

    int strategyId() const override { return DUMMY_ENGINE_BUY_ID; }

    std::vector<std::pair<Signal, SignalMeta>>
    onTick(SIGNED_LONG, StrategyContext&) override {
        return {};
    }

private:
    const DummyEngineBuySignal& _signal;
};
```

### 4.5 `decision/DummyEngineBuy.h`

The entry uses `trackTarget=true`. Therefore `exactQty` is the final desired
absolute position, and the engine recomputes the remaining amount after each
batch. The exit does not use `trackTarget`; it asks to close the current
position amount.

```cpp
#pragma once

#include "../includes/StrategyEngine.h"
#include "../strategies/DummyEngineBuy/id.h"
#include "../signal/DummyEngineBuy.h"
#include <cstdlib>

class DummyEngineBuyDecision : public IDecisionBlock {
public:
    explicit DummyEngineBuyDecision(const DummyEngineBuySignal& signal)
        : _signal(signal) {}

    int strategyId() const override { return DUMMY_ENGINE_BUY_ID; }

    std::vector<OrderReq>
    onExecute(const Signal& sig,
              const std::vector<Position>& positions,
              StrategyContext& ctx) override {
        if (sig.type == SignalType::ENTER_LONG_FORWARD) {
            if (sig.sym <= 0 || sig.value <= 0.0) return {};

            OrderReq req;
            req.strategyId  = DUMMY_ENGINE_BUY_ID;
            req.symbol      = sig.sym;
            req.lotMultiple = +1;                    // BUY
            req.exactQty    = (SIGNED_LONG)sig.value;
            req.limitPx     = 0;                     // live ask for a buy
            req.waitForFill = true;
            req.tag         = "dummy_entry";
            req.priority    = SIG_PRIORITY_ENTRY;
            req.trackTarget = true;
            return {req};
        }

        if (sig.type == SignalType::EXIT_EOD ||
            sig.type == SignalType::EXIT_SIGNAL ||
            sig.type == SignalType::EXIT_STOP_LOSS) {
            for (const Position& p : positions) {
                if (p.sym != _signal.symbol() || p.netQty == 0) continue;

                OrderReq req;
                req.strategyId  = DUMMY_ENGINE_BUY_ID;
                req.symbol      = p.sym;
                req.lotMultiple = p.netQty > 0 ? -1 : +1;
                req.exactQty    = std::abs(p.netQty);
                req.limitPx     = 0;                 // bid when selling
                req.waitForFill = true;
                req.tag         = "squareoff";
                req.priority    = SIG_PRIORITY_EXIT;
                return {req};
            }
        }

        return {};
    }

private:
    const DummyEngineBuySignal& _signal;
};
```

### 4.6 `exit/DummyEngineBuy.h`

```cpp
#pragma once

#include "../includes/StrategyEngine.h"
#include "../strategies/DummyEngineBuy/id.h"
#include "../signal/DummyEngineBuy.h"

class DummyEngineBuyExit : public IExitBlock {
public:
    explicit DummyEngineBuyExit(const DummyEngineBuySignal& signal)
        : _signal(signal), _p(signal.params()) {}

    int strategyId() const override { return DUMMY_ENGINE_BUY_ID; }

    std::vector<std::pair<Signal, SignalMeta>>
    onTimer(const std::vector<Position>& positions,
            StrategyContext& ctx) override {
        if (_exitEmitted || positions.empty()) return {};
        if (!ctx.timeReached((int)_p.exitHour, (int)_p.exitMin)) return {};

        bool hasOpenPosition = false;
        for (const Position& p : positions) {
            if (p.netQty != 0) {
                hasOpenPosition = true;
                break;
            }
        }
        if (!hasOpenPosition) return {};

        _exitEmitted = true;
        Signal s = Signal::exit(
            DUMMY_ENGINE_BUY_ID,
            SignalType::EXIT_EOD,
            0.0,
            "configured exit time");
        return {{s, dynamicMeta(1)}};
    }

    std::vector<std::pair<Signal, SignalMeta>>
    onFill(const FillInfo& fill,
           const std::vector<Position>&,
           StrategyContext& ctx) override {
        ctx.log("[DummyEngineBuy] fill sym=" +
                StrategyBase::str(fill.sym) +
                " qty=" + StrategyBase::str(fill.fillQty) +
                " pxPaise=" + StrategyBase::str(fill.fillPx) +
                " tag=" + fill.tag);
        return {};
    }

private:
    const DummyEngineBuySignal& _signal;
    const DEB::Params& _p;
    bool _exitEmitted = false;
};
```

Production code should add persistent position/trade logging, restart recovery,
manual square-off, stop-loss logic, and retry/back-off rules appropriate to the
strategy. The real exit blocks under `../exit/` show those patterns.

### 4.7 `Params/params_dummy_engine_buy.txt`

```ini
[SYMBOL]
SYMBOL LEG1=UINT64:C:1:Symbol Leg 1
Order Mode 1=UCHAR:0:1
Acc Detail 1=ACCOUNT

[STRATEGY_PARAMS]
Quantity=UINT64:SPINBOX:1:99999999:50:0:Quantity:1:0:0
LotSize=UINT64:SPINBOX:1:999999:50:0:LotSize:0:0:0
EntryHour=UINT64:SPINBOX:0:23:9:0:EntryHour:0:0:0
EntryMin=UINT64:SPINBOX:0:59:20:0:EntryMin:0:0:0
ExitHour=UINT64:SPINBOX:0:23:15:0:ExitHour:0:0:0
ExitMin=UINT64:SPINBOX:0:59:20:0:ExitMin:0:0:0

[OTHER]
```

The labels on the left are runtime keys. A spelling or case mismatch between
this file and `readParam()` silently leaves the C++ default unchanged.

### 4.8 Wire the strategy into `externalInterface.cpp`

Add these includes near the other strategy includes:

```cpp
#include "signal/DummyEngineBuy.h"
#include "hedge/DummyEngineBuy.h"
#include "decision/DummyEngineBuy.h"
#include "exit/DummyEngineBuy.h"
#include "strategies/DummyEngineBuy/id.h"
```

Add this block inside `getDriver()` after `StrategyBase` is created and before
`StrategyBase::drive(sb, params)`:

```cpp
// ── DummyEngineBuy ───────────────────────────────────────────────────────
// auto* debSignal = new DummyEngineBuySignal();
// sb->addSignal  (debSignal);
// sb->addHedge   (new DummyEngineBuyHedge   (*debSignal));
// sb->addDecision(new DummyEngineBuyDecision(*debSignal));
// sb->addExit    (new DummyEngineBuyExit    (*debSignal));
// sb->setLotSize(DUMMY_ENGINE_BUY_ID, (int)debSignal->params().lotSize);
```

Register the signal first. `addSignal()` calls `readParams()` immediately, so
the other blocks can safely retain references to its populated parameter
object.

The activation lines deliberately all contain `debSignal`. The current
`build_deploy.py` toggles blocks by line-oriented variable-name matching; it
does not parse C++.

### 4.9 Add frontend-blob generation mapping

In `param.py`, add:

```python
"deb": (
    "params_dummy_engine_buy.txt",
    "p_dummy_engine_buy.txt",
),
```

Then generate the blob from the `StrategyEngine2` directory:

```bash
cd src/StrategyEngine2
python3 param.py deb
```

This runs the repository's `paramBinaryConvert.sh`/`xxd` flow and writes:

```text
P_outs/p_dummy_engine_buy.txt
```

Do not hand-edit the hex array. Edit the text schema and regenerate it.

### 4.10 Add build/deploy selection mapping

In `build_deploy.py`, add to `STRATS`:

```python
"deb": ("debSignal", "deb", "p_dummy_engine_buy.txt"),
```

Add the activation variable to `ALL_VARS`:

```python
ALL_VARS = [
    # existing names...
    "debSignal",
]
```

Preview selection before allowing any build or deployment:

```bash
cd src/StrategyEngine2
python3 build_deploy.py deb --dry-run
```

Review the diff carefully. It should:

- Embed `p_dummy_engine_buy.txt` in `getFrontEndDesign()`.
- Uncomment only the `debSignal` activation lines.
- Comment every other registered strategy activation line.
- Leave includes and unrelated logic unchanged.

## 5. Creating the `.so`

### 5.1 Build-system wiring

In the repository root's `src/CMakeLists.txt`, enable:

```cmake
add_subdirectory(StrategyEngine2)
```

`src/StrategyEngine2/CMakeLists.txt` already declares:

```cmake
add_library(StrategyEngine MODULE
    externalInterface.cpp
    ../common/common.cpp
    includes/StrategyBase.h
)
include_directories(../common)
```

The root CMake file sends module outputs to the root `bin/` directory, so the
unversioned result is:

```text
bin/libStrategyEngine.so
```

### 5.2 Safer build-only command

After selecting the desired activation block and frontend blob, build into a
dedicated CMake directory:

```bash
cmake -S . -B build_strategyengine2 -DCMAKE_BUILD_TYPE=Release
cmake --build build_strategyengine2 --target StrategyEngine -j"$(nproc)"
```

This compiles but does not copy the module to an external muTrade directory.
Use a dedicated build directory to avoid relying on stale objects from the
existing `build/` tree.

The repository's `install.sh` uses `build/`, requests a Debug build, and is not
idempotent about creating that directory. Direct CMake commands are clearer for
development and CI.

### 5.3 Validate the module

Run these checks from the repository root:

```bash
file bin/libStrategyEngine.so
nm -D bin/libStrategyEngine.so | rg "getDriver|getFrontEndDesign|getVersion"
ldd -r bin/libStrategyEngine.so
readelf -Ws bin/libStrategyEngine.so | rg "getDriver|getFrontEndDesign|getVersion"
```

Expected results:

- `file` reports an x86-64 ELF shared object appropriate for Rocky Linux 9.
- The three platform entry points are exported.
- `ldd -r` reports no missing libraries or unresolved runtime symbols, except
  symbols intentionally supplied by the muTrade host if that is how the vendor
  SDK is linked.

To confirm the intended strategy was compiled into the artifact, search for a
unique log marker:

```bash
strings bin/libStrategyEngine.so | rg "DummyEngineBuy"
```

### 5.4 Versioning and deployment

The current helper's non-dry-run flow is:

```text
select strategy
  -> rewrite externalInterface.cpp
  -> run sudo bash install.sh
  -> verify bin/libStrategyEngine.so has a new mtime
  -> rename to bin/libSE_<token>_v18.0.<counter>.so
  -> copy it to DEPLOY_DIR
  -> increment .build_deploy_state.json
```

For the dummy mapping, the command would be:

```bash
cd src/StrategyEngine2
python3 build_deploy.py deb
```

That command performs an external deployment and should be run only when the
configured `DEPLOY_DIR` has been checked and the deployment is intended. The
script currently points to a `muTrade_3.0_Linux_Converge` directory computed
relative to this repository.

A running strategy process normally loads its `.so` at startup. Copying a new
file does not hot-swap code already loaded in a process; use the platform's
approved stop/start procedure.

## 6. Current block functions in detail

The definitive declarations are in `../includes/IBlock.h`.

### 6.1 Methods common to all blocks

| Function | When called | Purpose |
|---|---|---|
| `strategyId()` | Registration and routing | Return the globally unique strategy ID |
| `readParams(StrategyBase&)` | Immediately inside `addSignal/addHedge/addDecision/addExit` | Read or validate frontend values |
| `onSetup(StrategyContext&)` | Once, during the first timer callback | Subscribe instruments, build pools, initialize logs/recovery |

### 6.2 `ISignalBlock`

| Function | Purpose |
|---|---|
| `onTick(sym, ctx)` | Evaluate entry logic on market data |
| `onCandle(period, candle, ctx)` | Evaluate candle-based entry logic |
| `onTimer(ctx)` | Evaluate scheduled entry logic even when ticks are sparse |
| `stageModifiedParams(sb)` | Copy values from a frontend modify request while its object is valid |
| `applyStagedParams()` | Apply the staged copy later on the trading thread |

If live parameter modification is required, implement both staging methods.
Do not save a pointer to the incoming modified-parameter object.

### 6.3 `IHedgeBlock`

| Function | Purpose |
|---|---|
| `onTick(sym, ctx)` | Recalculate risk on relevant ticks and emit hedge signals |
| `onTimer(ctx)` | Periodic risk/display recalculation independent of market ticks |

Hedge signals should be throttled and guarded against duplicate pending orders.
Hedges normally use static signals because their desired order is determined
when the risk breach is detected.

### 6.4 `IDecisionBlock`

| Function | Purpose |
|---|---|
| `onSignal(sig, positions, ctx)` | Convert a static signal to frozen orders once |
| `onExecute(sig, positions, ctx)` | Recompute orders for a dynamic signal on every execution step |

Returning an empty vector rejects/completes the signal. Dynamic square-off
logic should return empty only when all applicable positions are flat.

### 6.5 `IExitBlock`

| Function | Purpose |
|---|---|
| `onTick(sym, positions, ctx)` | Price/risk/manual exits that should react to ticks |
| `onTimer(positions, ctx)` | EOD gates, periodic position logging, time-based exits |
| `onFill(fill, positions, ctx)` | Trade logging, PnL accumulation, fill-triggered exits |

Each returns `std::vector<std::pair<Signal, SignalMeta>>`. Exit blocks emit
exit signals; decision blocks generate the square-off orders.

## 7. Core data structures

### 7.1 `Signal`

Important fields:

| Field | Meaning |
|---|---|
| `type` | Domain event such as entry, hedge, or exit |
| `strategyId` | Owner/routing key |
| `priority` | Queue priority |
| `value` | General numeric payload, such as quantity or PnL |
| `spot`, `K`, `sym` | Optional market/contract context |
| `reason` | Human-readable diagnostic text |

Convenience constructors are `Signal::entry()`, `Signal::hedge()`, and
`Signal::exit()`.

### 7.2 `OrderReq`

| Field | Meaning |
|---|---|
| `strategyId` | Strategy that owns the order |
| `symbol` | Numeric instrument ID |
| `lotMultiple` | Positive = buy, negative = sell; magnitude is lots when `exactQty` is zero |
| `exactQty` | Unit quantity; overrides the lot-multiple quantity calculation |
| `limitPx` | Paise; zero means resolve from live ask for buys or bid for sells |
| `waitForFill` | Prevent overlapping execution for normal entry/exit flow |
| `tag` | Used by logs and strategy-specific fill behavior |
| `priority` | Order ordering metadata |
| `trackTarget` | Treat `exactQty` as a final absolute entry target |
| `restingDay` | Route to a pre-built LIMIT+DAY pool |
| `marketOrder` | Route to a pre-built MARKET+IOC pool |

`restingDay` and `marketOrder` are mutually exclusive. With both false, the
engine uses the default LIMIT+IOC pool.

### 7.3 Position and fill objects

`Position` provides `sym`, signed `netQty`, rupee `avgEntryPx`, and
`pendingQty`. Positive quantity is long and negative quantity is short.

`FillInfo` provides strategy ID, symbol, fill price in paise, last/cumulative
quantity, partial-fill state, tag, exchange IDs, and order timestamps.

## 8. `StrategyContext` function reference

`StrategyContext` is the supported block-facing API. It forwards to
`StrategyBase`, `PositionManager`, and logging/indicator services.

### 8.1 Market data

```cpp
double ltp(sym), bid(sym), ask(sym), mid(sym);       // rupees
SIGNED_LONG getLTP(sym), getBid(sym), getAsk(sym);   // paise
double spotFromFutures(sym);
double spotFromParity(ce, pe, strike, rate, years);
```

Always reject zero/unavailable prices before calculating or sending an order.

### 8.2 Symbols and contract metadata

```cpp
SIGNED_LONG subscribeInstrument(symbolId);
SIGNED_LONG subscribeInstrument(symbolString);
void subscribeOptionRange(underlying, anchor, atm, range, step, callback);

double strikeOf(sym);
SIGNED_LONG lotSizeOf(sym);
std::string expOf(sym);
double dteYearsOf(sym);
std::string instrumentNameOf(sym);
std::string symbolNameOf(sym);
std::string optionRightOf(sym);
std::string optionStr(underlying, expiry, strike, isCall);
std::string futuresStr(underlying, expiry);
```

### 8.3 Order-pool creation

```cpp
buildOrderPool(sid, sym, isBuy, depth);        // LIMIT + IOC
buildOrderPoolDay(sid, sym, isBuy, depth);     // LIMIT + DAY
buildOrderPoolMarket(sid, sym, isBuy, depth);  // MARKET + IOC
buildBurstPool(...);                            // two-leg combo pool
buildBurstPool3(...);                           // three-leg combo pool
```

Every `(strategy ID, symbol, side, order type)` that can be sent must have a
matching pool built during setup. Building a pool pre-allocates wrappers; it
does not send an order.

### 8.4 Pending-order control

```cpp
bool hasPending(sid, sym);
bool hasPending(sym);
bool hasRestingPending(sid, sym);
bool hasAnyPending(sid);
SIGNED_LONG pendingQty(sid, sym);
SIGNED_LONG pendingQtyResting(sid, sym);
SIGNED_LONG pendingQtyMarket(sid, sym);

void reducePending(sid, sym, byQty);
void reducePendingResting(sid, sym, byQty);
void repriceResting(sid, sym, newPxRupees);
void sendAggressive(sid, sym, isBuy, qty, tag);
```

`sendAggressive()` requires the matching MARKET+IOC pool.

### 8.5 Positions and recovery

```cpp
SIGNED_LONG netQty(sid, sym);
double avgEntryPx(sid, sym);
std::vector<Position> positions(sid);
void injectPosition(sid, sym, qty, avgPxRupees);
```

Use `injectPosition()` only for validated restart recovery before normal tick
processing. It seeds engine state without a live exchange fill.

### 8.6 Time, logging, and frontend display

```cpp
int64_t nowMs();
bool pastTime(hour, minute);
bool timeReached(hour, minute);
void log(text);
void displayComment(text);
bool displayFields(fields, rowId);
```

`nowMs()` is a monotonic time source suitable for cooldown durations. Use the
wall-clock helpers for exchange session gates.

### 8.7 Greeks and snapshots

```cpp
double impliedVol(px, spot, strike, years, rate, isCall, seed);
BSMGreeks computeGreeks(spot, strike, years, rate, iv, isCall);
PortfolioGreeks netGreeks(legs);

void snapshotOrder(sid, spot, delta, gamma, theta, po, signalName);
const OrderSnapshot& lastOrderSnapshot(sid);
```

Capture a snapshot when a signal is generated, then read it on fill so the log
records the conditions that justified the order rather than a later market.

### 8.8 Candles and indicators

```cpp
lastCandle, candleReady, candleCount, candlesReady,
candleLatest, candleAgo, candleHistory,
trackEMA, trackSMA, trackBB,
ema, sma, bbUpper, bbLower, bbMid,
indicatorReady, warmupIndicators
```

Call `StrategyBase::trackPeriod(minutes)` during driver wiring for every candle
period the strategy consumes.

## 9. `StrategyBase` functions used during wiring

| Function | Role |
|---|---|
| `addSignal(block)` | Reads signal params and registers entry callbacks |
| `addHedge(block)` | Reads/registers hedge callbacks |
| `addDecision(block)` | Registers signal-to-order conversion by strategy ID |
| `addExit(block)` | Registers exit/fill callbacks |
| `setLotSize(id, size)` | Supplies lot size to queue batch calculations |
| `setRmsRejectPauseMs(id, ms)` | Optional pause for new entry/hedge work after an RMS reject; exits bypass it |
| `trackPeriod(minutes)` | Enables candle construction for that period |
| `failInit(reason)` | Stops initialization on invalid required parameters |
| `readParam(key, output)` | Reads a frontend field into C++ storage |
| `drive(sb, params)` | Starts, registers, and arms the platform strategy context |

The final line in `getDriver()` must remain:

```cpp
StrategyBase::drive(sb, params);
```

## 10. Existing strategy walkthrough: GammaShorting v1

GammaShorting v1 is the currently active example in
`../externalInterface.cpp`. Its files show a production-scale use of every
block.

### 10.1 Parameters and identity

- `../strategies/GammaShorting_v1/id.h` assigns
  `GAMMA_SHORT_V1_ID = 4`.
- `../strategies/GammaShorting_v1/frontend_params.h` defines the parameter
  object and converts scaled integer frontend values such as rate and IV.
- `GammaShortSignal::readParams()` reads and validates the shared parameter
  object.
- Live modification is two-stage: the signal copies incoming values in
  `stageModifiedParams()` and applies them in `applyStagedParams()`.

### 10.2 Setup and entry signal

`../signal/GammaShorting_v1.h` performs the following in `onSetup()`:

1. Initializes daily position/recovery logs.
2. Resolves the underlying and expiry from the configured option.
3. Subscribes a future and an option range around an ATM anchor.
4. Saves CE/PE IDs by strike.
5. Builds buy and sell pools for every possible traded leg.
6. Builds required combo pools.
7. Recovers prior state where applicable.

On each relevant tick, it derives spot with put-call parity, brackets spot
between strikes, assigns the LOW/MID/HIGH zone, and emits an entry signal when
the configured time or price condition is satisfied. The signal records the
zone/strike context needed by the decision block.

### 10.3 Decision and order generation

`../decision/GammaShorting_v1.h` uses both decision paths:

- `onSignal()` handles static hedge signals and freezes the selected CE/PE
  hedge legs and sides.
- `onExecute()` handles dynamic entry and exit work from current positions.

For entry, it maps the zone to the correct CE/PE pair, calculates target
quantity, sets `trackTarget`, and returns entry requests. For exit, it
repeatedly generates square-off batches until all strategy positions are flat.

### 10.4 Hedge calculation

`../hedge/GammaShorting_v1.h`:

1. Ignores unrelated symbols and empty positions.
2. Reconstructs the option portfolio from current engine positions.
3. Calculates IV and portfolio Greeks.
4. Uses the delta/gamma relationship and configured thresholds to determine
   whether a forward or reverse hedge is required.
5. Emits a high-priority static hedge signal.

The decision block turns that signal into the synthetic-forward CE/PE order
pair.

### 10.5 Exit and fill processing

`../exit/GammaShorting_v1.h` emits dynamic exits for:

- Frontend manual square-off.
- Maximum-loss breach.
- Expiry-day time-value condition.
- Configured EOD time.

Its `onFill()` updates cash-flow PnL, transaction-cost estimates, position
files, and the unified trade CSV. It uses `lastOrderSnapshot()` to associate
the fill with the signal-time Greeks and reason.

### 10.6 Driver registration

The active block in `../externalInterface.cpp` creates one signal object and
passes references to the other blocks:

```cpp
auto* gsSignal = new GammaShortSignal();
sb->addSignal(gsSignal);
sb->addHedge(new GammaShortHedge(*gsSignal));
sb->addDecision(new GammaShortDecision(*gsSignal));
sb->addExit(new GammaShortExit(*gsSignal));
sb->setLotSize(GAMMA_SHORT_V1_ID, (int)gsSignal->lotSize());
```

This is the registration pattern a new strategy should follow.

## 11. Offline testing

`../Test_Engine/` contains the mock API, harness, market-data helpers, and
strategy tests. The current harness primarily covers existing strategies, so a
new strategy should add a registry/config entry and focused tests for at least:

1. No entry before configured time.
2. No entry when ask/required market data is zero.
3. Exactly one entry signal after the condition becomes true.
4. Quantity is rounded/validated correctly.
5. Partial fill plus cancel retries only the remaining target.
6. Full fill advances/completes the dynamic signal.
7. Exit time closes the actual current position.
8. No duplicate exit signal.
9. Reject and RMS-reject behavior.
10. Restart with an open position, if recovery is supported.

Build and run instructions are in `../Test_Engine/README.md` and its
`Makefile`. The harness must use the same block headers as the live module; do
not maintain a second copy of the strategy logic for tests.

## 12. Common failures and diagnostics

| Symptom | Likely cause | Check |
|---|---|---|
| Build succeeds but no new module appears | `StrategyEngine2` is still commented in `src/CMakeLists.txt` or wrong target built | `cmake --build ... --target StrategyEngine --verbose` |
| Module loads but frontend is wrong | Wrong `P_outs` blob embedded | Regenerate with `param.py`, then inspect `build_deploy.py --dry-run` |
| Parameter stays at its default | Schema key/type differs from `readParam()` | Compare exact spelling, case, and `BOOL`/numeric C++ type |
| Signal fires but no order is sent | Decision returned empty, validator failed, or no matching pool exists | Log signal type, decision path, symbol, side, and pool setup |
| Entry repeats | Signal latch is set after returning or multiple signals are queued | Set the latch before returning the signal and check pending guards |
| Dynamic entry never completes | Wrong `trackTarget`, lot size, or fill/cancel routing | Check `exactQty`, `setLotSize`, tags, and queue logs |
| Square-off increases exposure | Side derived incorrectly from signed `netQty` | Long closes with sell (`-1`); short closes with buy (`+1`) |
| Order uses wrong price units | Rupees/paise mixed | `ctx.ask()` is rupees; `OrderReq::limitPx` and `FillInfo::fillPx` are paise |
| Frontend modification is ignored | Only `readParams()` implemented | Add `stageModifiedParams()` and `applyStagedParams()` |
| `.so` has missing entry points | Functions not inside `extern "C"` or wrong target built | `nm -D`/`readelf -Ws` |
| New code is absent from `.so` | Inactive block was compiled out or stale build tree used | Search a unique marker with `strings`; use a fresh build directory |
| Strategy stalls after an IOC | Pending confirmation/queue state did not clear | Inspect `[CONT]` logs and the 5-second non-resting handle watchdog |

## 13. Production checklist

Before declaring a new strategy ready:

- [ ] Strategy ID is unique.
- [ ] Frontend keys and C++ types match exactly.
- [ ] Required values call `failInit()` when invalid.
- [ ] Every traded symbol/side/order type has a pre-built pool.
- [ ] All quantity calculations distinguish lots from units.
- [ ] All price calculations distinguish rupees from paise.
- [ ] Signal latches and pending guards prevent duplicate entries.
- [ ] Static versus dynamic execution is chosen intentionally.
- [ ] Entry uses `trackTarget` only when `exactQty` is a final target.
- [ ] Exit side is based on signed current position.
- [ ] Exit logic handles partial fills, cancels, rejects, and retries.
- [ ] Manual/EOD/risk exits cannot enqueue repeatedly.
- [ ] Trade and position logs include tags and reasons.
- [ ] Restart behavior is defined and tested.
- [ ] `param.py` and `build_deploy.py` mappings are added.
- [ ] `build_deploy.py <token> --dry-run` selects only the intended block.
- [ ] Offline tests cover entry, fills, exit, and error paths.
- [ ] Fresh Release build succeeds.
- [ ] `file`, `nm -D`, `readelf`, and `ldd -r` checks pass.
- [ ] Unique strategy marker is present in the `.so`.
- [ ] Deployment directory and version filename are reviewed.
- [ ] The runtime is restarted only through the approved operational process.

## 14. Recommended source references

- Current interfaces: `../includes/IBlock.h`
- Core lifecycle and callbacks: `../includes/StrategyBase.h`
- Signal types: `../includes/Signals.h`
- Orders/positions/fills: `../includes/OrderReq.h`
- Serial queue: `../includes/SignalQueue.h`
- Position tracking: `../includes/PositionManager.h`
- Existing end-to-end strategy: `../signal/GammaShorting_v1.h`,
  `../hedge/GammaShorting_v1.h`, `../decision/GammaShorting_v1.h`, and
  `../exit/GammaShorting_v1.h`
- Existing broader engine reference: `../README.md`
- Offline harness: `../Test_Engine/README.md`

