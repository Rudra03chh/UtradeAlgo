#pragma once
/**
 * includes_Test/mock_api/apiConstants.h
 *
 * Stand-in for muTrade's apiConstants.h — offline unit tests only.
 * See mock_api/apiDataTypes.h for the rationale.
 *
 * Values are arbitrary but MUST stay distinct within each group: the mock
 * exchange keys behaviour off OrderMode (buy vs sell) and OrderValidity
 * (IOC cancels its unfilled remainder, DAY rests in the book).
 */
#include "apiDataTypes.h"

namespace API2 {
namespace CONSTANTS {

// ── Order mode ────────────────────────────────────────────────────────────────
constexpr DATA_TYPES::OrderMode CMD_OrderMode_BUY  = 1;
constexpr DATA_TYPES::OrderMode CMD_OrderMode_SELL = 2;

// ── Order type ────────────────────────────────────────────────────────────────
constexpr DATA_TYPES::OrderType CMD_OrderType_LIMIT  = 1;
constexpr DATA_TYPES::OrderType CMD_OrderType_MARKET = 2;

// ── Order validity ────────────────────────────────────────────────────────────
constexpr DATA_TYPES::OrderValidity CMD_OrderValidity_DAY = 1;
constexpr DATA_TYPES::OrderValidity CMD_OrderValidity_IOC = 2;

// ── Strategy response / risk status ───────────────────────────────────────────
constexpr DATA_TYPES::ResponseType    RSP_ResponseType_STRATEGY_RUNNING = 1;
constexpr DATA_TYPES::RiskStatus      RSP_RiskStatus_SUCCESS            = 0;

constexpr DATA_TYPES::StrategyComment RSP_StrategyComment_USER_INPUT                        = 1;
constexpr DATA_TYPES::StrategyComment RSP_StrategyComment_STRATEGY_COMPLETED_SUCCESSFULLY   = 2;
constexpr DATA_TYPES::StrategyComment RSP_StrategyComment_STRATEGY_ERROR_STATE              = 3;

} // namespace CONSTANTS
} // namespace API2
