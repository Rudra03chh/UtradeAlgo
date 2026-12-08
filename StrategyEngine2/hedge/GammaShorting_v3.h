#pragma once
/**
 * hedge/GammaShorting_v3.h
 *
 * POSITION-REDUCTION HEDGE (differs fundamentally from V1/V2):
 *
 *   PO         = D / G        (points out, same formula as V1/V2)
 *   hedge_point = DTE<2 ? StraddlePrice/3 : sqrt(|theta|/(2*|gamma|))
 *
 *   if |PO| > hedge_point:
 *     D < 0  → spot moved UP, CEs are going ITM
 *              → BUY BACK (close) the most ITM short CE (lowest strike)
 *     D > 0  → spot moved DOWN, PEs are going ITM
 *              → BUY BACK (close) the most ITM short PE (highest strike)
 *
 * Unlike V1/V2, this hedge does NOT add synthetic forwards. It uses V1's
 * lot-rounded |D|/2 hedge quantity, but BUYs back only the most-at-risk
 * short CE or PE positions to reduce their size.
 *
 * Signal encoding (reuses V1/V2 types with different semantics for V3):
 *   FORWARD_HEDGE → close most ITM short CE (sig.sym=ceSym, sig.K=strike, sig.value=qty)
 *   REVERSE_HEDGE → close most ITM short PE (sig.sym=peSym, sig.K=strike, sig.value=qty)
 *
 * Symbol gate: onTick only evaluates on ticks from symbols where we hold a
 * position.
 *
 * GREEKS DISPLAY IS TIMER-DRIVEN, NOT TICK-ONLY: the Greeks
 * compute-and-display work (_evaluate below) is shared by onTick AND
 * onTimer (StrategyBase::onTimerEvent, every ~2s, independent of market
 * ticks — see IHedgeBlock::onTimer in IBlock.h). Previously this only ran
 * from onTick, so the frontend's delta/gamma/theta/pointsOut fields (and
 * this block's own diagnostic log line) went stale whenever ticks were
 * sparse on the held symbols. onTimer has no symbol to gate on, so it
 * always calls _evaluate; _evaluate's own legs.empty() check makes that a
 * cheap no-op while flat.
 */
#include "../includes/StrategyBase.h"
#include "../includes/IBlock.h"
#include "../strategies/GammaShorting_v3/frontend_params.h"
#include "../strategies/GammaShorting_v3/id.h"
#include "../signal/GammaShorting_v3.h"
#include <cmath>
#include <vector>
#include <limits>
#include <algorithm>
#include <list>

class GammaShortV3Hedge : public IHedgeBlock {
public:
    explicit GammaShortV3Hedge(const GammaShortV3Signal& sig)
        : _p(sig.params()), _sig(sig) {}

    int  strategyId() const override { return GAMMA_SHORT_V3_ID; }
    void readParams(StrategyBase&) override {}
    void onSetup(StrategyContext& ctx) override {
        ctx.log("[GS3 Hedge] position-reduction hedge: buy ITM leg qty=floor(|D|/2)"
                 " cooldown=" + StrategyBase::str(_p.hedgeCooldownSec) + "s");
    }

    std::vector<std::pair<Signal, SignalMeta>>
    onTick(SIGNED_LONG sym, StrategyContext& ctx) override {
        // Only evaluate on ticks from symbols where we hold a position
        if (ctx.netQty(GAMMA_SHORT_V3_ID, sym) == 0) return {};
        return _evaluate(ctx);
    }

    // Reliable backstop trigger — see file header. Runs the SAME Greeks
    // compute-and-display (and hedge-fire) logic as onTick, so it can't go
    // stale just because no market tick happened to land on a held symbol
    // in the last ~2 seconds.
    std::vector<std::pair<Signal, SignalMeta>>
    onTimer(StrategyContext& ctx) override {
        return _evaluate(ctx);
    }

private:
    const GS3::Params&        _p;
    const GammaShortV3Signal& _sig;
    int64_t _lastHedgeMs = 0;

