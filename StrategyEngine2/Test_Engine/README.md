# includes_Test — offline runner & tests for the uTrade strategies

Runs the **real** strategy code (`signal/`, `decision/`, `exit/`, `hedge/` and
`includes/StrategyBase.h`) against a fake muTrade API and a simulated exchange.
No SDK, no Boost, no gtest — just `g++`.

```bash
cd includes_Test

./bin/run --list              # what's registered
make run S=gs5                # replay a strategy, print the trade log
make run S=skew
make run S=gs5 A="--qty 650 --ticks 4000"

make fullday S=gs5            # FULL TRADING DAY at a 10ms tick rate (~17 s)
make fullday S=gs5 MS=1       # ...at 1ms: 21.9M ticks

make data                     # generate market data for the whole chain -> data/
make replay S=gs5             # generate data, then replay off the CSVs
make test                     # unit tests
```

## Full-day simulation

09:20 → 15:25 is 21,900 s, so a **10 ms** grid is **2,190,000 ticks**.

```bash
make fullday S=gs5           # ~17 s,  NO debug.log     (default)
make fullday S=gs5 LOG=1     # ~70 s,  with debug.log
make fullday S=gs5 MS=1      # 1ms grid: 21.9M ticks
```

It prints a marker as the simulated clock rolls into each hour, so a 2M-tick run
tells you where it is in the day:

```
  --- 10:00:00.000   10% (t=240000/2190000)  spot=24026.37  fills=26  pnl=17622  ...CE:-3120 ...PE:-4615
  --- 11:00:00.000   27% (t=600000/2190000)  spot=23810.77  fills=44  pnl=-50487  flat
```

### Where the debug logs are

`make fullday` defaults to **`LOG=0`**, which passes `--quiet 1` and **discards the
strategy's log entirely** — that is what makes it finish in 17 s. Those runs have
**no `debug.log`**; you get `trades.csv`, `positions.csv`, `tags.csv`, `config.txt`.

Pass **`LOG=1`** to keep it (~70 s, tens of MB). Measure it on your own machine:

```bash
bash tools/bench_log.sh 100000 gs5     # sample 100k ticks, extrapolate to a day
bash tools/last.sh gs5                 # show the last run's artifacts
```

### Why `mdMode=traded`

`make fullday` also passes `--mdMode traded`. `StrategyBase::_collect()` re-runs
**every block for every symbol it is ticked with**, and the exit blocks recompute
portfolio greeks each time — so ticking all 51 chain legs costs 51× per snapshot
(~112M callbacks/day) to reach the *same* decisions, since the strategies re-read
whatever legs they need out of the chain on each call. `traded` ticks only the
anchor CE/PE plus any leg currently held or resting. `mdMode=all` is the faithful
"every symbol ticks" behaviour; use it for short runs.

### Scale `noise` with the tick size

It is the per-**tick** sigma, so a ~240-point day across N ticks is `240/√N` per
tick: **0.5** at 100 ms, **0.16** at 10 ms, **0.05** at 1 ms. Reuse the 100 ms value
on a 10 ms grid and spot random-walks into orbit.

## Output — one directory per run

```
out/gs5_20260713-194922/
    trades.csv      one row per FILL      (tick, time, symbol, side, qty, px, TAG)
    positions.csv   one row per SYMBOL    (net, avgBuy, avgSell, cash, mark, pnl)
    tags.csv        one row per TAG       (fills, qty, cashflow)
    debug.log       the strategy's own log, timestamped to the microsecond
    config.txt      the exact resolved settings this run used
```

The blotter on stdout:

```
=== TRADES ===
  09:20 t=1     NIFTY26JUL24000CE  SELL  1300 @ 323.41  FILLED  DAY  entry_ce         net=-1300
  09:20 t=1     NIFTY26JUL24000PE  SELL  1300 @ 259.72  FILLED  MKT  leg_sync_market  net=-1300

=== BY TAG ===
  tag                     fills      qty       cashFlow
  entry_ce                    2     1820      588429.40
  hedge_long_ce               2     1495     -483378.35
  leg_sync_market             5     4615     1376071.45
  squareoff                  13    10205    -2853929.65
```

