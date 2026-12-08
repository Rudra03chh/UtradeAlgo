#pragma once
/**
 * includes/Signals.h
 *
 * All signal types emitted by signal/hedge blocks.
 * Signal blocks and hedge blocks return Signal objects —
 * NOT orders. The decision block converts signals to orders.
 *
 * Flow:
 *   signal.onTick()  → Signal{ENTER_STRADDLE}
 *   hedge.onTick()   → Signal{FORWARD_HEDGE, D=-8.4, G=-0.04, x=210}
 *   StrategyBase     → priority queue (sorted by priority)
 *   decision.decide()→ [SELL CE, SELL PE] / [BUY CE, SELL PE]
 *   exit block       → modifies order queue
 *   OrderEngine      → place
 */

#include <string>
#include <cstdint>

#include "sharedDefines.h"

// =============================================================================
//  Signal types — what happened, not what to do
// =============================================================================
enum class SignalType {
    // ── Entry signals ─────────────────────────────────────────────────────────
    ENTER_STRADDLE,         // sell ATM CE + PE
    ENTER_LONG_FORWARD,     // buy  ATM futures / CE+PE synthetic
    ENTER_SHORT_FORWARD,    // sell ATM futures / CE+PE synthetic
    SELL_SKEW,
    BUY_SKEW,


    // ── Hedge signals ─────────────────────────────────────────────────────────
    FORWARD_HEDGE,          // D/G too positive → buy delta (BUY CE + SELL PE)
    REVERSE_HEDGE,          // D/G too negative → sell delta (SELL CE + BUY PE)

    // ── Exit / risk signals ───────────────────────────────────────────────────
    EXIT_EOD,               // end of day — close all
    EXIT_STOP_LOSS,         // pnl below threshold
    EXIT_SIGNAL,            // EMA crossover / indicator flip
    ROLL_EXPIRY,            // DTE < 1 → roll to next week
    REPOSITION,             // drift too far from ATM → close all, rebuild ATM straddle
    SKEW_REVERT,

    // ── Informational (no order generated) ───────────────────────────────────
    FLAT,                   // no position, no action
    COOLDOWN,               // hedge suppressed by cooldown
};

// =============================================================================
//  Signal priorities — higher = processed first by decision block
// =============================================================================
static constexpr int SIG_PRIORITY_EXIT   = 50;    // always first
static constexpr int SIG_PRIORITY_HEDGE  = 100;   // before entry
static constexpr int SIG_PRIORITY_ENTRY  = 10;    // lowest
static constexpr int SIG_PRIORITY_INFO   = 0;     // never generates orders

// =============================================================================
//  Signal struct — carries all context the decision block needs
// =============================================================================
struct Signal {
    SignalType  type        = SignalType::FLAT;
    int         strategyId  = 0;
    int         priority    = SIG_PRIORITY_INFO;
    int64_t     tsMs        = 0;    // timestamp when generated

    // Optional supporting data (filled by the emitting block)
    double      value       = 0.0;  // e.g. D/G ratio, pnl
    double      spot        = 0.0;  // spot price at signal time
    double      K           = 0.0;  // relevant strike (if any)
    SIGNED_LONG sym         = 0;    // relevant symbol (if any)
    std::string reason;             // human-readable reason for logging

    // Convenience constructors
    static Signal entry(int sid, SignalType t, double spot,
                        const std::string& why = "") {
        Signal s;
        s.type       = t;
        s.strategyId = sid;
        s.priority   = SIG_PRIORITY_ENTRY;
        s.spot       = spot;
        s.reason     = why;
        return s;
    }

    static Signal hedge(int sid, SignalType t, double dgRatio,
                        double D, double G, const std::string& why = "") {
        Signal s;
        s.type       = t;
        s.strategyId = sid;
        s.priority   = SIG_PRIORITY_HEDGE;
        s.value      = dgRatio;   // D/G ratio
        // Pack D and G into reason for logging
        char buf[128];
        snprintf(buf,sizeof(buf),"D=%.4f G=%.6f x=%.2f %s",D,G,dgRatio,why.c_str());
        s.reason     = buf;
        return s;
    }

    static Signal exit(int sid, SignalType t, double pnl = 0,
                       const std::string& why = "") {
        Signal s;
        s.type       = t;
        s.strategyId = sid;
        s.priority   = SIG_PRIORITY_EXIT;
        s.value      = pnl;
        s.reason     = why;
        return s;
    }
};

// For sorting: higher priority first, then by type
struct SignalComparator {
    bool operator()(const Signal& a, const Signal& b) const {
        return a.priority > b.priority;
    }
};

// Helper: signal type to string (for logging)
inline const char* signalName(SignalType t) {
    switch(t) {
        case SignalType::ENTER_STRADDLE:     return "ENTER_STRADDLE";
        case SignalType::ENTER_LONG_FORWARD: return "ENTER_LONG_FORWARD";
        case SignalType::ENTER_SHORT_FORWARD:return "ENTER_SHORT_FORWARD";
        case SignalType::FORWARD_HEDGE:      return "FORWARD_HEDGE";
        case SignalType::REVERSE_HEDGE:      return "REVERSE_HEDGE";
        case SignalType::EXIT_EOD:           return "EXIT_EOD";
        case SignalType::EXIT_STOP_LOSS:     return "EXIT_STOP_LOSS";
        case SignalType::EXIT_SIGNAL:        return "EXIT_SIGNAL";
        case SignalType::ROLL_EXPIRY:        return "ROLL_EXPIRY";
        case SignalType::REPOSITION:         return "REPOSITION";
        case SignalType::FLAT:               return "FLAT";
        case SignalType::COOLDOWN:           return "COOLDOWN";
        case SignalType::SELL_SKEW:           return "SELL_SKEW";
        case SignalType::BUY_SKEW:           return "BUY_SKEW";

        default:                             return "UNKNOWN";
    }
}