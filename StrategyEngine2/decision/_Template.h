#pragma once
/**
 * decision/_TEMPLATE.h
 *
 * COPY THIS. Rename class to YourStrategyDecision.
 *
 * Receives all signals for your strategy (sorted by priority).
 * Returns concrete orders. This is the ONLY place order details
 * (qty, side, waitForFill) are decided.
 *
 * Signal priority order (highest first):
 *   EXIT_*   (100) → squareoff signals
 *   HEDGE    ( 50) → risk management
 *   ENTRY    ( 10) → new position signals
 *   INFO     (  0) → ignored here
 */
#include "../includes/StrategyBase.h"
#include "../includes/IBlock.h"

class YourStrategyDecision : public IDecisionBlock {
public:
    YourStrategyDecision() = default;

    int  strategyId() const override { return 0; /* YOUR_STRATEGY_ID */ }
    void readParams(StrategyBase& sb) override {}
    void onSetup(StrategyContext& ctx) override {}

    std::vector<OrderReq> decide(const std::vector<Signal>& signals,
                                  const std::vector<Position>& positions,
                                  StrategyContext& ctx) override {

        std::vector<OrderReq> orders;

        for (const auto& sig : signals) {
            switch (sig.type) {

            case SignalType::ENTER_STRADDLE:
                // orders.push_back({ strategyId(), _ceSym, -1, 0, 0, true, "entry_ce" });
                // orders.push_back({ strategyId(), _peSym, -1, 0, 0, true, "entry_pe" });
                break;

            case SignalType::FORWARD_HEDGE:
                // orders.push_back({ strategyId(), _ceSym, +1, qty, 0, false, "hedge" });
                break;

            case SignalType::REVERSE_HEDGE:
                // orders.push_back({ strategyId(), _ceSym, -1, qty, 0, false, "hedge" });
                break;

            default:
                break;
            }
        }

        return orders;
    }
};