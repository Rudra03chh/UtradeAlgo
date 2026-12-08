#pragma once
/**
 * hedge/GammaShorting.h
 *
 * Direct C++ port of the Python reference (GammaShort/hedge.py),
 * adapted for the zone-based entry (which may hold a straddle at ONE
 * strike, or a strangle across TWO strikes — see signal/GammaShorting.h).
 *
 * On every tick, computes net delta (D), gamma (G), theta (Th) from the
 * FULL book (entry legs at KLow and/or KHigh, plus any strikes added by
 * prior hedges), then applies a symbol-aware, expiry-time-aware hedging
 * rule:
 *
 *     points_out  = D / G
 *
 *     hedge_point = StraddlePrice / 3          if DTE < 2
 *                   sqrt(|theta| / (2*|gamma|)) otherwise
 *
 * When |points_out| > hedge_point, the portfolio is delta-imbalanced.
 * A synthetic forward of quantity qty=|D| is emitted to reduce delta:
 *
 *     D > 0 → SHORT forward (SELL CE + BUY PE) → removes positive delta
 *     D < 0 → LONG  forward (BUY CE + SELL PE) → removes negative delta
 *
 * DYNAMIC STRIKE: the ATM strike is RE-RESOLVED from the live chain each
 * time a hedge fires (nearest strike to current spot) — not fixed at
 * entry, and not necessarily KLow/KHigh from the original zone entry.
 * The resolved CE/PE symbols + strike are carried directly on the Signal
 * (sig.sym = ceSym, sig.K = strike, sig.value = qty).
 *
 * Cooldown: hedgeCooldownSec between consecutive hedges.
 *
 * GREEKS DISPLAY IS TIMER-DRIVEN, NOT TICK-ONLY: the Greeks
 * compute-and-display work (_evaluate below) is shared by onTick AND
 * onTimer (StrategyBase::onTimerEvent, every ~2s, independent of market
 * ticks — see IHedgeBlock::onTimer in IBlock.h). Previously this only ran
 * from onTick, so the frontend's delta/gamma/theta/pointsOut fields (and
 * this block's own diagnostic log line) went stale — or looked like they
 * "only update when a hedge fires" — whenever ticks were sparse on the
 * anchor/held symbols. onTick still gets to run it a little sooner than
 * the next timer pass when a live tick lands; onTimer is the reliable
 * backstop that guarantees a refresh at least every ~2s regardless.
 */
#include "../includes/StrategyBase.h"
#include "../includes/IBlock.h"
#include "../strategies/GammaShorting_v1/frontend_params.h"
#include "../strategies/GammaShorting_v1/id.h"
#include "../signal/GammaShorting_v1.h"
#include <cmath>
#include <vector>
#include <limits>
#include <list>

class GammaShortHedge : public IHedgeBlock {
public:
    explicit GammaShortHedge(GammaShortSignal& sig)
        : _p(sig.params()), _sig(sig) {}

    int  strategyId() const override { return GAMMA_SHORT_V1_ID; }
    void readParams(StrategyBase&) override {}
    void onSetup(StrategyContext& ctx) override {
        ctx.log("[GS Hedge] cooldown=" + StrategyBase::str(_p.hedgeCooldownSec) + "s"
                 + " (dynamic ATM forward, hedge_point = sqrt(|theta|/(2|gamma|)) "
                 + "or StraddlePrice/3 if DTE<2)");
    }

    std::vector<std::pair<Signal,SignalMeta>>
    onTick(SIGNED_LONG sym, StrategyContext& ctx) override {
        // Gate: only process ticks for the anchor pair (used for spot-via-parity
        // and the anchor position) OR any symbol we hold a position in (hedge
        // legs at other strikes). All other subscribed strikes are skipped.
        // This gate is tick-specific (needs `sym`) — onTimer (below) has no
        // symbol to gate on, so it always evaluates, relying on _evaluate's
        // own "is there actually a short leg" check to no-op cheaply when flat.
        SIGNED_LONG ceLow = _sig.activeCELow();
        SIGNED_LONG peLow = _sig.activePELow();
        if (!ceLow && !peLow) return {};
        SIGNED_LONG netSym = ctx.netQty(GAMMA_SHORT_V1_ID, sym);
        bool relevant = (sym == ceLow) || (sym == peLow) || (netSym != 0);
        if (!relevant) return {};
        return _evaluate(ctx);
    }

