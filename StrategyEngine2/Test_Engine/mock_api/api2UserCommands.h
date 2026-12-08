#pragma once
/**
 * includes_Test/mock_api/api2UserCommands.h
 *
 * Stand-in for muTrade's api2UserCommands.h — offline unit tests only.
 * includes/StrategyBase.h includes it, but every command type it needs
 * (StrategyParameters, UserParams, AccountDetail, OrderConfirmation) is
 * declared in mock_api/sgContext.h, so this only forwards the constants.
 */
#include "apiDataTypes.h"
#include "apiConstants.h"
