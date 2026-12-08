#pragma once
/**
 * hedge/GammaShorting_v2.h
 *
 * Identical logic to V1, with two differences:
 *   1. Uses GAMMA_SHORT_V2_ID and GS2::Params.
 *   2. Hedge quantity = |D| / 2 (V1 used the full |D|).
 *
 * Hedge rule:
 *   points_out  = D / G
 *   hedge_point = StraddlePrice / 3           if DTE < 2 days
 *                 sqrt(|theta| / (2*|gamma|)) otherwise
 *
 * When |points_out| > hedge_point, emit a synthetic forward of qty=|D|/2
 * at the dynamically resolved ATM strike (nearest to current spot).
 *
 *   D > 0 → SHORT forward (SELL CE + BUY PE)
 *   D < 0 → LONG  forward (BUY CE + SELL PE)
 *
 * Symbol gate: only runs on ticks for the active strangle legs or any
 * strike where we hold a position (hedge legs added by prior hedges).
 */
#include "../includes/StrategyBase.h"
#include "../includes/IBlock.h"
#include "../strategies/GammaShorting_v2/frontend_params.h"
#include "../strategies/GammaShorting_v2/id.h"
#include "../signal/GammaShorting_v2.h"
#include <cmath>
#include <vector>
#include <limits>
#include <list>

class GammaShortV2Hedge : public IHedgeBlock {
public:
    explicit GammaShortV2Hedge(const GammaShortV2Signal& sig)
        : _p(sig.params()), _sig(sig) {}

    int  strategyId() const override { return GAMMA_SHORT_V2_ID; }
    void readParams(StrategyBase&) override {}
    void onSetup(StrategyContext& ctx) override {
        ctx.log("[GS2 Hedge] cooldown=" + StrategyBase::str(_p.hedgeCooldownSec)
                 + "s qty=|D|/2 hedge_point=sqrt(|theta|/(2|gamma|)) or S/3 if DTE<2");
    }

    std::vector<std::pair<Signal, SignalMeta>>
    onTick(SIGNED_LONG sym, StrategyContext& ctx) override {
        // Gate: only process ticks for the active strangle legs or any
        // symbol where we hold a position (hedge legs at ATM strikes).
        // onTimer (below) has no symbol to gate on — it always evaluates,
        // relying on _evaluate's own "is there actually a short leg" check
        // to no-op cheaply when flat.
        SIGNED_LONG ceLeg = _sig.activeCE();
        SIGNED_LONG peLeg = _sig.activePE();
        if (!ceLeg && !peLeg) return {};
        if (sym != ceLeg && sym != peLeg &&
            ctx.netQty(GAMMA_SHORT_V2_ID, sym) == 0) return {};
        return _evaluate(ctx);
    }