    // Reliable backstop trigger — see file header. Runs the SAME Greeks
    // compute-and-display (and hedge-fire) logic as onTick, so it can't go
    // stale just because no market tick happened to land on a relevant
    // symbol in the last ~2 seconds.
    std::vector<std::pair<Signal,SignalMeta>>
    onTimer(StrategyContext& ctx) override {
        return _evaluate(ctx);
    }

private:
    const GS::Params&       _p;
    GammaShortSignal& _sig;
    int64_t _lastHedgeMs   = 0;
    int64_t _lastComputeMs = 0;

    // Shared by onTick/onTimer — see file header. Computes portfolio Greeks,
    // logs + pushes them to the frontend display fields, then (subject to
    // cooldown and the hedge band) may emit a hedge signal.
    std::vector<std::pair<Signal,SignalMeta>>
    _evaluate(StrategyContext& ctx) {
        SIGNED_LONG ceLow = _sig.activeCELow();
        SIGNED_LONG peLow = _sig.activePELow();
        if (!ceLow && !peLow) return {};

        SIGNED_LONG ceLowNet = ceLow ? ctx.netQty(GAMMA_SHORT_V1_ID, ceLow) : 0;
        SIGNED_LONG peLowNet = peLow ? ctx.netQty(GAMMA_SHORT_V1_ID, peLow) : 0;
        // Anchor = whichever leg is actually short. If ZONE_MID, this will
        // always resolve to the PE (the CE's net is permanently 0).
        SIGNED_LONG ce, pe;
        if (ceLowNet < 0) {
            ce = ceLow; pe = peLow;
        } else if (peLowNet < 0) {
            ce = ceLow; pe = peLow;
        } else {
            ctx.log("[GS Hedge] guard blocked: neither CE("
                     + StrategyBase::str(ceLow) + ")=" + StrategyBase::str(ceLowNet)
                     + " nor PE(" + StrategyBase::str(peLow) + ")=" + StrategyBase::str(peLowNet)
                     + " at KLow is short — nothing to hedge");
            return {};
        }

        // Deliberately NOT gated on hasPending(ceLow/peLow): the entry can
        // take several batches to fully build, and blocking the hedge for
        // that whole window meant a partially-built position that already
        // breached the hedge band sat unhedged until the LAST entry batch
        // cleared — hedge must be able to fire mid-build, not just after.
        // netQty() below already reflects only what has actually FILLED, so
        // Greeks are computed off the real partial position, never the
        // eventual target — safe to evaluate regardless of pending entry
        // orders. Once queued, the hedge signal's higher priority
        // (SIG_PRIORITY_HEDGE=100 > SIG_PRIORITY_ENTRY=10) preempts the
        // entry's NEXT batch — see StrategySignalQueue::advance(), which can
        // only switch signals between batches (never mid-batch, since
        // ordersPending() blocks advance() entirely while a batch is in
        // flight) — so the earliest safe preemption point is exactly when
        // this fires.

        // Throttle Greek computation to at most once per 500ms. Multiple chain
        // symbols tick within microseconds of each other; without this, the full
        // Greeks are recomputed 5-10x per burst with identical results.
        int64_t nowMs = ctx.nowMs();
        if (nowMs - _lastComputeMs < 500LL) return {};
        _lastComputeMs = nowMs;

        double K0   = _sig.activeKLow();
        double T    = ctx.dteYearsOf(_p.symbolIdCE);   // YEARS
        T*=365;
        double r    = _p.rate();
        // Spot: future price → nearest subscribed strike (ATM) → put-call
        // parity at that strike (parity uses T in years internally).
        double spot = _sig.atmParitySpot(ctx);
        ctx.log("gshedgev12: k0= "+std::to_string(K0)+" spot= "+std::to_string(spot) +" tte: "+std::to_string(T));
        if (spot <= 0 || T <= 0) return {};
        // ── Net portfolio Greeks across EVERY held leg ───────────────────────
        // Covers KLow's legs, KHigh's legs (if ZONE_MID/HIGH holds a
        // second strike), AND any strike previously added by a prior
        // hedge — scans the FULL chain for non-zero positions, not just
        // the original entry strikes.
        // refIv: frontend-configurable Newton-Raphson seed AND fallback for
        // impliedVol() — when the solve NaNs on a bad quote (illiquid
        // strike, stale bid/ask), this is what delta/gamma/theta get
        // computed with instead of NaN poisoning the whole portfolio sum.
        // See _p.refIvX100 in strategies/GammaShorting_v1/frontend_params.h.
        double refIv = _p.refIv();
        std::vector<OptionLeg> legs;
        for (auto& [K, pair] : _sig.chain()) {
            if (pair.ceId) {
                SIGNED_LONG q = ctx.netQty(GAMMA_SHORT_V1_ID, pair.ceId);
                if (q != 0) {
                    double px = ctx.ltp(pair.ceId);
                    if (px > 0) legs.push_back({ px, spot, K, T, r, (double)q, true, refIv });
                }
            }
            if (pair.peId) {
                SIGNED_LONG q = ctx.netQty(GAMMA_SHORT_V1_ID, pair.peId);
                if (q != 0) {
                    double px = ctx.ltp(pair.peId);
                    if (px > 0) legs.push_back({ px, spot, K, T, r, (double)q, false, refIv });
                }
            }
        }
        if (legs.empty()) return {};
        auto pg = ctx.netGreeks(legs);
        if (std::abs(pg.G) < 1e-9) return {};   // gamma_epsilon guard
        // 1. points_out = D / G
        double x = pg.D / pg.G;

        // 2. Hedge point — DTE-conditional, matching the Python exactly.
        double dteDays = T;
        double hedgePoint;
        if (dteDays < 2.0) {
            // StraddlePrice at the current anchor strike (KLow)
            double anchorCe = ctx.ltp(ce), anchorPe = ctx.ltp(pe);
            if (anchorCe <= 0 || anchorPe <= 0) return {};
            double straddlePrice = anchorCe + anchorPe;
            hedgePoint = straddlePrice / 3.0;
        } else {
            hedgePoint = std::sqrt(std::abs(pg.Thet) / (2.0 * std::abs(pg.G)));
        }
        if (hedgePoint <= 0.0) return {};
        // Implied vol of the anchor CE/PE (annualized — T is already in YEARS).
        // Purely informational for the log.
        double Tyrs = T/365;
        double ivCE = ctx.impliedVol(ctx.ltp(ce), spot, K0, Tyrs, r, true,  refIv);
        double ivPE = ctx.impliedVol(ctx.ltp(pe), spot, K0, Tyrs, r, false, refIv);

        ctx.log("[GS Hedge] D= " +std::to_string(pg.D)+" G ="+std::to_string(pg.G)+" pg.thet: "+std::to_string(pg.Thet)+" V="+std::to_string(pg.V)+ " hegPt: "+std::to_string(hedgePoint)+" x = "+std::to_string(x)
                 + " ivCE=" + std::to_string(ivCE*100.0) + "%"
                 + " ivPE=" + std::to_string(ivPE*100.0) + "%");

        // Push delta/gamma/theta/points_out to the frontend's dedicated
        // read-only display fields (Params/params_v1.txt: deltaGSv1/
        // gammaGSv1/thetaGSv1/pointsOutGSv1 — see SampleClearingAlgo's
        // display_greeks()/reqQrySendCustomResponse for the pattern this
        // mirrors). Gated ONLY by the 500ms _lastComputeMs throttle above —
        // deliberately NOT behind the hedge cooldown (checked further below),
        // so delta/gamma/theta/pointsOut/hedgePoint stay visible every 500ms
        // even while a just-fired hedge is on cooldown. All FOUR are
        // total-PORTFOLIO values (pg.* from
        // netGreeks(legs) above, which scans every held leg — straddle AND
        // hedge together), matching "greeks calculated on total position"
        // rather than per-leg. Keys are the BARE params_txt field names
        // (deltaGSv1, not "delta" or "GS Delta") — that's what the frontend
        // matches display fields back to their schema entry by.
        {
            std::list<std::string> fields;
            fields.push_back("deltaGSv1:"     + std::to_string(pg.D));
            fields.push_back("gammaGSv1:"     + std::to_string(pg.G));
            fields.push_back("thetaGSv1:"     + std::to_string(pg.Thet));
            fields.push_back("pointsOutGSv1:" + std::to_string(x));
            if (!ctx.displayFields(fields)) {
                ctx.log("[GS Hedge] WARNING: displayFields to frontend failed");
            }
        }

        // Cooldown after a hedge fires — checked AFTER the greeks are
        // computed/logged/pushed to the frontend above, so D/G/Thet/x/
        // hedgePoint are always visible every 500ms regardless of cooldown
        // state. Only the actual hedge SIGNAL emission below is gated by it.
        if (_lastHedgeMs > 0 &&
            nowMs - _lastHedgeMs < _p.hedgeCooldownSec * 1000LL) return {};

        if (std::abs(x) <= hedgePoint) return {};   // inside band — nothing to do
        // 3. Hedge quantity = |D|  (matches the Python CODE, not the
        //    stale /2 docstring comment)
        double qtyRaw = std::abs(pg.D)/2.0;
        if (qtyRaw < 1e-9) return {};
        // Floor-round to nearest whole lot. D/2 < lotSize → lots=0 → skip hedge.
        SIGNED_LONG lots = (SIGNED_LONG)(qtyRaw / (double)_p.lotSize);
        if (lots <= 0) return {};
        SIGNED_LONG qty = lots * _p.lotSize;

        // ── Resolve ATM strike DYNAMICALLY from the live chain ───────────────
        // Nearest strike to current spot — NOT fixed to KLow/KHigh from
        // the original zone entry. As spot drifts through the day, the
        // forward is built on whichever strike is currently closest to ATM.
        double atmK = 0; SIGNED_LONG atmCe = 0, atmPe = 0;
        double bestDiff = std::numeric_limits<double>::max();
        for (auto& [K, pair] : _sig.chain()) {
            if (!pair.ceId || !pair.peId) continue;
            double diff = std::abs(K - spot);
            if (diff < bestDiff) { bestDiff = diff; atmK = K; atmCe = pair.ceId; atmPe = pair.peId; }
        }
        if (!atmCe || !atmPe) return {};

        double ceQuote = ctx.ltp(atmCe), peQuote = ctx.ltp(atmPe);
        if (ceQuote <= 0 || peQuote <= 0) return {};

        // forward_side: D > 0 → SHORT forward (SELL CE, BUY PE)
        //               D < 0 → LONG  forward (BUY CE, SELL PE)
        bool shortForward = (pg.D > 0);
        SignalType type = shortForward ? SignalType::FORWARD_HEDGE
                                        : SignalType::REVERSE_HEDGE;

        _lastHedgeMs = ctx.nowMs();

        // No META write needed here — the hedge leg that's about to be
        // placed lands in hedge_position.csv the next time exit block's
        // onFill/onTimer calls _sig.saveLegPositions() (which splits by
        // whether a symbol is one of the active straddle legs), same as any
        // other fill. Persistence is purely "what's actually held" via
        // straddle_position.csv/hedge_position.csv — nothing else needed.

        char buf[200];
        snprintf(buf, sizeof(buf),
                 "D=%.4f G=%.6f Th=%.4f x=%.2f hedge_point=%.2f -> "
                 "%s forward K=%.0f ce=%lld pe=%lld qty=%lld",
                 pg.D, pg.G, pg.Thet, x, hedgePoint,
                 shortForward ? "SHORT" : "LONG",
                 atmK, (long long)atmCe, (long long)atmPe, (long long)qty);

        Signal sig;
        sig.type       = type;
        sig.strategyId = GAMMA_SHORT_V1_ID;
        sig.priority   = SIG_PRIORITY_HEDGE;
        sig.tsMs       = ctx.nowMs();
        sig.value      = (double)qty;   // forward quantity
        sig.K          = atmK;          // resolved ATM strike (informational)
        sig.sym        = atmCe;         // CE leg of the forward; PE is the
                                         // chain-paired PE at the same K —
                                         // decision block looks it up via
                                         // _sig.chain() using sig.K.

        ctx.log("[GS Hedge] " + std::string(signalName(type)) + " " + buf);

        // Snapshot "at order time" context — read back by exit's onFill so
        // the [TRADE] log shows the greeks/PO that justified this hedge,
        // not a fresh recompute at (possibly later) fill time.
        ctx.snapshotOrder(GAMMA_SHORT_V1_ID, spot, pg.D, pg.G, pg.Thet, x,
                          signalName(type));

        return {{sig, staticMeta(0)}};
    }
};
