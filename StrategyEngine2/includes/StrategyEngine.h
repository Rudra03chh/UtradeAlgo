#pragma once

/**
 * includes/StrategyEngine.h
 *
 * Single umbrella include for writing a strategy block (signal/hedge/
 * decision/exit). Pulls in the full public surface a block actually needs:
 *
 *   #include "../includes/StrategyEngine.h"
 *
 * instead of hand-picking individual headers. Every header here is
 * #pragma once, so this is safe to use alongside files that still include
 * StrategyBase.h/IBlock.h etc. directly (existing strategy files are NOT
 * required to switch to this) — no ODR risk, no include-order requirement.
 *
 * What's inside:
 *   StrategyBase.h      StrategyBase, StrategyContext, OrderEngine::place.
 *                        Transitively brings in OrderReq.h, Signals.h,
 *                        PositionManager.h, SignalQueue.h, InternalNetter.h,
 *                        GreeksComp.h, PortfolioGreeks.h, OrderSnapshot.h,
 *                        TradingCalender.h, CircularOrderPool.h — a block
 *                        never needs to include any of those directly.
 *   IBlock.h             ISignalBlock / IHedgeBlock / IDecisionBlock /
 *                        IExitBlock + SignalMeta.
 *   PositionLogger.h     LogTree namespace + PositionLogger class (trade/
 *                        position file logging, restart recovery).
 *   PositionStateLog.h   PersistedPosition POD + small parse helpers,
 *                        used by multi-day/restart-recoverable strategies.
 *   ExpiryUtil.h         Current monthly expiry (last Tuesday) computation.
 *   IVCurve.h            DTE x ATM-IV-bucket mean/std curve lookup, for
 *                        skew/mean-reversion-style strategies.
 *
 * If a new strategy needs something outside this list (e.g. Candle.h /
 * Indicators.h for candle-based signals), include that specific header
 * directly alongside this one — this file is meant to cover the common
 * case, not to be exhaustive of every optional header in includes/.
 */

#include "StrategyBase.h"
#include "IBlock.h"
#include "PositionLogger.h"
#include "PositionStateLog.h"
#include "ExpiryUtil.h"
#include "IVCurve.h"
