#pragma once
/**
 * includes_Test/mock_api/apiDataTypes.h
 *
 * Stand-in for muTrade's apiDataTypes.h, for OFFLINE UNIT TESTS ONLY.
 *
 * The real header ships with the muTrade SDK and is not part of this repo, so
 * nothing here compiles off the trading box. This file (and its siblings in
 * mock_api/) declares just enough of the API2 surface that the REAL
 * includes/StrategyBase.h and the REAL signal/decision/exit/hedge blocks
 * compile and run unchanged against a simulated exchange.
 *
 * Only symbols the strategy code actually touches are defined. If a compile
 * fails here after an SDK upgrade, add the missing symbol rather than
 * modifying production code.
 */
#include <cstdint>
#include <string>

using SIGNED_LONG   = int64_t;
using UNSIGNED_LONG = uint64_t;
using BIGDECIMAL    = double;

namespace API2 {

namespace DATA_TYPES {
    using OrderMode     = int;
    using OrderType     = int;
    using OrderValidity = int;
    using RiskStatus    = int;
    using ResponseType  = int;
    using StrategyComment = int;
}

/**
 * Static contract data. StrategyBase reads exactly these fields:
 *   strikeOf()          -> strikePrice        (PAISE, so 23500.00 -> 2350000)
 *   expOf()             -> maturityYearmon    (YYYYMM) + maturityDay (DD)
 *   dteYearsOf()        -> maturityYearmon + maturityDay
 *   instrumentNameOf()  -> scripName, else instrumentName (first space-delimited token)
 *   symbolNameOf()      -> symbol             (must end in "CE"/"PE" for optionRightOf)
 */
struct SymbolStaticData {
    SIGNED_LONG strikePrice     = 0;   // paise
    int         maturityYearmon = 0;   // YYYYMM
    int         maturityDay     = 0;   // DD
    std::string symbol;                // e.g. "NIFTY26JUN23500CE"
    std::string scripName;             // e.g. "NIFTY"
    std::string instrumentName;        // e.g. "OPTIDX"
    int         marketLot       = 1;
};

} // namespace API2
