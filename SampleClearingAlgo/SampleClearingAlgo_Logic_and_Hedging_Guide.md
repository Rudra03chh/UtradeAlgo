# SampleClearingAlgo Logic and Hedging Guide

`SampleClearingAlgo` is a portfolio liquidation strategy with an optional
synthetic-forward delta hedge. It reads an existing futures and options
portfolio from a CSV file, reconstructs the instruments and positions,
calculates portfolio prices and Greeks, and then closes the positions in
proportional batches when its executable portfolio-value threshold is met.

Before a liquidation batch, the algo may hedge directional exposure when the
portfolio is large, gamma is material, and the `delta / gamma` point is outside
the configured band. The hedge does **not** directly neutralize gamma. It uses
a same-strike call/put synthetic forward to change portfolio delta while adding
approximately zero net option gamma and vega.

This guide documents the code currently in `sampleClearingAlgo.cpp` and
`sampleClearingAlgo.h`, including its runtime behavior, formulas, inputs,
orders, callbacks, build process, and known implementation risks.

> Trading safety: this code sends real orders through the muTrade API when
> loaded in a live environment. Validate the portfolio file, quantities,
> contract units, frontend blob, account, and hedge parameters in a controlled
> environment before enabling `Run`.

## 1. What the algo does

The strategy is designed to clear an already-existing portfolio rather than
open a new directional or volatility trade.

At a high level it:

1. Reads frontend configuration.
2. Loads a portfolio CSV identified by trader name and file name.
3. Creates every future, call, and put instrument in that portfolio.
4. Stores the signed positions and their reference prices.
5. Calculates executable portfolio PnL, spread cost, total quantity, delta,
   gamma, theta, vega, and `delta / gamma` points.
6. Waits for `Run=true`, valid prices, no outstanding confirmation mismatch,
   and the configured threshold condition.
7. Optionally sends a synthetic-forward hedge when all hedge gates pass.
8. Otherwise closes every open portfolio leg in proportional batches.
9. Updates the remaining position and realized component after fills.
10. Repeats until every `mp[i]->position` is zero, then terminates.

The core decision in `onDefaultEvent()` is:

```text
portfolio flat
  -> terminate successfully

portfolio not flat
  -> if large position
     and Forward Hedging enabled
     and |gamma| above threshold
     and delta/gamma point requires a hedge
     and hedge toggle enabled
       -> send synthetic-forward hedge
     else
       -> send proportional square-off orders
```

This means the hedge is a temporary risk adjustment during liquidation. It is
not a separate alpha strategy and it is not the final portfolio-clearing step.

## 2. Source files

```text
src/SampleClearingAlgo/
├── CMakeLists.txt
├── externalInterface.cpp
├── params.txt
├── params.out
├── sampleClearingAlgo.h
└── sampleClearingAlgo.cpp
```

Additional headers used by this target include:

- `../common/common.h`
- `../common/orderWrapper.h`
- `Greeks/GreeksCalc.h`
- Vendor API headers under `includes/`

The class is named `SBA::Bidding`, although its current behavior is portfolio
clearing and forward hedging. The long bidding-strategy comment at the bottom
of `sampleClearingAlgo.h` describes older generic bidding behavior and does not
accurately summarize the active clearing logic.

## 3. Platform entry points and startup

`externalInterface.cpp` exports three C entry points:

| Function | Purpose |
|---|---|
| `getDriver(void*)` | Calls `SBA::Bidding::bidDriver()` |
| `getFrontEndDesign()` | Returns the embedded frontend schema |
| `getVersion()` | Returns `API2_VERSION_STRING` |

`bidDriver()` performs the platform registration:

```cpp
API2::StrategyParameters* sgParams =
    (API2::StrategyParameters*)params;
boost::shared_ptr<API2::SGContext> obj(new SBA::Bidding(sgParams));
obj->reqStartAlgo(true, false);
API2::SGContext::registerStrategy(obj);
obj->reqTimerEvent(1000000);
```

The constructor then:

1. Calls `setInternalParameters()`.
2. Calls `registerSymbols()`.
3. Loads and creates the portfolio instruments.
4. Creates the option-chain strike list used for ATM hedging.
5. Selects the earliest expiry in the portfolio for the synthetic forward.
6. Validates the manual hedge strike when applicable.
7. Registers the market ID for algo-ID configuration.
8. Reads the algo ID using block `SAMPLE_BIDDING`, file
   `SampleBidding.txt`, and suffix `_ALGO_ID`.

`onMarketDataEvent()` is empty. Active evaluation is timer-driven through
`onTimerEvent()`.

## 4. Frontend parameters