That is V5's leg race, working: the CE offer **rests** (`DAY`), someone lifts it,
and `_syncLegRace` instantly crosses PE at **`MKT`** to match.

## Shaping the market (`gen_ticks --path`)

`gen_ticks` builds a **spot path**, then prices every leg in the chain off it with
Black-Scholes. Pick the shape of the day with `--path`:

| `--path` | what it does | knobs |
|---|---|---|
| `walk` | random walk (default) | `--noise --drift` |
| `trend` | straight line `--spot` → `--spot-end`, plus noise. **This is "a particular trend".** | `--spot-end` |
| `vshape` | `--spot` → `--spot-mid` → `--spot-end`; crash-and-recover or rally-and-fade | `--spot-mid --spot-end --turn` |
| `spike` | flat, then a step that stays. Negative = gap down | `--spike-size --spike-at` |
| `revert` | mean-reverting around `--spot` — chop that always comes home | `--revert-k` |
| `chop` | sideways, no drift. A "nothing happens" day | `--noise` |
| `file` | **your exact path**, from a file | `--spot-file` |

```bash
./bin/gen_ticks --path trend  --spot 24000 --spot-end 24500      # steady rally
./bin/gen_ticks --path trend  --spot 24000 --spot-end 23500      # steady selloff
./bin/gen_ticks --path vshape --spot 24000 --spot-mid 23600 --spot-end 24100
./bin/gen_ticks --path spike  --spot 24000 --spike-size -300 --spike-at 0.3
./bin/gen_ticks --path revert --spot 24000 --revert-k 0.02
./bin/gen_ticks --path chop   --spot 24000 --noise 20

# then replay any of them:
./bin/run gs5 --symbolsCsv data/symbols.csv --ticksCsv data/ticks.csv --tickMs 100
```

**Vol regime**, independently of spot: `--vol 0.15 --vol-end 0.10` ramps IV across
the run (a vol crush); `--vol-end 0.25` expands it.

### Your own path — `--path file`

The escape hatch. One spot per line, or **any CSV with a `spot` column** — so you
can replay a real captured day, or generate a path in Python:

```python
with open('myday.csv','w') as f:
    f.write('t,spot\n')
    for t in range(3000):
        f.write(f"{t},{24000 + 400*t/3000:.2f}\n")
```
```bash
./bin/gen_ticks --path file --spot-file myday.csv --strikes 14
```

Tick count comes from the file. Two things to watch:

- **The chain is centred on the STARTING spot.** A strong trend can walk right off
  the end of it — `gen_ticks` prints the spot range and the chain range, and warns
  if the path escapes. Widen `--strikes`.
- **`--noise` is per TICK**, so scale it with the tick size (see below).

`bash tools/shapes.sh` prints the spot range each mode produces, as a sanity check.

## Configs

One per strategy in `configs/`, `key = value`. Field names are exactly as the
strategy's `frontend_params.h` declares them, **without** the suffix — the runner
appends it, so `lotSize` arrives as `lotSizeGammaShortingv5`. Any key can be
overridden on the command line: `./bin/run gs5 --qty 650`.

Configs are **generated from the headers** — never hand-copy one strategy's config
to another (they have genuinely different param sets; GS4 has no `qty` at all):

```bash
python3 tools/gen_configs.py          # regenerate all
python3 tools/gen_configs.py gs5      # just one
```

## Three things that will bite you

