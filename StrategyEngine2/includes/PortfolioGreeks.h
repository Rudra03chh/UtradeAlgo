// PortfolioGreeks.h
#pragma once
#include "GreeksComp.h"
#include <vector>
#include <cmath>

struct PortfolioGreeks {
    double D = 0.0;   // net delta
    double G = 0.0;   // net gamma
    double Thet = 0.0;// net theta
    double V = 0.0;   // net vega (per 1% vol move)

    double x = 0.0;   // D/G ratio
};

struct OptionLeg {
    double ltp     = 0.0;   // current option LTP (rupees)
    double spot    = 0.0;   // underlying spot price (rupees)
    double strike  = 0.0;   // strike price (rupees)
    double T       = 0.0;   // time to expiry (years)
    double r       = 0.065; // risk-free rate
    double qty     = 0.0;   // quantity (negative = short)
    bool   isCall  = true;
    // Newton-Raphson seed for impliedVol() below, AND the fallback value
    // used when that solve diverges/NaNs on a bad quote (illiquid strike,
    // stale bid/ask). Frontend-configurable per strategy — e.g. GS1's
    // refIvX100 param (see strategies/GammaShorting_v1/frontend_params.h) —
    // so a symbol whose IV genuinely differs from the 20% engine default
    // doesn't need every leg mis-seeded. Kept at 0.20 here only as the
    // struct-level fallback for any OTHER caller that doesn't set it.
    double sigma0  = 0.20;
};

/**
 * Compute real D/G for a portfolio of option legs
 * Python: book.compute_net_greeks_from_snapshot(snap)
 */
inline PortfolioGreeks computeNetGreeks(
    const std::vector<OptionLeg>& legs)
{
    PortfolioGreeks pg;

    for (const auto& leg : legs) {
        if (leg.ltp <= 0.0 || leg.spot <= 0.0 || leg.T <= 0.0)
            continue;

        // Compute IV from current option price, seeded from (and falling
        // back to, on a NaN solve) this leg's sigma0 — see impliedVol()'s
        // own isnan() guard in GreeksComp.h for why a diverged solve can
        // no longer silently poison the whole portfolio sum with NaN the
        // way it used to (NaN <= 0.0 is false in IEEE 754, so the old
        // "T<=0||sigma<=0" guard in bsmGreeks() never caught it).
        double iv = impliedVol(leg.ltp, leg.spot, leg.strike,
                                leg.T, leg.r, leg.isCall, leg.sigma0);

        // Compute BSM Greeks
        BSMGreeks g = bsmGreeks(leg.spot, leg.strike,
                                 leg.T, leg.r, iv, leg.isCall);

        // Accumulate net greeks weighted by quantity
        // qty < 0 for short positions
        pg.D += g.delta * leg.qty;
        pg.G += g.gamma * leg.qty;
        pg.Thet += g.theta * leg.qty;
        pg.V += g.vega * leg.qty;
    }

    // D/G ratio
    if (std::abs(pg.G) > 1e-10)
        pg.x = pg.D / pg.G;

    return pg;
}