### 4.1 Parameters actually read by the C++ code

`setInternalParameters()` reads these exact keys:

| Frontend key | Internal field | Conversion or purpose |
|---|---|---|
| `SYMBOL LEG1` | `symbolLeg_1` | Reference instrument used during initialization and algo-ID setup |
| `Acc Detail 1` | `account` | Account passed to order wrappers |
| `Trader Name` | `name` | Directory component for the portfolio CSV |
| `File Name` | `filename` | Portfolio filename without `.csv` |
| `singleOrderLimit` | `singleOrderLimit` | Maximum lots per hedge or liquidation batch |
| `Run` | `run` | Master execution switch |
| `Forward Hedging` | `forward_hedge` | Enables the optional synthetic-forward path |
| `ATMToggle` | `AtmToggle` | Use computed ATM strike when true; use manual `Strike` when false |
| `Strike` | `Strike` | Manual hedge strike in rupees; multiplied by 100 for contract lookup |
| `UpHedge Limit` | `up_hedge_point` | Lower `delta/gamma` band boundary after division by 100 |
| `DownHedge Limit` | `down_hedge_point` | Upper `delta/gamma` band boundary after division by 100 |
| `UpHedge PO Change` | `up_po_change` | Inward target offset after a lower-bound breach |
| `DownHedge PO Change` | `down_po_change` | Inward target offset after an upper-bound breach |
| `Gamma Threshold` | `gamma_threshold` | Hedge gate after division by 100 |
| `Ref IV` | `ref_iv` | Optional fixed IV after division by 100; zero means calculate implied IV |
| `Threshold` | `threshold` | Multiplied by 10 before the liquidation gate comparison |

The names `UpHedge Limit` and `DownHedge Limit` are counterintuitive in the
implementation. The code requires:

```text
DownHedge Limit > UpHedge Limit
```

Therefore this guide calls `UpHedge Limit` the lower boundary and
`DownHedge Limit` the upper boundary.

### 4.2 Display-only values

The algo calculates and sends these values to frontend custom display fields:

- `delta`
- `gamma`
- `theta`
- `vega`
- `Ask`
- `Bid`
- `LTP`
- `Tot Qty`
- `MTM`
- `Price Found`
- `Points`
- `HedgeStrike`

They are not treated as strategy inputs by `setInternalParameters()`.

`display_greeks()` formats delta, gamma, theta, vega, and points after
multiplying them by 100; gamma is also displayed as an absolute value. The
custom `Price Found` display reads `_params.Price_found`, but the live pricing
functions update a different variable named `flag_price_found`. As written,
the displayed field remains at its default false value even when prices are
available.

`HedgeStrike` also has inconsistent display units: the ATM path stores the
strike in paise, while the manual path stores the frontend `Strike` value in
rupees.

### 4.3 Important schema mismatch

The runtime frontend is the 1,731-byte array embedded directly in
`externalInterface.cpp`. It contains the keys the C++ code expects, including:

- `ATMToggle`
- `HedgeStrike`
- `UpHedge Limit`
- `DownHedge Limit`
- `UpHedge PO Change`
- `DownHedge PO Change`
- `Strike`

The checked-in `params.txt` and generated `params.out` are older and do not
match that embedded schema. For example, they use `Up Point Limit` and
`Down Point Limit`, while the code reads `UpHedge Limit` and
`DownHedge Limit`. They also omit several current hedge fields.

Do not regenerate and replace the embedded blob from the current `params.txt`
without first reconciling the text schema with `setInternalParameters()`.
Doing so would silently leave several parameters at default values or cause
initialization validation to fail.

The embedded schema declares several controls as `FLOAT`, but
`setInternalParameters()` reads them into `SIGNED_LONG` temporaries before
scaling. This includes the hedge limits, gamma threshold, reference IV, and
threshold. Confirm that the deployed API version performs the expected numeric
conversion; a strict type match would make `FILL_PARAMS` return an error.

## 5. Portfolio CSV

### 5.1 Location

The algo constructs this hard-coded path:

```text
/home/Neo/Utrade/muTrade-1.0.0-Linux_I2_converge/
  mnt/qa_team/mnt_NEOTRDBO/<Trader Name>/<File Name>.csv
```

`Trader Name` and `File Name` come from the frontend.

### 5.2 Row format

Each non-empty row must have five or six comma-separated fields:

```text
underlying,expiry,strike,option_type,position[,reference_price]
```

