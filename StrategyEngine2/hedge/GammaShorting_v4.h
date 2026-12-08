#pragma once
/**
 * hedge/GammaShorting_v4.h
 *
 * TWO-MODE HEDGE:
 *
 *   PO         = D / G
 *   hedge_point = DTE<2 ? StraddlePrice/3 : sqrt(|theta|/(2*|gamma|))
 *
 *   if |PO| > hedge_point:
 *
 *     AvgStrike = weighted average strike of all SHORT positions (CE+PE)
 *     S         = current ATM straddle price (CE + PE at nearest strike to spot)
 *     band      = hedgeRepoParamX10/10 * S
 *
 *     if |AvgStrike - spot| < band:    [NEAR MODE]
 *       Synthetic forward qty=|D|/2 at dynamic ATM strike (same as V2)
 *       D>0 → SHORT forward (SELL CE + BUY PE)
 *       D<0 → LONG  forward (BUY CE + SELL PE)
 *
 *     else:                             [FAR MODE — reposition]
 *       Emit a single REPOSITION signal (dynamic, priority=EXIT). The
 *       decision block owns the whole close-then-rebuild sequence from
 *       there (see decision/GammaShorting_v4.h): close every held leg
 *       first, and only once fully flat, rebuild a fresh ATM straddle at
 *       current spot. No separate signal-block re-entry is involved, so
 *       there's no window where a close and a fresh entry can race.
 *
 * Symbol gate: only processes ticks from symbols where we hold a position.
 * StrategyBase's _collect() already skips this hedge's onTick entirely
 * while ANY order for this strategy is pending — that's what prevents the
 * hedge from firing again mid-reposition, no separate flag needed here.
 */
#include "../includes/StrategyBase.h"
#include "../includes/IBlock.h"
#include "../strategies/GammaShorting_v4/frontend_params.h"
#include "../strategies/GammaShorting_v4/id.h"
#include "../signal/GammaShorting_v4.h"
#include <cmath>
#include <vector>
#include <limits>

class GammaShortV4Hedge : public IHedgeBlock {
public:
    explicit GammaShortV4Hedge(GammaShortV4Signal& sig)
        : _p(sig.params()), _sig(sig) {}

    int  strategyId() const override { return GAMMA_SHORT_V4_ID; }
    void readParams(StrategyBase&) override {}
    void onSetup(StrategyContext& ctx) override {
        ctx.log("[GS4 Hedge] repoParam=" + std::to_string(_p.repoParam())
                 + "x cooldown=" + StrategyBase::str(_p.hedgeCooldownSec) + "s");
    }

