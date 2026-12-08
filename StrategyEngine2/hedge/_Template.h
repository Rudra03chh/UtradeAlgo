#pragma once
/**
 * hedge/_TEMPLATE.h — Hedge block template
 * ══════════════════════════════════════════
 * COPY THIS. Rename class to YourStrategyHedge.
 *
 * RULES:
 *   waitForFill MUST be false in all returned orders.
 *   Use cooldown to avoid order spam on every tick.
 *   Hedge fires on EVERY market tick — keep it fast.
 */
#include "../includes/StrategyBase.h"
#include "../includes/IBlock.h"
// #include "../signal/YourStrategy.h"  // for shared params + active symbols

class YourStrategyHedge : public IHedgeBlock {
public:
    // explicit YourStrategyHedge(const YourStrategySignal& signal)
    //     : _p(signal.params()), _signal(signal) {}
    YourStrategyHedge() = default;

    int  strategyId() const override { return 0; }
    void readParams(StrategyBase& sb) override {}  // shared via signal
    void onSetup(StrategyContext& ctx) override {}

    std::vector<OrderReq> onTick(SIGNED_LONG sym, StrategyContext& ctx) override {
        // Guard: only hedge when position exists
        // if (ctx.netQty(strategyId(), _activeSym) == 0) return {};

        // Cooldown guard
        // if (ctx.nowMs() - _lastHedgeMs < _p.hedgeCooldownSec * 1000LL) return {};

        // Compute hedge condition here...

        // Return hedge orders with waitForFill=false
        // return {{ strategyId(), _hedgeSym, +1, 0, 0, false, "hedge" }};
        return {};
    }

private:
    // const YS::Params& _p;
    // const YourStrategySignal& _signal;
    int64_t _lastHedgeMs = 0;
};