| Column | Expected meaning |
|---|---|
| `underlying` | Exchange underlying name used in the contract descriptor |
| `expiry` | `YYYYMMDD` |
| `strike` | Contract strike in paise for options |
| `option_type` | `CE`, `PE`, or `XX`; `XX` is treated as a future |
| `position` | Signed unit quantity; positive is long, negative is short |
| `reference_price` | Optional rupee price; multiplied by 100 internally |

Example shape:

```csv
NIFTY,20261231,2500000,CE,-150,125.50
NIFTY,20261231,2500000,PE,-150,110.25
NIFTY,20261231,0,XX,75,25210.00
```

If reference price is omitted, the instrument's close price becomes the
reference. The code removes spaces from every CSV cell.

The initial position-multiple check uses the lot size of `SYMBOL LEG1` for
all rows. The actual market lot is loaded separately after each portfolio
instrument is created. A mixed portfolio whose instruments have different lot
sizes therefore requires extra validation outside the current implementation.

### 5.3 Internal portfolio representation

Every CSV row becomes an allocated `inst_params` object stored in `mp[index]`:

```cpp
struct inst_params {
    std::string name;
    std::string expiry;
    std::string option_type;
    SIGNED_LONG position;
    SIGNED_LONG strike;
    SIGNED_LONG lot_size;
    SIGNED_LONG price;
};
```

For each index the algo also stores:

- `Instrument[index]`
- `MarketData[index]`
- `Position[index]`
- A buy and sell `OrderWrapper` pair in `OrderWrapper[index]`
- A `strike_match` entry keyed by `strike + expiry + option type`

`mp[index]->position` is the main live remaining-position value used by
Greeks, order generation, total quantity, and the flat check.

## 6. Instrument and price discovery

### 6.1 Portfolio instruments

`create_Instruments()` creates contract descriptors as follows:

```text
Future: DEFAULT ESMNSE <name> <expiry>
Call:   DEFAULT ESMNSE <name> <expiry> <strike> C
Put:    DEFAULT ESMNSE <name> <expiry> <strike> P
```

It subscribes market data, obtains the real market lot, assigns a close price
when the CSV did not supply a reference price, and creates both buy and sell
order wrappers.

### 6.2 Synthetic underlying price

For each underlying/expiry, `get_underlying_price()`:

1. Uses `get_future_price()` to locate a future contract file in
   `/home/Neo/algo_utilities/InstrumentList/`.
2. Chooses the nearest future expiry that is not earlier than the requested
   expiry.
3. Reads the future LTP.
4. Opens an option-list file named `<underlying><DDMMMYY>.txt`.
5. Selects the strike nearest to the future LTP.
6. Creates the call and put at that strike.
7. Computes:

```text
synthetic underlying = call LTP - put LTP + strike
```

The calculation uses rupee call/put prices and a rupee strike. It does not
apply an interest-rate discount factor.

Within `calculate_greeks()`, the result is cached by `underlying + expiry` in
`futures_price`. Consequently, Greek calculations reuse the first cached
underlying value instead of refreshing it every timer cycle. `atmstrike()`
calls `get_underlying_price()` directly and can obtain a newer value.

### 6.3 Hedge strike list

`create_option_chain()` reads:

```text
/home/Neo/algo_utilities/ConfigList/<underlying>.txt
```

It treats the first parsed number as an anchor strike and the second as the
strike step, then creates 61 strike values:

```text
anchor - 40 * step  ...  anchor + 20 * step
```

`atmstrike()` calculates the current synthetic underlying, converts it to
paise, and selects the closest value from this list.

The hedge expiry is the lexicographically smallest portfolio expiry returned
by `get_min_expiry_date()`. This works as a chronological minimum when every
expiry is in `YYYYMMDD` format.

## 7. Portfolio valuation

The algo tracks a realized component named `fix_mtm` and several live
portfolio values. Prices are stored in paise unless divided by 100.

### 7.1 Executable liquidation value in `portfolio_ask()`

For each open leg:

```text
long position:  (current bid - reference price) * quantity
short position: (reference price - current ask) * quantity
```

The function adds `fix_mtm`. Despite the name `portfolio_ask`, this is the
most relevant executable liquidation PnL estimate because it marks longs at
the bid and shorts at the ask.

If either best bid or best ask is zero for any leg, it sets
`flag_price_found=false` and returns `1e7` as a sentinel.

### 7.2 Opposite-side value in `portfolio_bid()`

For each leg:

```text
long position:  (current ask - reference price) * quantity
short position: (reference price - current bid) * quantity
```

This uses the opposite side of the spread from the actual square-off path.

### 7.3 LTP value in `portfolio_ltp()`

```text
long position:  (LTP - reference price) * quantity
short position: (reference price - LTP) * quantity
```

### 7.4 Spread amount in `portfolio_MTM()`

