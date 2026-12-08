#pragma once
/**
 * exit/_TEMPLATE.h — Exit block template
 * ══════════════════════════════════════════
 * COPY THIS. Rename class to YourStrategyExit.
 *
 * Return true from any method to trigger full square-off.
 * StrategyBase will: cancel pending → close all positions → stop strategy.
 *
 *   shouldExitOnTimer — EOD time, daily loss cap    (every 500ms)
 *   shouldExitOnFill  — stop-loss, profit target    (after every fill)
 *   shouldExitOnTick  — price breach, vol spike     (every tick — keep fast)
 */
#include "../includes/StrategyBase.h" 
#include "../includes/IBlock.h"

class YourStrategyExit : public IExitBlock {
public:
    YourStrategyExit() = default;

    int  strategyId() const override { return 0; }
    void readParams(StrategyBase& sb) override {}
    void onSetup(StrategyContext& ctx) override {}

    bool shouldExitOnTimer(const std::vector<Position>& pos,
                            StrategyContext& ctx) override {
        if (pos.empty()) return false;
        // return ctx.timeReached(_p.exitHour, _p.exitMin);
        return false;
    }

    bool shouldExitOnFill(const FillInfo& f,
                           const std::vector<Position>& pos,
                           StrategyContext& ctx) override {
        // double pnl = _computePnL(pos, ctx);
        // return pnl < -_p.maxLossPoints;
        return false;
    }

    bool shouldExitOnTick(SIGNED_LONG sym,
                           const std::vector<Position>& pos,
                           StrategyContext& ctx) override {
        return false;
    }

private:
    // Compute unrealised PnL across all positions
    double _computePnL(const std::vector<Position>& pos,
                        StrategyContext& ctx) const {
        double pnl = 0.0;
        for (const auto& p : pos) {
            double live = ctx.ltp(p.sym);
            if (live <= 0) continue;
            double per = p.netQty < 0
                ? (p.avgEntryPx - live)   // short position
                : (live - p.avgEntryPx);  // long position
            pnl += per * std::abs(p.netQty);
        }
        return pnl;
    }
};