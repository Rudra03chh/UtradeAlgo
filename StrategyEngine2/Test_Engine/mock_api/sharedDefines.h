#pragma once
/**
 * includes_Test/mock_api/sharedDefines.h
 *
 * Stand-in for muTrade's sharedDefines.h — offline unit tests only.
 * includes/Signals.h includes it but uses nothing from it beyond the base
 * scalar typedefs, so this just forwards them.
 */
#include "apiDataTypes.h"