The frontend field named `MTM` is calculated as:

```text
sum(abs(best ask - best bid) * abs(Position[index]))
```

This is a bid/ask spread amount, not the usual marked-to-market portfolio PnL.
It also uses the separate `Position` map rather than the live
`mp[index]->position` value.

### 7.5 Threshold gate

`stop_condition()` performs:

```cpp
double ask = portfolio_ask();
ask /= 100;
return ask > _params.threshold;
```

The frontend `Threshold` value was already multiplied by 10 in
`setInternalParameters()`. Therefore the exact runtime comparison is:

```text
executable portfolio value in rupees > frontend Threshold * 10
```

The algo does not start a hedge or liquidation batch until this gate is true,
`Run` is true, prices are available, and its confirmation counters match.

## 8. Greek calculation

`calculate_greeks()` runs on every timer cycle.

### 8.1 Per-leg Greeks

For an option leg it obtains:

- Synthetic underlying price.
- Strike divided by 100 to convert paise to rupees.
- Option LTP divided by 100.
- Trading-time-to-expiry from `GreeksCalc::getTTM()`.
- Risk-free rate fixed at zero.
- Implied volatility from `GreeksCalc::impliedVolatility()`.

If `Ref IV` is non-zero, that fixed value replaces calculated implied
volatility.

The code then calculates per-unit Black-Scholes delta, gamma, theta, and vega.
A future (`option_type == "XX"`) gets delta `1` and zero values for the other
Greeks.

### 8.2 Portfolio aggregation

Every per-unit Greek is multiplied by the signed current position:

```text
portfolio delta = sum(leg delta * signed position)
portfolio gamma = sum(leg gamma * signed position)
portfolio theta = sum(leg theta * signed position)
portfolio vega  = sum(leg vega  * signed position)
```

Long option positions add positive gamma; short option positions add negative
gamma naturally because the signed position multiplies the positive per-unit
Black-Scholes gamma.

The displayed point measure is:

```text
points = portfolio delta / portfolio gamma
```

This is the code's control coordinate. The conventional first-order estimate
of the underlying move that would take delta to zero is `-delta / gamma`, with
the opposite sign. Configure and interpret the hedge limits according to the
implemented `delta / gamma` definition, not the conventional signed move-to-
neutral formula.

`calculate_greeks()` does not guard this display calculation when gamma is
zero, so the field can become infinite or NaN. The later hedge checks do have
an explicit gamma-zero branch.

## 9. What the hedge is hedging

The hedge changes **portfolio delta**, meaning directional exposure to a move
in the underlying.

Portfolio gamma is used in two ways:

1. `abs(gamma) > abs(Gamma Threshold)` enables the hedge path only for a
   sufficiently gamma-sensitive book.
2. `delta / gamma` converts current delta into the algo's point coordinate and
   determines how much delta must be added or removed.

The hedge instrument is a same-strike, same-expiry synthetic forward:

```text
Long synthetic forward  = BUY call + SELL put
Short synthetic forward = SELL call + BUY put
```

A long synthetic forward contributes approximately `+1` delta per unit. A
short synthetic forward contributes approximately `-1` delta per unit. At the
same strike and expiry, call and put gamma and vega largely cancel, so this
pair changes directional delta without intentionally adding a large new gamma
or vega position.

Therefore:

- The **risk being corrected** is directional delta.
- Gamma determines when the correction is relevant and how delta maps to the
  configured point band.
- The synthetic forward is chosen because it is approximately linear in the
  underlying.
- The algo does not directly flatten gamma. Gamma is reduced later by closing
  the original option positions.

## 10. Hedge trigger conditions

`onDefaultEvent()` calls `forwardHedging()` only when every condition below is
true:

```cpp
!checkQtyLessThanThreshold()
&& _params.forward_hedge
&& check_gamma_threshold()
&& !is_points_valid()
&& hedgingToggle
```

### 10.1 Portfolio-size condition

`checkQtyLessThanThreshold()` returns false when at least one value in the
`Position` map is greater than 20 lots in absolute terms:

```text
abs(position) > mp[0]->lot_size * 20
```

Thus the hedge path is intended only for a portfolio with at least one leg
larger than 20 lots.

### 10.2 Forward-hedging switch

`Forward Hedging` must be enabled.

### 10.3 Gamma threshold

The code requires:

```text
abs(portfolio gamma) > abs(configured gamma threshold)
```

### 10.4 Point-band condition

Let:

```text
P = delta / gamma
L = UpHedge Limit       // lower boundary in the implementation
U = DownHedge Limit     // upper boundary in the implementation
q = lotSize / gamma
```