    std::vector<std::pair<Signal, SignalMeta>>
    onTick(SIGNED_LONG sym, StrategyContext& ctx) override {

        // Only evaluate on ticks from held symbols
        if (ctx.netQty(GAMMA_SHORT_V4_ID, sym) == 0) return {};

        SIGNED_LONG ceLow = _sig.activeCELow();
        SIGNED_LONG peLow = _sig.activePELow();
        if (!ceLow && !peLow) return {};

        SIGNED_LONG ceNet = ceLow ? ctx.netQty(GAMMA_SHORT_V4_ID, ceLow) : 0;
        SIGNED_LONG peNet = peLow ? ctx.netQty(GAMMA_SHORT_V4_ID, peLow) : 0;
        if (ceNet >= 0 && peNet >= 0) return {};

        // Cooldown
        if (_lastHedgeMs > 0 &&
            ctx.nowMs() - _lastHedgeMs < _p.hedgeCooldownSec * 1000LL) return {};

        double K0   = _sig.activeKLow();
        double T    = ctx.dteYearsOf(_p.symbolIdCE);
        T *= 365.0;
        double r    = _p.rate();
        // Spot: future price → nearest strike (ATM) → put-call parity at that
        // strike (parity uses T in years internally).
        double spot = _sig.atmParitySpot(ctx);
        if (spot <= 0 || T <= 0) return {};

        // Portfolio Greeks across all held legs
        std::vector<OptionLeg> legs;
        for (auto& [K, pair] : _sig.chain()) {
            if (pair.ceId) {
                SIGNED_LONG q = ctx.netQty(GAMMA_SHORT_V4_ID, pair.ceId);
                if (q != 0) {
                    double px = ctx.ltp(pair.ceId);
                    if (px > 0) legs.push_back({px, spot, K, T, r, (double)q, true});
                }
            }
            if (pair.peId) {
                SIGNED_LONG q = ctx.netQty(GAMMA_SHORT_V4_ID, pair.peId);
                if (q != 0) {
                    double px = ctx.ltp(pair.peId);
                    if (px > 0) legs.push_back({px, spot, K, T, r, (double)q, false});
                }
            }
        }
        if (legs.empty()) return {};

        auto pg = ctx.netGreeks(legs);
        if (std::abs(pg.G) < 1e-9) return {};

        double PO = pg.D / pg.G;

        // Hedge point
        double hedgePoint;
        if (T < 2.0) {
            double anchorCE = ctx.ltp(ceLow), anchorPE = ctx.ltp(peLow);
            if (anchorCE <= 0 || anchorPE <= 0) return {};
            hedgePoint = (anchorCE + anchorPE) / 3.0;
        } else {
            hedgePoint = std::sqrt(std::abs(pg.Thet) / (2.0 * std::abs(pg.G)));
        }
        if (hedgePoint <= 0.0) return {};
        // hedgePoint /= 4.0;
        ctx.log("[GS Hedge4] D= " +std::to_string(pg.D)+" G ="+std::to_string(pg.G)+" pg.thet: "+std::to_string(pg.Thet)+" V="+std::to_string(pg.V)+ " hegPt: "+std::to_string(hedgePoint)+" x = "+std::to_string(PO));
        if (std::abs(PO) <= hedgePoint) return {};

        // ── Compute weighted average strike of all SHORT positions ─────────────
        double sumQtyAbs = 0, sumKQty = 0;
        for (auto& [K, pair] : _sig.chain()) {
            if (pair.ceId) {
                SIGNED_LONG q = ctx.netQty(GAMMA_SHORT_V4_ID, pair.ceId);
                if (q < 0) { sumKQty += K * std::abs(q); sumQtyAbs += std::abs(q); }
            }
            if (pair.peId) {
                SIGNED_LONG q = ctx.netQty(GAMMA_SHORT_V4_ID, pair.peId);
                if (q < 0) { sumKQty += K * std::abs(q); sumQtyAbs += std::abs(q); }
            }
        }
        double avgStrike = (sumQtyAbs > 0) ? sumKQty / sumQtyAbs : spot;

        // Current ATM straddle price (nearest chain strike to spot)
        double atmS = 0.0;
        {
            double bestDiff = std::numeric_limits<double>::max();
            SIGNED_LONG atmCE = 0, atmPE = 0;
            for (auto& [K, pair] : _sig.chain()) {
                if (!pair.ceId || !pair.peId) continue;
                double diff = std::abs(K - spot);
                if (diff < bestDiff) {
                    bestDiff = diff; atmCE = pair.ceId; atmPE = pair.peId;
                }
            }
            if (atmCE && atmPE) {
                double cePx = ctx.ltp(atmCE), pePx = ctx.ltp(atmPE);
                if (cePx > 0 && pePx > 0) atmS = cePx + pePx;
            }
        }

        double drift = std::abs(avgStrike - spot);
        double band  = _p.repoParam() * atmS;

        // Implied vol of the anchor CE/PE at K0 (annualized — T/365 since T is days).
        double Tyrs = T / 365.0;
        double ivCE = ctx.impliedVol(ctx.ltp(ceLow), spot, K0, Tyrs, r, true,  0.2);
        double ivPE = ctx.impliedVol(ctx.ltp(peLow), spot, K0, Tyrs, r, false, 0.2);

        ctx.log("[GS4 Hedge] PO=" + std::to_string(PO)
                 + " D=" + std::to_string(pg.D)
                 + " G=" + std::to_string(pg.G)
                 + " Th=" + std::to_string(pg.Thet)
                 + " V=" + std::to_string(pg.V)
                 + " hp=" + std::to_string(hedgePoint)
                 + " avgK=" + std::to_string(avgStrike)
                 + " drift=" + std::to_string(drift)
                 + " band=" + std::to_string(band)
                 + " ivCE=" + std::to_string(ivCE*100.0) + "%"
                 + " ivPE=" + std::to_string(ivPE*100.0) + "%");

        _lastHedgeMs = ctx.nowMs();

        if (drift < band || atmS <= 0) {
            // ── NEAR MODE: synthetic forward qty=|D|/2 ────────────────────────
            double qtyRaw = std::abs(pg.D) / 2.0;
            if (qtyRaw < 1e-9) return {};
            SIGNED_LONG qty = (SIGNED_LONG)std::round(qtyRaw);
            qty = ((SIGNED_LONG)(qty / _p.lotSize)) * _p.lotSize;
            if (qty <= 0) return {};

            // Resolve ATM strike dynamically
            double atmK = 0; SIGNED_LONG atmCe = 0, atmPe = 0;
            double bestDiff = std::numeric_limits<double>::max();
            for (auto& [K, pair] : _sig.chain()) {
                if (!pair.ceId || !pair.peId) continue;
                double diff = std::abs(K - spot);
                if (diff < bestDiff) {
                    bestDiff = diff; atmK = K; atmCe = pair.ceId; atmPe = pair.peId;
                }
            }
            if (!atmCe || !atmPe) return {};
            if (ctx.ltp(atmCe) <= 0 || ctx.ltp(atmPe) <= 0) return {};

            bool shortFwd = (pg.D > 0);
            SignalType type = shortFwd ? SignalType::FORWARD_HEDGE
                                        : SignalType::REVERSE_HEDGE;
            char buf[160];
            snprintf(buf, sizeof(buf),
                     "[NEAR] %s fwd K=%.0f qty=%lld drift=%.1f band=%.1f",
                     shortFwd ? "SHORT" : "LONG",
                     atmK, (long long)qty, drift, band);
            ctx.log("[GS4 Hedge] " + std::string(buf));

            double poN = (std::abs(pg.G) > 1e-9) ? pg.D / pg.G : 0.0;
            ctx.snapshotOrder(GAMMA_SHORT_V4_ID, spot, pg.D, pg.G, pg.Thet, poN,
                               signalName(type));

            Signal s;
            s.type = type; s.strategyId = GAMMA_SHORT_V4_ID;
            s.priority = SIG_PRIORITY_HEDGE; s.tsMs = ctx.nowMs();
            s.value = (double)qty; s.K = atmK; s.sym = atmCe;
            return {{s, staticMeta(0)}};

        } else {
            // ── FAR MODE: reposition — close all, then rebuild ATM straddle ────
            // One dynamic REPOSITION signal; decision.onExecute() drives both
            // the close and the rebuild across repeated calls (see
            // decision/GammaShorting_v4.h). The framework only calls
            // onExecute again once every order from the current batch has
            // filled, so the rebuild can never start before the close is
            // fully done — no ad hoc "is it flat yet" check needed here.
            ctx.log("[GS4 Hedge] [FAR] REPOSITION: drift=" + std::to_string(drift)
                     + " > band=" + std::to_string(band) + " — closing and rebuilding");

            double poF = (std::abs(pg.G) > 1e-9) ? pg.D / pg.G : 0.0;
            ctx.snapshotOrder(GAMMA_SHORT_V4_ID, spot, pg.D, pg.G, pg.Thet, poF,
                               "REPOSITION_CLOSE");

            Signal s;
            s.type       = SignalType::REPOSITION;
            s.strategyId = GAMMA_SHORT_V4_ID;
            s.priority   = SIG_PRIORITY_EXIT;
            s.tsMs       = ctx.nowMs();
            s.reason     = "reposition";
            return {{s, dynamicMeta((int)_p.batchLots)}};
        }
    }

private:
    const GS4::Params& _p;
    GammaShortV4Signal& _sig;
    int64_t _lastHedgeMs  = 0;
};
