#pragma once
/**
 * signal/_TEMPLATE.h — Signal block template
 * ═══════════════════════════════════════════
 * COPY THIS. Rename class to YourStrategySignal.
 *
 * QUANT WRITES:
 *   readParams()  — one line: YS::readParams(sb, _p)
 *   onSetup()     — subscribe symbols, build pools
 *   onTick()      — return orders when entry conditions met
 *   onCandle()    — optional: candle-based entry logic
 */
#include "../includes/StrategyBase.h"
#include "../includes/IBlock.h"
// #include "../strategies/YourStrategy/frontend_params.h"
// #include "../strategies/YourStrategy/id.h"

class YourStrategySignal : public ISignalBlock {
public:
    YourStrategySignal() = default;

    int strategyId() const override {
        return 0; // YOUR_STRATEGY_ID
    }

    // ── One line reads all params automatically ───────────────────────────────
    void readParams(StrategyBase& sb) override {
        // YS::readParams(sb, _p);
        // if (_p.symbolId == 0) sb.failInit("symbol not set");
    }

    // ── Subscribe symbols + build pools ──────────────────────────────────────
    void onSetup(StrategyContext& ctx) override {
        // std::string expiry = ctx.epochToYYYYMMDD(_p.expiryEpoch);
        // _sym = ctx.subscribeInstrument(ctx.futuresStr("NIFTY", expiry));
        // ctx.buildOrderPool(strategyId(), _sym, false, _p.account); // SELL
        // ctx.buildOrderPool(strategyId(), _sym, true,  _p.account); // BUY
    }

    // ── Return orders on every tick ───────────────────────────────────────────
    // Empty vector = no action this tick.
    // waitForFill=true (default) = skip if sym has pending order.
    // limitPx=0 = auto-use best bid/ask.
    std::vector<OrderReq> onTick(SIGNED_LONG sym, StrategyContext& ctx) override {
        // if (!ctx.pastTime(_p.entryHour, _p.entryMin)) return {};
        // if (ctx.netQty(strategyId(), _p.symbolId) != 0) return {};
        // return {{ strategyId(), _p.symbolId, +1, 0, 0, true, "entry" }};
        return {};
    }

    // ── Optional: return orders when a candle closes ──────────────────────────
    std::vector<OrderReq> onCandle(int periodMin, const Candle& c,
                                    StrategyContext& ctx) override {
        // if (periodMin != 3) return {};
        // if (c.close <= c.open) return {};
        // return {{ strategyId(), _p.symbolId, +1, 0, 0, true, "candle_entry" }};
        return {};
    }

    // ── Expose shared state to hedge + exit blocks ────────────────────────────
    // const YS::Params& params() const { return _p; }

private:
    // YS::Params _p;
    // SIGNED_LONG _activeSym = 0;
};