`is_points_valid()` uses `q` to estimate the point change caused by one lot of
synthetic-forward delta. It returns false only for an out-of-band condition
that also satisfies its one-lot directional checks. Because gamma can be
positive or negative, the function has separate branches for positive and
negative `q`.

The exact false or hedge-required conditions are:

```text
q > 0:
  P > U and P - q > L
  P < L and P + q < U

q <= 0:
  P > U and P + q > L
  P < L and P - q < U
```

The practical outer triggers used by `forwardHedging()` are:

```text
P > U   upper boundary breach
P < L   lower boundary breach
```

### 10.5 Hedge toggle

If the calculated hedge is zero lots, `forwardHedging()` sets
`hedgingToggle=false`. A later non-zero calculation sets it back to true, but
the current `onDefaultEvent()` condition prevents re-entering
`forwardHedging()` while the flag is false. In that state the algo follows the
square-off branch.

## 11. Hedge target and quantity formula

### 11.1 Upper-bound breach

When:

```text
P > U
```

the desired inner target is:

```text
target = U - DownHedge PO Change
```

The required delta change is:

```text
hedge delta = (target - P) * gamma
```

### 11.2 Lower-bound breach

When:

```text
P < L
```

the desired inner target is:

```text
target = L + UpHedge PO Change
```

The same delta-change equation is used:

```text
hedge delta = (target - P) * gamma
```

This follows from the algo's approximation:

```text
new point = (current delta + hedge delta) / gamma
```

Solving for the hedge delta that produces the desired target gives the code's
formula.

### 11.3 Direction

```text
hedge delta > 0  -> long synthetic forward
hedge delta < 0  -> short synthetic forward
```

The code then converts the absolute delta amount to lots:

```cpp
double lotsRaw =
    (abs(hedgeDelta) + lotSize - 1) / lotSize;
SIGNED_LONG lots = (SIGNED_LONG)lotsRaw;

quantity = min(lots, singleOrderLimit) * lotSize;
```

The expression is intended as a ceiling-style conversion. Because it operates
on a `double` and then truncates to `SIGNED_LONG`, it is not a mathematically
exact `ceil()` for every fractional input.

### 11.4 Numerical example

Assume:

```text
delta D               = -600
gamma G               = -10
point P = D/G          = 60
lower boundary L       = -50
upper boundary U       = 50
DownHedge PO Change    = 10
lot size               = 50
singleOrderLimit       = 10 lots
```

`P=60` is above the upper boundary. The target is:

```text
target = 50 - 10 = 40
```

Required delta change:

```text
hedge delta = (40 - 60) * -10 = +200
```

The algo therefore buys a long synthetic forward for approximately 200 units,
or four 50-unit lots. The resulting approximate delta is `-400`, and:

```text
new point = -400 / -10 = 40
```

The example also shows why the forward direction cannot be inferred only from
whether the point is above or below the band: the sign of gamma matters.

## 12. Hedge strike and order construction

### 12.1 Strike selection

If `ATMToggle=true`, the algo chooses the option-chain strike closest to the
current synthetic underlying.

If `ATMToggle=false`, it uses:

```text
manual hedge strike in paise = Strike * 100
```

Manual strike validation requires:

- Deviation from the synthetic underlying not greater than 3%.
- Strike compatibility with the strike gap discovered from
  `fo_contract_stream_info.csv`.

The validation file is hard-coded as:

```text
/home/Neo/Utrade/muTrade-1.0.0-Linux_I2_converge/
  configs_bg/fo_contract_stream_info.csv
```

### 12.2 Contract pair

Both legs use the earliest expiry found in the portfolio:

```text
DEFAULT ESMNSE <underlying> <expiry> <hedge strike> C
DEFAULT ESMNSE <underlying> <expiry> <hedge strike> P
```

### 12.3 Long synthetic-forward order

```text
BUY call at best ask
SELL put at best bid
```

The two legs are submitted through one two-leg `OrderWrapperAPI` call with the
same quantity.

### 12.4 Short synthetic-forward order

```text
SELL call at best bid
BUY put at best ask
```

The algo requires all four best prices—call bid/ask and put bid/ask—to be
non-zero before either direction is sent.

### 12.5 Hedge fill tracking

Before sending, the algo maps each leg order ID to:

```text
<strike><expiry><CE or PE>, buy-or-sell flag
```

On a fill or partial fill:

1. It adds the strike to the internal portfolio if it was not already present.
2. A buy fill increases `mp[index]->position`.
3. A sell fill decreases `mp[index]->position`.

The new hedge position is therefore included in future Greek calculations and
eventual square-off orders.