**1. `strikeStep` is in PAISE**, despite the `/* rupees */` comment in
`frontend_params.h`. Every GammaShorting signal does `strikeStep / 100.0` and
`(int)(strikeStep / 100)`. Pass **5000** for a 50-rupee ladder; the compiled
default of `50` gives `(int)(50/100) == 0` and collapses the chain onto one
strike. (Skew's `strikeStep` *is* rupees.)

**2. "Why no EOD exit?"** Because the run never reaches 15:20. At the default
`tickMs = 100`, 600 ticks is only **60 seconds** of session (09:20:00 → 09:21:00).
Two ways to reach the close:

```bash
make fullday S=gs5                       # the real thing: 2.19M ticks @ 10ms, ~17 s
./bin/run gs5 --tickMs 0 --ticks 600     # or compress the session into a short run
```

`tickMs = 0` squeezes the whole `startHour..endHour` window across however many
ticks you have — handy for exercising EOD/stop-loss cheaply.

**3. A resting leg only fills when someone LIFTS YOUR OFFER.** V5/V6 entry legs
rest *at the ask*, and the exit block chases them back to the ask every tick — the
book's own bid can never reach them. `liquidity` is the per-tick chance an
aggressive buyer crosses. At `liquidity = 0` the strategy correctly rests forever
and never takes a position. In tests that event is `h.hitResting(sym)`; moving the
quote will **not** fill a passive leg.

## Layout

```
mock_api/          fake muTrade SDK — the thing that makes all of this possible
  sgContext.h        API2::SGContext + MockExchange (symbol registry, quote book,
                     matching engine, fill/cancel/reject callbacks)
  apiDataTypes.h     apiConstants.h  sharedDefines.h  api2UserCommands.h
  boost/shared_ptr.hpp   shim -> std::shared_ptr (no Boost install needed)
src/common/
  orderWrapper.h     OrderWrapper / OrderWrapperAPI / OrderId
harness/
  TestHarness.h      wires blocks, pumps callbacks, prices the chain
  Registry.h         gs1..gs5 + skew -> id, param suffix, block wiring
  Config.h           key=value configs
  SymbolMap.h        option-string <-> symbolId + static data
  MarketCsv.h        tick replay (columns located by NAME)
  MockClock.h        controllable session clock (interposes time())
  LogStamp.h         microsecond timestamps on the strategy's stderr
  Assert.h           tiny TEST/CHECK framework
configs/           gs1.cfg .. gs5.cfg, skew.cfg   (generated)
tools/             run.cpp  gen_ticks.cpp  gen_configs.py
tests/             test_smoke.cpp  test_gs5.cpp
```

### Why `src/common/orderWrapper.h` sits in that odd place

`includes/CircularOrderPool.h` hardcodes `#include <../src/common/orderWrapper.h>`
— an **angle** include of a **relative** path, resolved against each `-I` dir. With
`-I mock_api` that lands exactly at `mock_api/../src/common/`. The layout is
dictated by production code we do not touch. Don't "tidy" it away.

## How it drives the strategy

`StrategyBase` overrides `onTimerEvent` / `onMarketDataEvent` / `onFilled` / … as
**private** members. C++ checks access against the *static* type, so calling them
through an `API2::SGContext*` still dispatches to those private overrides. That is
how the harness pumps events with no edit to production code — `drive()` is
bypassed, not modified.

Fills are **deferred, not synchronous**. Filling inside `newOrder()` would be
wrong: `OrderEngine::place()` only calls `pm.registerOrder(handle, …)` *after*
`_placeOne()` returns, so an immediate `onFilled` would hand `PositionManager` a
fill for a handle it has never seen. `MockExchange` parks the order and delivers
callbacks in `match()`, once the place pipeline has unwound — and `match()` loops,
because a fill can drive `_afterFill -> _placeAll -> more orders`.

## The one production line added

`includes/StrategyBase.h` gained a read-only `tagOfOrder(OrderId*)`. The order tag
(`entry_ce`, `squareoff`, …) lives only in the private `Rec` and nothing exposed
it, so the blotter could not label fills. It implicitly overrides a virtual
declared in the mock `SGContext`; against the real SDK (which has no such virtual)
it is simply an unused public accessor. It touches no state and cannot change
runtime behaviour.

## Adding a strategy

1. `#include` its four block headers in `harness/Registry.h`
2. Add one line to `registry()` (id, param suffix, anchor field(s), block types)
3. `python3 tools/gen_configs.py <key>`

No change to the runner.