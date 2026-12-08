// Greeks.h — pure math, no muTrade dependency
#pragma once
#include <cmath>

static constexpr double INV_SQRT_2PI = 0.3989422804014327;

// Standard normal PDF
inline double norm_pdf(double x) {
    return INV_SQRT_2PI * std::exp(-0.5 * x * x);
}

// Standard normal CDF (Hart approximation — fast, accurate to 1e-7)
inline double norm_cdf(double x) {
    if (x < -8.0) return 0.0;
    if (x >  8.0) return 1.0;
    double t  = 1.0 / (1.0 + 0.2316419 * std::abs(x));
    double t2 = t * t;
    double t3 = t2 * t;
    double t4 = t3 * t;
    double t5 = t4 * t;
    double poly = 0.319381530  * t
                - 0.356563782  * t2
                + 1.781477937  * t3
                - 1.821255978  * t4
                + 1.330274429  * t5;
    double cdf = 1.0 - norm_pdf(x) * poly;
    return (x >= 0.0) ? cdf : 1.0 - cdf;
}

struct BSMGreeks {
    double delta = 0.0;
    double gamma = 0.0;
    double vega  = 0.0;
    double theta = 0.0;
};

/**
 * Compute BSM Greeks for a European option
 *
 * @param S     spot price (underlying LTP)
 * @param K     strike price
 * @param T     time to expiry in years
 * @param r     risk-free rate (e.g. 0.065 for 6.5%)
 * @param sigma implied volatility (e.g. 0.15 for 15%)
 * @param isCall true for CE, false for PE
 */
inline BSMGreeks bsmGreeks(double S, double K, double T,
                            double r, double sigma, bool isCall) {
    BSMGreeks g;
    if (T <= 0.0 || sigma <= 0.0 || S <= 0.0 || K <= 0.0)
        return g;

    double sqrtT = std::sqrt(T);
    double d1    = (std::log(S / K) + (r + 0.5 * sigma * sigma) * T)
                   / (sigma * sqrtT);
    double d2    = d1 - sigma * sqrtT;

    double pdf_d1 = norm_pdf(d1);
    double cdf_d1 = norm_cdf(d1);
    double cdf_d2 = norm_cdf(d2);

    if (isCall) {
        g.delta = cdf_d1;
        g.theta = -(S * pdf_d1 * sigma / (2.0 * sqrtT))
                  - r * K * std::exp(-r * T) * cdf_d2;
    } else {
        g.delta = cdf_d1 - 1.0;   // negative for put
        g.theta = -(S * pdf_d1 * sigma / (2.0 * sqrtT))
                  + r * K * std::exp(-r * T) * norm_cdf(-d2);
    }


    // Gamma is same for call and put
    g.gamma = pdf_d1 / (S * sigma * sqrtT);

    // Vega same for call and put (per 1% move in vol)
    g.vega  = S * pdf_d1 * sqrtT * 0.01;

    return g;
}

/**
 * Compute implied volatility from option price using Newton-Raphson
 *
 * @param optPx  observed option price
 * @param S      spot price
 * @param K      strike price
 * @param T      time to expiry in years
 * @param r      risk-free rate
 * @param isCall true for CE, false for PE
 */
inline double impliedVol(double optPx, double S, double K,
                          double T, double r, bool isCall,
                          double sigma0 = 0.20,
                          int    maxIter = 1000,
                          double tol    = 1e-6) {
    if (T <= 0.0 || optPx <= 0.0) return sigma0;

    double sigma = sigma0;
    for (int i = 0; i < maxIter; i++) {
        double sqrtT = std::sqrt(T);
        double d1    = (std::log(S / K) + (r + 0.5 * sigma * sigma) * T)
                       / (sigma * sqrtT);
        double d2    = d1 - sigma * sqrtT;

        double price;
        double expRT = std::exp(-r * T);
        if (isCall)
            price = S * norm_cdf(d1) - K * expRT * norm_cdf(d2);
        else
            price = K * expRT * norm_cdf(-d2) - S * norm_cdf(-d1);

        double diff = price - optPx;
        if (std::abs(diff) < tol) break;

        // Vega = dPrice/dSigma
        double vega = S * norm_pdf(d1) * sqrtT;
        if (std::abs(vega) < 1e-10) break;

        sigma -= diff / vega;
        if (sigma <= 0.0) sigma = 1e-6;
    }
    // NaN guard: "sigma <= 0.0" above is a no-op against NaN (every
    // comparison against NaN is false in IEEE 754), so a diverged solve
    // used to sail straight through and poison every downstream greeks
    // calc with NaN. Fall back to the caller's seed (sigma0 — e.g. GS1's
    // frontend-configurable refIvX100) instead.
    if (std::isnan(sigma)) return sigma0;
    return sigma;
}