The two-leg submission does not guarantee both legs receive equal fills. The
code processes each leg confirmation separately and has no explicit
post-submission imbalance repair if one leg fills and the other does not.

## 13. Portfolio square-off logic

If the hedge condition is not fully satisfied, `onDefaultEvent()` calls
`placeOrder()`.

### 13.1 Direction and price

For every remaining position:

| Current position | Closing order | Price |
|---|---|---|
| Negative or short | Buy | Best ask |
| Positive or long | Sell | Best bid |

This is an aggressive touch-price liquidation approach.

### 13.2 Proportional batching

`MaxCalc()` finds the largest remaining position measured in lots:

```text
maxLots = max(abs(position) / leg lot size)
```

The batch budget is:

```text
batchMaxLots = min(maxLots, singleOrderLimit)
```

For a leg with `legLots`, the code computes:

```text
legBatchLots = min(
    (batchMaxLots * legLots + maxLots / 2) / maxLots,
    legLots
)
```

The integer formula proportionally scales each leg relative to the largest
position and adds `maxLots/2` for rounding. This attempts to preserve the
portfolio's leg ratios while unwinding it in bounded batches.

Example:

```text
largest leg       = 100 lots
singleOrderLimit  = 20 lots
second leg        = 50 lots

largest batch ~= 20 lots
second batch  ~= 10 lots
```

### 13.3 Realized component and remaining position

On each fill or partial fill:

For a short being bought back:

```text
fix_mtm += fillQty * (reference price - fill price)
remaining short position += fillQty
```

For a long being sold:

```text
fix_mtm += fillQty * (fill price - reference price)
remaining long position -= fillQty
```

When every `mp[index]->position` becomes zero, `check()` returns true and the
strategy terminates successfully.

## 14. Timer cycle and order lifecycle

`onTimerEvent()` is the strategy's main loop.

```text
timer callback
  -> stop if terminated
  -> re-arm timer
  -> respect 30-second RMS-reject pause
  -> apply staged frontend modifications
  -> calculate prices and Greeks
  -> terminate if flat
  -> cancel existing square-off wrappers after 200 ms
  -> require threshold, Run, valid prices, and counter == count
  -> call onDefaultEvent()
       -> hedge or square off
```

### 14.1 Confirmation counters

- `counter` increments once for every single-leg square-off order submitted.
- `count` increments in `onConfirmed()`.
- A new action is allowed only when `counter == count`.

These counters track order confirmations, not completed fills. Hedge orders do
not increment `counter` in `forwardHedging()`, although their confirmations
can still reach `onConfirmed()`.

### 14.2 Order timeout behavior

When more than 200 milliseconds have elapsed since the last square-off order
submission, the timer calls `clearIdentifier()`, resets the start time, and
sets both counters to zero.

Despite its name, `clearIdentifier()` does not clear the identifier maps. It
calls `cancelOrder()` on both the buy and sell wrapper for every portfolio
instrument.

### 14.3 Reject behavior

`onNewReject()`, `onCancelRejected()`, and `onReplaceRejected()` call
`clearIdentifier()` and log an error. Their strategy-termination calls are
currently commented out.

`onRmsReject()` also cancels wrappers and sets a 30-second pause:

```cpp
pauseTime = steady_clock::now() + seconds(30);
```

During that interval the timer returns without further work.

## 15. Runtime parameter modification

`onCMDModifyStrategy()` parses the incoming values into `_modParams`, validates
them, and sets `_modify=true`. The next timer callback calls
`mapModifiedParameters()`.

The live-modifiable fields are:

- Threshold
- Gamma threshold
- Run
- Single-order limit
- Upper and lower point limits
- Upper and lower point offsets
- Forward-hedging switch
- ATM toggle
- Manual strike
- Reference IV
- Hedge strike display value

The trader name, portfolio filename, symbol, account, and already-created
instrument set are not replaced by `mapModifiedParameters()`.

## 16. Build and `.so` generation

### 16.1 Enable the target

The parent `src/CMakeLists.txt` currently has this line commented:

```cmake
# add_subdirectory(SampleClearingAlgo)
```

Enable it to make the target part of the parent build:

```cmake
add_subdirectory(SampleClearingAlgo)
```

The local `CMakeLists.txt` builds:

```cmake
add_library(SampleClearingAlgo MODULE
    externalInterface.cpp
    ../common/common.cpp
    sampleClearingAlgo.cpp
)
```

It also adds `FileHandle/` and `Greeks/` to the target include path.

### 16.2 Build only this target

From the repository root:

```bash
cmake -S . -B build_sample_clearing -DCMAKE_BUILD_TYPE=Release
cmake --build build_sample_clearing --target SampleClearingAlgo -j"$(nproc)"
```