    // Shared by onTick/onTimer — see file header. Computes portfolio Greeks,
    // logs + pushes them to the frontend display fields, then (subject to
    // cooldown and the hedge band) may emit ITM-close hedge signal(s).
    std::vector<std::pair<Signal, SignalMeta>>
    _evaluate(StrategyContext& ctx) {
        // No tranches fired yet — nothing to hedge
        if (_sig.tranchesFired() == 0) return {};

        double anchorK = ctx.strikeOf(_p.symbolIdCE);
        double T       = ctx.dteYearsOf(_p.symbolIdCE);
        T *= 365.0;
        double r       = _p.rate();
        // Spot: future price → nearest strike (ATM) → put-call parity at that
        // strike (parity uses T in years internally).
        double spot    = _sig.atmParitySpot(ctx);
        if (spot <= 0 || T <= 0) return {};

        // Portfolio Greeks across all held legs
        std::vector<OptionLeg> legs;
        for (auto& [K, pair] : _sig.chain()) {
            if (pair.ceId) {
                SIGNED_LONG q = ctx.netQty(GAMMA_SHORT_V3_ID, pair.ceId);
                if (q != 0) {
                    double px = ctx.ltp(pair.ceId);
                    if (px > 0) legs.push_back({px, spot, K, T, r, (double)q, true});
                }
            }
            if (pair.peId) {
                SIGNED_LONG q = ctx.netQty(GAMMA_SHORT_V3_ID, pair.peId);
                if (q != 0) {
                    double px = ctx.ltp(pair.peId);
                    if (px > 0) legs.push_back({px, spot, K, T, r, (double)q, false});
                }
            }
        }
        if (legs.empty()) return {};

        auto pg = ctx.netGreeks(legs);
        if (std::abs(pg.G) < 1e-9) return {};

        double PO = pg.D / pg.G; // points out

        // Hedge point — same DTE-conditional formula as V1/V2
        double hedgePoint;
        if (T < 2.0) {
            double anchorCE = ctx.ltp(_p.symbolIdCE);
            double anchorPE = ctx.ltp(_p.symbolIdPE);
            if (anchorCE <= 0 || anchorPE <= 0) return {};
            hedgePoint = (anchorCE + anchorPE) / 3.0;
        } else {
            hedgePoint = std::sqrt(std::abs(pg.Thet) / (2.0 * std::abs(pg.G)));
        }
        if (hedgePoint <= 0.0) return {};

        // Implied vol of the anchor CE/PE (annualized — T/365 since T is days).
        double Tyrs = T / 365.0;
        double ivCE = ctx.impliedVol(ctx.ltp(_p.symbolIdCE), spot, anchorK, Tyrs, r, true,  0.2);
        double ivPE = ctx.impliedVol(ctx.ltp(_p.symbolIdPE), spot, anchorK, Tyrs, r, false, 0.2);

        ctx.log("[GS3 Hedge] D=" + std::to_string(pg.D)
                 + " G=" + std::to_string(pg.G)
                 + " Th=" + std::to_string(pg.Thet)
                 + " V=" + std::to_string(pg.V)
                 + " PO=" + std::to_string(PO)
                 + " hp=" + std::to_string(hedgePoint)
                 + " ivCE=" + std::to_string(ivCE*100.0) + "%"
                 + " ivPE=" + std::to_string(ivPE*100.0) + "%");

        // Push delta/gamma/theta/points_out to the frontend's dedicated
        // read-only display fields (Params/params_v3.txt: deltaGammaShortingv3/
        // gammaGammaShortingv3/thetaGammaShortingv3/poGammaShortingv3 — same
        // mechanism/keys convention as hedge/GammaShorting_v1.h). Gated ONLY
        // by the checks above (tranchesFired>0, spot/legs available) —
        // deliberately NOT behind the hedge cooldown (checked further below),
        // so the Greeks stay visible on every recompute even while a
        // just-fired hedge close is on cooldown.
        {
            std::list<std::string> fields;
            fields.push_back("deltaGammaShortingv3:" + std::to_string(pg.D));
            fields.push_back("gammaGammaShortingv3:" + std::to_string(pg.G));
            fields.push_back("thetaGammaShortingv3:" + std::to_string(pg.Thet));
            fields.push_back("poGammaShortingv3:"    + std::to_string(PO));
            if (!ctx.displayFields(fields)) {
                ctx.log("[GS3 Hedge] WARNING: displayFields to frontend failed");
            }
        }

        // Cooldown after a hedge fires — checked AFTER the greeks are
        // computed/logged/pushed to the frontend above, so D/G/Thet/PO/
        // hedgePoint are always visible on every recompute regardless of
        // cooldown state. Only the actual hedge SIGNAL emission below is
        // gated by it.
        if (_lastHedgeMs > 0 &&
            ctx.nowMs() - _lastHedgeMs < _p.hedgeCooldownSec * 1000LL) return {};

        // One-hedge-in-flight-at-a-time gate: don't emit ANOTHER hedge close
        // while the PREVIOUS one's order(s) haven't resolved yet. Unlike the
        // strategy-wide hasAnyPending (deliberately not used here — a hedge
        // must still be able to fire while an entry BATCH is pending, see
        // StrategyBase::onTimerEvent's comment), this checks only the exact
        // symbol(s) THIS hedge block's own last close targeted — so entry
        // batches on other symbols never block a hedge, but a hedge close
        // that's still pending blocks the NEXT hedge signal until it's done.
        // Without this, onTick+onTimer both calling _evaluate every ~2s (or
        // faster on live ticks) could queue a fresh full-short-qty close
        // signal before the prior one's fill even landed, stacking closes
        // against a moving netQty() target (this is what caused the runaway
        // over-buying seen in hedge_position.csv — resultingNetQty climbing
        // from short into a large long position).
        for (auto sym : _pendingHedgeSyms) {
            if (ctx.hasPending(GAMMA_SHORT_V3_ID, sym)) {
                ctx.log("[GS3 Hedge] previous hedge close on sym=" + StrategyBase::str(sym)
                         + " still pending — skipping this evaluation");
                return {};
            }
        }
        _pendingHedgeSyms.clear();

        if (std::abs(PO) <= hedgePoint) return {};

        // Same sizing rule as V1: hedge a lot-rounded |portfolio delta|/2.
        // V3 differs only in the instrument action: instead of constructing a
        // synthetic forward, BUY back that total quantity from the most-ITM
        // short CE or PE legs, capped by the actual short quantity available.
        double qtyRaw = std::abs(pg.D) / 2.0;
        SIGNED_LONG hedgeLots = (SIGNED_LONG)(qtyRaw / (double)_p.lotSize);
        if (hedgeLots <= 0) return {};
        SIGNED_LONG hedgeQtyRemaining = hedgeLots * _p.lotSize;

        // Delta imbalanced. Reduce the most-ITM short legs first:
        //   D<0 (spot up,   CEs ITM) → close short CEs, lowest  strike (most ITM) first
        //   D>0 (spot down, PEs ITM) → close short PEs, highest strike (most ITM) first
        // The total BUY quantity across all emitted signals never exceeds the
        // V1-style |D|/2 budget above.
        const bool callSide = (pg.D < 0);

        // Snapshot "at order time" context — read back by exit's onFill so
        // the [TRADE] log shows the greeks/PO that justified this ITM close.
        ctx.snapshotOrder(GAMMA_SHORT_V3_ID, spot, pg.D, pg.G, pg.Thet, PO,
                           callSide ? "CLOSE_ITM_CE" : "CLOSE_ITM_PE");

        struct CloseLeg { double K; SIGNED_LONG sym; SIGNED_LONG qty; double delta; };
        std::vector<CloseLeg> cand;
        for (auto& [K, pair] : _sig.chain()) {
            SIGNED_LONG legSym = callSide ? pair.ceId : pair.peId;
            if (!legSym) continue;
            SIGNED_LONG q = ctx.netQty(GAMMA_SHORT_V3_ID, legSym);
            if (q >= 0) continue;                       // only shorts
            double px = ctx.ltp(legSym);
            if (px <= 0) continue;
            double iv = ctx.impliedVol(px, spot, K, T, r, callSide, 0.2);
            double dl = ctx.computeGreeks(spot, K, T, r, iv, callSide).delta;
            cand.push_back({K, legSym, -q /*abs qty*/, dl});
        }
        // Most ITM first: CE → lowest strike, PE → highest strike.
        std::sort(cand.begin(), cand.end(), [callSide](const CloseLeg& a, const CloseLeg& b){
            return callSide ? (a.K < b.K) : (a.K > b.K);
        });

        std::vector<std::pair<Signal, SignalMeta>> out;
        double Dproj = pg.D;
        for (auto& leg : cand) {
            if (hedgeQtyRemaining <= 0) break;

            // Place only whole lots and never buy more than the live short at
            // this strike. Any remaining |D|/2 budget continues into the next
            // most-ITM strike on the same CE/PE side.
            SIGNED_LONG availableLots = leg.qty / _p.lotSize;
            if (availableLots <= 0) continue;
            SIGNED_LONG availableQty = availableLots * _p.lotSize;
            SIGNED_LONG buyQty = std::min(hedgeQtyRemaining, availableQty);
            if (buyQty <= 0) continue;

            Dproj += leg.delta * (double)buyQty;
            hedgeQtyRemaining -= buyQty;

            Signal s;
            s.type       = callSide ? SignalType::FORWARD_HEDGE   // decision: BUY this CE
                                    : SignalType::REVERSE_HEDGE;  // decision: BUY this PE
            s.strategyId = GAMMA_SHORT_V3_ID;
            s.priority   = SIG_PRIORITY_HEDGE;
            s.tsMs       = ctx.nowMs();
            s.sym        = leg.sym;
            s.K          = leg.K;
            s.value      = (double)buyQty;
            out.push_back({s, staticMeta(0)});

            ctx.log("[GS3 Hedge] reduce " + std::string(callSide ? "ITM_CE" : "ITM_PE")
                     + " K=" + StrategyBase::str(leg.K)
                     + " qty=" + StrategyBase::str(buyQty)
                     + " hedgeTargetQty=" + StrategyBase::str(hedgeLots * _p.lotSize)
                     + " Dproj=" + std::to_string(Dproj));
        }

        if (out.empty()) {
            ctx.log("[GS3 Hedge] imbalanced but no short " +
                     std::string(callSide ? "CE" : "PE") + " to close");
            return {};
        }
        _lastHedgeMs = ctx.nowMs();
        // Remember exactly which symbols this hedge close targeted, so the
        // NEXT call to _evaluate (whether from onTick or onTimer) refuses to
        // emit another hedge signal until every one of these has no pending
        // order left — see the gate above.
        _pendingHedgeSyms.clear();
        for (auto& [sig, meta] : out) _pendingHedgeSyms.push_back(sig.sym);
        return out;
    }

private:
    std::vector<SIGNED_LONG> _pendingHedgeSyms;   // see gate in _evaluate above
};