    // Reliable backstop trigger (same rationale as hedge/GammaShorting_v1.h):
    // runs the SAME Greeks compute-and-display (and hedge-fire) logic as
    // onTick, so it can't go stale just because no market tick happened to
    // land on a relevant symbol in the last ~2 seconds.
    std::vector<std::pair<Signal, SignalMeta>>
    onTimer(StrategyContext& ctx) override {
        return _evaluate(ctx);
    }

private:
    std::vector<std::pair<Signal, SignalMeta>>
    _evaluate(StrategyContext& ctx) {
        SIGNED_LONG ceLeg = _sig.activeCE();
        SIGNED_LONG peLeg = _sig.activePE();
        if (!ceLeg && !peLeg) return {};

        SIGNED_LONG ceNet = ceLeg ? ctx.netQty(GAMMA_SHORT_V2_ID, ceLeg) : 0;
        SIGNED_LONG peNet = peLeg ? ctx.netQty(GAMMA_SHORT_V2_ID, peLeg) : 0;
        if (ceNet >= 0 && peNet >= 0) {
            ctx.log("[GS2 Hedge] guard: no short CE or PE — nothing to hedge");
            return {};
        }

        // Throttle Greek computation to at most once per 500ms. Multiple chain
        // symbols tick within microseconds of each other; without this, the
        // full Greeks are recomputed 5-10x per burst with identical results.
        int64_t nowMs = ctx.nowMs();
        if (nowMs - _lastComputeMs < 500LL) return {};
        _lastComputeMs = nowMs;

        double anchorK = ctx.strikeOf(_p.symbolIdCE);
        double T       = ctx.dteYearsOf(_p.symbolIdCE);
        T *= 365.0; // days — consistent with V1 and PortfolioGreeks convention
        double r       = _p.rate();
        // Spot: future price → nearest strike (ATM) → put-call parity at that
        // strike (parity uses T in years internally).
        double spot    = _sig.atmParitySpot(ctx);
        if (spot <= 0 || T <= 0) return {};

        // Portfolio Greeks across every held leg (strangle legs + hedge legs)
        std::vector<OptionLeg> legs;
        for (auto& [K, pair] : _sig.chain()) {
            if (pair.ceId) {
                SIGNED_LONG q = ctx.netQty(GAMMA_SHORT_V2_ID, pair.ceId);
                if (q != 0) {
                    double px = ctx.ltp(pair.ceId);
                    if (px > 0) legs.push_back({px, spot, K, T, r, (double)q, true});
                }
            }
            if (pair.peId) {
                SIGNED_LONG q = ctx.netQty(GAMMA_SHORT_V2_ID, pair.peId);
                if (q != 0) {
                    double px = ctx.ltp(pair.peId);
                    if (px > 0) legs.push_back({px, spot, K, T, r, (double)q, false});
                }
            }
        }
        if (legs.empty()) return {};

        auto pg = ctx.netGreeks(legs);
        if (std::abs(pg.G) < 1e-9) return {};

        double x = pg.D / pg.G; // points out

        // Hedge point — DTE-conditional
        double hedgePoint;
        if (T < 2.0) {
            // StraddlePrice at the active strangle anchor (use anchor CE/PE)
            double anchorCE = ctx.ltp(_p.symbolIdCE);
            double anchorPE = ctx.ltp(_p.symbolIdPE);
            if (anchorCE <= 0 || anchorPE <= 0) return {};
            hedgePoint = (anchorCE + anchorPE) / 3.0;
        } else {
            hedgePoint = std::sqrt(std::abs(pg.Thet) / (2.0 * std::abs(pg.G)));
        }
        // hedgePoint = hedgePoint / 4.0;
        if (hedgePoint <= 0.0) return {};

        // Implied vol of the anchor CE/PE (annualized — T/365 since T is days).
        double Tyrs = T / 365.0;
        double ivCE = ctx.impliedVol(ctx.ltp(_p.symbolIdCE), spot, anchorK, Tyrs, r, true,  0.2);
        double ivPE = ctx.impliedVol(ctx.ltp(_p.symbolIdPE), spot, anchorK, Tyrs, r, false, 0.2);

        ctx.log("[GS2 Hedge] D=" + std::to_string(pg.D)
                 + " G=" + std::to_string(pg.G)
                 + " Th=" + std::to_string(pg.Thet)
                 + " V=" + std::to_string(pg.V)
                 + " x=" + std::to_string(x)
                 + " hp=" + std::to_string(hedgePoint)
                 + " ivCE=" + std::to_string(ivCE*100.0) + "%"
                 + " ivPE=" + std::to_string(ivPE*100.0) + "%");

        // Push delta/gamma/theta/points_out to the frontend's dedicated
        // read-only display fields (same mechanism/keys convention as
        // hedge/GammaShorting_v1.h — see Params/params_v2.txt: deltaGSv2/
        // gammaGSv2/thetaGSv2/pointsOutGSv2). Gated ONLY by the 500ms
        // _lastComputeMs throttle above — deliberately NOT behind the hedge
        // cooldown below, so the Greeks stay visible every 500ms even while
        // a just-fired hedge is on cooldown.
        {
            std::list<std::string> fields;
            fields.push_back("deltaGSv2:"     + std::to_string(pg.D));
            fields.push_back("gammaGSv2:"     + std::to_string(pg.G));
            fields.push_back("thetaGSv2:"     + std::to_string(pg.Thet));
            fields.push_back("pointsOutGSv2:" + std::to_string(x));
            if (!ctx.displayFields(fields)) {
                ctx.log("[GS2 Hedge] WARNING: displayFields to frontend failed");
            }
        }

        // Cooldown after a hedge fires — checked AFTER the greeks are
        // computed/logged/pushed to the frontend above, so D/G/Thet/x/
        // hedgePoint are always visible every 500ms regardless of cooldown
        // state. Only the actual hedge SIGNAL emission below is gated by it.
        if (_lastHedgeMs > 0 &&
            nowMs - _lastHedgeMs < _p.hedgeCooldownSec * 1000LL) return {};

        // One-hedge-in-flight-at-a-time gate (same rationale as
        // hedge/GammaShorting_v3.h): don't emit ANOTHER hedge while the
        // PREVIOUS one's order(s) haven't resolved yet. The time-based
        // cooldown above is not enough on its own — if a hedge order is
        // still unfilled when the cooldown window closes, onTick+onTimer
        // both calling _evaluate every ~2s (or faster on live ticks) could
        // queue a fresh forward on top of the pending one, stacking hedges
        // against a moving netQty() target. This checks only the exact
        // symbol(s) THIS hedge block's own last forward targeted.
        for (auto sym : _pendingHedgeSyms) {
            if (ctx.hasPending(GAMMA_SHORT_V2_ID, sym)) {
                ctx.log("[GS2 Hedge] previous hedge still pending on sym="
                         + StrategyBase::str(sym) + " — skipping this evaluation");
                return {};
            }
        }
        _pendingHedgeSyms.clear();

        if (std::abs(x) <= hedgePoint) return {};

        // Hedge quantity = |D| / 2, lot-rounded (V2 differs from V1 here)
        double qtyRaw = std::abs(pg.D) / 2.0;
        if (qtyRaw < 1e-9) return {};
        SIGNED_LONG qty = (SIGNED_LONG)std::round(qtyRaw);
        qty = ((SIGNED_LONG)(qty / _p.lotSize)) * _p.lotSize;
        if (qty <= 0) return {};

        // Resolve ATM strike dynamically (nearest to current spot)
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
        _lastHedgeMs = ctx.nowMs();

        // Remember exactly which symbols this forward targeted, so the NEXT
        // call to _evaluate (whether from onTick or onTimer) refuses to emit
        // another hedge signal until BOTH legs have no pending order left —
        // see the gate above.
        _pendingHedgeSyms.clear();
        _pendingHedgeSyms.push_back(atmCe);
        _pendingHedgeSyms.push_back(atmPe);

        char buf[200];
        snprintf(buf, sizeof(buf),
                 "D=%.4f G=%.6f Th=%.4f x=%.2f hp=%.2f -> %s fwd K=%.0f qty=%lld",
                 pg.D, pg.G, pg.Thet, x, hedgePoint,
                 shortFwd ? "SHORT" : "LONG", atmK, (long long)qty);
        ctx.log("[GS2 Hedge] " + std::string(signalName(type)) + " " + buf);

        // Snapshot "at order time" context — read back by exit's onFill so
        // the [TRADE] log shows the greeks/PO that justified this hedge.
        ctx.snapshotOrder(GAMMA_SHORT_V2_ID, spot, pg.D, pg.G, pg.Thet, x,
                           signalName(type));

        Signal s;
        s.type       = type;
        s.strategyId = GAMMA_SHORT_V2_ID;
        s.priority   = SIG_PRIORITY_HEDGE;
        s.tsMs       = ctx.nowMs();
        s.value      = (double)qty;
        s.K          = atmK;
        s.sym        = atmCe;

        return {{s, staticMeta(0)}};
    }

    const GS2::Params&        _p;
    const GammaShortV2Signal& _sig;
    int64_t _lastHedgeMs   = 0;
    int64_t _lastComputeMs = 0;
    std::vector<SIGNED_LONG> _pendingHedgeSyms;   // see gate in _evaluate above
};