The root CMake configuration writes the module to:

```text
bin/libSampleClearingAlgo.so
```

### 16.3 Validate the module

```bash
file bin/libSampleClearingAlgo.so
nm -D bin/libSampleClearingAlgo.so |
  rg "getDriver|getFrontEndDesign|getVersion"
ldd -r bin/libSampleClearingAlgo.so
readelf -Ws bin/libSampleClearingAlgo.so |
  rg "getDriver|getFrontEndDesign|getVersion"
```

Confirm that the platform entry points are exported and that required runtime
libraries can be resolved in the deployment environment.

Because the frontend blob is embedded in `externalInterface.cpp`, rebuilding
after editing only `params.txt` does not change the runtime frontend. The blob
must be regenerated and deliberately replaced after the schema mismatch has
been fixed.

## 17. External files and hard-coded paths

The strategy depends on files outside this source directory:

| Purpose | Path |
|---|---|
| Portfolio | `.../mnt/qa_team/mnt_NEOTRDBO/<trader>/<file>.csv` |
| Strike validation | `.../configs_bg/fo_contract_stream_info.csv` |
| Option-chain anchor and step | `/home/Neo/algo_utilities/ConfigList/<underlying>.txt` |
| Future and option descriptors | `/home/Neo/algo_utilities/InstrumentList/` |
| Algo ID | Platform configuration file `SampleBidding.txt` |

Several paths include a specific user and deployment directory. Moving the
module to another machine or muTrade installation requires either recreating
that exact layout or changing the source to use configurable paths.

## 18. Important implementation risks

The following behaviors are present in the current code and should be reviewed
before production use.

### 18.1 `Position` and `mp` can diverge

Fills update `mp[index]->position`, but the separate `Position[index]` map is
not updated. This affects:

- `checkQtyLessThanThreshold()`, which can keep using the initial positions.
- `portfolio_MTM()`, which multiplies spreads by the stale `Position` values.

The main Greek, total-quantity, flat, and square-off paths use `mp` and do see
fill changes.

### 18.2 Hedge-leg fill asymmetry

The synthetic forward is submitted as two legs, but fills are processed
independently. There is no explicit catch-up or rollback when only one leg
fills. A partial synthetic forward can leave unintended option delta, gamma,
and vega until the next cycle.

### 18.3 Hedge order tracking is replaced on every hedge

`forward_hedging_container.clear()` runs before each new hedge. If an older
hedge still has live confirmations, clearing this map can remove the metadata
needed to classify its later fills.

### 18.4 Gamma-zero display division

`calculate_greeks()` assigns `points = delta / gamma` without checking for
zero gamma. The hedge helper checks zero separately, but the display value can
still be invalid.

### 18.5 Cached underlying for Greeks

The `futures_price` cache prevents the synthetic underlying used for existing
Greek keys from refreshing each timer cycle. Greeks can therefore be computed
against an older underlying level.

### 18.6 Implied-volatility validation is disabled

The code that would replace non-finite implied volatility is commented out.
The iterative solver can return unstable values for bad prices, zero time, or
ill-conditioned inputs.

### 18.7 Confirmation gating is not fill gating

`counter == count` indicates that submitted square-off orders were confirmed,
not that they filled. Correct remaining-position behavior depends on fill and
partial-fill callbacks updating `mp` before the next batch.

### 18.8 Reject callbacks do not terminate

Reject handlers log and cancel wrappers, but their termination calls are
commented. The strategy can remain active and retry later.

### 18.9 Hard-coded paths and market assumptions

The code assumes a specific filesystem layout, `DEFAULT ESMNSE` contract
format, earliest-expiry hedging, and matching lot sizes. These assumptions are
not validated as one coherent portfolio policy.

### 18.10 Memory ownership

Portfolio rows are allocated with `new inst_params`, including dynamically
added hedge strikes, and are not explicitly deleted by this class.

### 18.11 Manual strike validation can use a different expiry

The hedge itself uses `forward_expiry`, the earliest expiry in the portfolio.
Manual strike validation calls `is_valid_strike()` with `mp[0]->expiry`. If the
first CSV row is not from the earliest expiry, the code can validate the strike
against one expiry and trade it on another.

### 18.12 Frontend status fields have inconsistent state and units

The custom `Price Found` output is not connected to `flag_price_found`, and
`HedgeStrike` is paise in ATM mode but rupees in manual mode. Operators should
not use those two displayed values as reliable execution evidence without
fixing the state assignment and unit normalization.

## 19. Worked end-to-end example

