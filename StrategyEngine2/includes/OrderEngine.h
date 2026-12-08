#pragma once
/**
 * includes/OrderEngine.h
 * Groups orders into bursts, places them, tracks pending per symbol.
 * Quant never calls this directly — StrategyBase drives it.
 */
#include "OrderReq.h"
#include "PositionManager.h"
#include <set>
#include <map>
#include <unordered_map>
#include <vector>

class StrategyBase;  // forward declare
class PositionManager;  // forward declare

class OrderEngine {
public:

    // ── Canonical pool key ────────────────────────────────────────────────────
    // Unique per (strategyId, symbol, side).
    // Two strategies trading the same symbol get different keys.
    // Same strategy trading two different symbols also get different keys.
    static int poolKey(int strategyId, SIGNED_LONG sym, bool isBuy) {
        // Combine strategyId (1-99) and sym (up to ~9 digits) into unique int
        int64_t key = ((int64_t)strategyId * 100003LL
                       + (sym % 100003LL)) * 2LL
                      + (isBuy ? 0 : 1);
        return (int)(key & 0x7FFFFFFF);  // keep positive
    }

    // ── Place a batch of orders ───────────────────────────────────────────────
    // Groups consecutive same-strategyId + different-symbol pairs as bursts.
    // Resolves limitPx=0 to best bid/ask automatically.
    void place(const std::vector<OrderReq>& orders,
               StrategyBase&              sb,
               PositionManager&           pm,
               const std::map<int,int>&   lotSizes);

    // Cancel all live orders for one strategy
    void cancelAll(int strategyId, StrategyBase& sb);

    // Callbacks from StrategyBase
    void onFill  (OrderHandle h) { _releasePending(h); }
    void onCancel(OrderHandle h) { _releasePending(h); }

    bool hasPending(SIGNED_LONG sym) const {
        auto it = _pendingBySym.find(sym);
        return it != _pendingBySym.end() && !it->second.empty();
    }

private:
    std::unordered_map<SIGNED_LONG, std::set<OrderHandle>> _pendingBySym;
    std::unordered_map<OrderHandle, int>                   _hToSid;

    void _trackPending(OrderHandle h, SIGNED_LONG sym, int sid) {
        _pendingBySym[sym].insert(h);
        _hToSid[h] = sid;
    }

    void _releasePending(OrderHandle h) {
        for (auto& [sym, s] : _pendingBySym) {
            auto it = s.find(h);
            if (it != s.end()) { s.erase(it); break; }
        }
        _hToSid.erase(h);
    }
};