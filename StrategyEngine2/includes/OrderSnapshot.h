#pragma once
/**
 * includes/OrderSnapshot.h
 *
 * Captures "at order time" context — spot, portfolio greeks, points-out
 * (delta/gamma), and the signal/reason that triggered the order — at the
 * moment a signal/hedge/exit block decides to EMIT an order-generating
 * signal. Read back later, typically by the exit block's onFill, so a
 * [TRADE] log line can show the state that JUSTIFIED the trade (what the
 * book looked like when the decision was made), not a fresh recompute at
 * fill time — which may happen much later and reflect a moved market.
 *
 * One snapshot per strategy id (not per symbol/leg): a single hedge/entry
 * decision usually spans multiple legs (CE+PE) placed together, and they
 * all share the same "at decision time" spot/greeks/signal context.
 *
 * Usage from any block (signal/hedge/exit), via StrategyContext:
 *   ctx.snapshotOrder(GAMMA_SHORT_V1_ID, spot, D, G, Th, D/G, "FORWARD_HEDGE");
 *   ...
 *   const OrderSnapshot& s = ctx.lastOrderSnapshot(GAMMA_SHORT_V1_ID);
 */
#include <string>
#include <map>

struct OrderSnapshot {
    double      spot   = 0.0;
    double      delta  = 0.0;
    double      gamma  = 0.0;
    double      theta  = 0.0;
    double      po     = 0.0;   // points out = delta/gamma
    std::string signal;         // e.g. "ENTER_STRADDLE", "FORWARD_HEDGE", "EXIT_EOD"
};

class OrderSnapshotStore {
public:
    void set(int sid, double spot, double delta, double gamma,
             double theta, double po, const std::string& signalName) {
        _snaps[sid] = OrderSnapshot{spot, delta, gamma, theta, po, signalName};
    }

    // Returns a default-constructed (all-zero, empty signal) OrderSnapshot
    // if nothing has been captured yet for this sid.
    const OrderSnapshot& get(int sid) const {
        static const OrderSnapshot kEmpty{};
        auto it = _snaps.find(sid);
        return it != _snaps.end() ? it->second : kEmpty;
    }

private:
    std::map<int, OrderSnapshot> _snaps;
};