Assume the portfolio file contains a short call and short put, each 100 lots,
and the threshold/run gates are satisfied.

1. The constructor loads both rows and creates buy/sell wrappers.
2. The timer marks the short options using ask prices for executable
   liquidation value.
3. It calculates signed delta and gamma from the two short positions.
4. Suppose at least one leg is greater than 20 lots, gamma exceeds its
   threshold, and `delta/gamma` lies above the upper boundary.
5. The algo calculates an inward target and the required delta adjustment.
6. Depending on the sign of `(target - point) * gamma`, it sends either a long
   or short same-strike synthetic forward.
7. Hedge fills are added to the internal `mp` portfolio.
8. On a later cycle, if the hedge conditions no longer all pass, the algo
   calls `placeOrder()`.
9. The largest leg is capped at `singleOrderLimit`; other legs receive
   proportional batch quantities.
10. Short legs and any short hedge options are bought at ask. Long legs and
    any long hedge options are sold at bid.
11. Fill callbacks reduce the remaining signed positions and add realized
    value to `fix_mtm`.
12. The timer repeats until every `mp[index]->position` is zero.
13. The strategy cancels pending wrappers, sends the completed comment, and
    calls `reqTerminateStrategy()`.

## 20. Operational checklist

Before running the algo:

- [ ] Confirm the embedded frontend blob matches every key read by C++.
- [ ] Do not regenerate from the current stale `params.txt` without fixing it.
- [ ] Verify `SYMBOL LEG1` and the account.
- [ ] Verify trader and filename resolve to the intended portfolio CSV.
- [ ] Validate every CSV expiry, strike unit, option type, sign, and quantity.
- [ ] Verify every position is a valid multiple of its actual contract lot.
- [ ] Confirm reference prices are in rupees or intentionally omitted.
- [ ] Confirm external instrument/config directories exist.
- [ ] Confirm lower boundary `<` upper boundary despite their frontend names.
- [ ] Confirm PO-change values move the point target inward.
- [ ] Confirm gamma threshold and reference IV scaling.
- [ ] Confirm manual strike is in rupees and within the 3% validation limit.
- [ ] Confirm `singleOrderLimit` is a lot limit, not a unit limit.
- [ ] Validate the `Threshold * 10` behavior with a known portfolio example.
- [ ] Test positive-gamma and negative-gamma hedge direction separately.
- [ ] Test one-leg and partial hedge fills.
- [ ] Test partial square-off fills and cancellation after 200 ms.
- [ ] Test exchange reject, RMS reject, and the 30-second pause.
- [ ] Confirm `Position`/`mp` divergence is fixed or operationally accepted.
- [ ] Build in a fresh CMake directory and inspect exported symbols.
- [ ] Run in simulation before enabling `Run` in a live environment.

## 21. Function reference

| Function | Main responsibility |
|---|---|
| `setInternalParameters()` | Read and scale frontend parameters |
| `registerSymbols()` | Load portfolio, instruments, chain, expiry, and validate |
| `read_portfolio_csv()` | Parse the external position file |
| `create_Instruments()` | Subscribe contracts and create close wrappers |
| `create_option_chain()` | Build the allowed ATM strike list |
| `get_future_price()` | Locate and read the nearest suitable future |
| `get_underlying_price()` | Calculate call-put-parity underlying |
| `calculate_greeks()` | Calculate live values and signed portfolio Greeks |
| `portfolio_ask()` | Executable liquidation PnL using bid/ask |
| `portfolio_bid()` | Opposite-side portfolio value |
| `portfolio_ltp()` | LTP-based portfolio value |
| `portfolio_MTM()` | Aggregate bid/ask spread amount |
| `stop_condition()` | Apply the liquidation threshold gate |
| `check_gamma_threshold()` | Apply absolute gamma hedge gate |
| `is_points_valid()` | Check the delta/gamma band and one-lot movement |
| `atmstrike()` | Select nearest configured strike to synthetic underlying |
| `forwardHedging()` | Calculate and send the synthetic-forward delta hedge |
| `placeOrder()` | Send proportional portfolio square-off batches |
| `onTimerEvent()` | Drive the entire strategy state machine |
| `onDefaultEvent()` | Select hedge versus square-off |
| `onFilled()` | Apply hedge or liquidation fills |
| `onPartialFill()` | Apply partial fills using the same position logic |
| `onConfirmed()` | Advance the confirmation counter |
| `onRmsReject()` | Cancel square-off wrappers and pause for 30 seconds |
| `onCMDModifyStrategy()` | Validate and stage live frontend changes |
| `terminateStrategyComment()` | Add final comment and terminate the API strategy |

