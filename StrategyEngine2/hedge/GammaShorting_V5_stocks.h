#pragma once
/**
 * hedge/GammaShorting_V5_stocks.h
 *
 * Byte-for-byte identical to hedge/GammaShorting_v5.h (same synthetic-
 * forward hedge rule, same DTE-conditional hedge_point, same dynamic ATM
 * strike resolution) — see that file for the full writeup. Only the
 * strategy id/params/signal types differ. _p.lotSize here is the value
 * signal/GammaShorting_V5_stocks.h's onSetup resolved from the traded
 * symbol's own SymbolStaticData, not a frontend param — this file reads it
 * through the exact same _p.lotSize call site either way.
 */
#include "../includes/StrategyBase.h"
#include "../includes/IBlock.h"
#include "../strategies/GammaShorting_V5_stocks/frontend_params.h"
#include "../strategies/GammaShorting_V5_stocks/id.h"
#include "../signal/GammaShorting_V5_stocks.h"
#include <cmath>
#include <vector>
#include <limits>

class GammaShortV5StocksHedge : public IHedgeBlock {
public:
    explicit GammaShortV5StocksHedge(const GammaShortV5StocksSignal& sig)
        : _p(sig.params()), _sig(sig) {}

    int  strategyId() const override { return GAMMA_SHORT_V5_STOCKS_ID; }
    void readParams(StrategyBase&) override {}
    void onSetup(StrategyContext& ctx) override {
        ctx.log("[GS5Stocks Hedge] cooldown=" + StrategyBase::str(_p.hedgeCooldownSec) + "s"
                 + " (dynamic ATM forward, hedge_point = sqrt(|theta|/(2|gamma|)) "
                 + "or StraddlePrice/3 if DTE<2)");
    }

    std::vector<std::pair<Signal,SignalMeta>>
    onTick(SIGNED_LONG sym, StrategyContext& ctx) override {

        SIGNED_LONG ceLow = _sig.activeCELow();
        SIGNED_LONG peLow = _sig.activePELow();
        if (!ceLow && !peLow) return {};
        {
            SIGNED_LONG netSym = ctx.netQty(GAMMA_SHORT_V5_STOCKS_ID, sym);
            const char* reason =
                (sym == ceLow) ? "==ceLow" :
                (sym == peLow) ? "==peLow" :
                (netSym != 0)  ? "pos!=0"  : nullptr;
            if (!reason) return {};
        }

        SIGNED_LONG ceLowNet = ceLow ? ctx.netQty(GAMMA_SHORT_V5_STOCKS_ID, ceLow) : 0;
        SIGNED_LONG peLowNet = peLow ? ctx.netQty(GAMMA_SHORT_V5_STOCKS_ID, peLow) : 0;
        SIGNED_LONG ce, pe;
        if (ceLowNet < 0) {
            ce = ceLow; pe = peLow;
        } else if (peLowNet < 0) {
            ce = ceLow; pe = peLow;
        } else {
            ctx.log("[GS5Stocks Hedge] guard blocked: neither CE("
                     + StrategyBase::str(ceLow) + ")=" + StrategyBase::str(ceLowNet)
                     + " nor PE(" + StrategyBase::str(peLow) + ")=" + StrategyBase::str(peLowNet)
                     + " at KLow is short — nothing to hedge");
            return {};
        }

        if (ctx.hasPending(GAMMA_SHORT_V5_STOCKS_ID, ceLow) ||
            ctx.hasPending(GAMMA_SHORT_V5_STOCKS_ID, peLow)) return {};

        int64_t nowMs = ctx.nowMs();
        if (nowMs - _lastComputeMs < 500LL) return {};
        _lastComputeMs = nowMs;

        if (_lastHedgeMs > 0 &&
            nowMs - _lastHedgeMs < _p.hedgeCooldownSec * 1000LL) return {};

        double K0   = _sig.activeKLow();
        double T    = ctx.dteYearsOf(_p.symbolIdCE);   // YEARS
        T*=365;
        double r    = _p.rate();
        double spot = _sig.atmParitySpot(ctx);
        ctx.log("gshedgev5stocks: k0= "+std::to_string(K0)+" spot= "+std::to_string(spot) +" tte: "+std::to_string(T));
        if (spot <= 0 || T <= 0) return {};
        std::vector<OptionLeg> legs;
        for (auto& [K, pair] : _sig.chain()) {
            if (pair.ceId) {
                SIGNED_LONG q = ctx.netQty(GAMMA_SHORT_V5_STOCKS_ID, pair.ceId);
                if (q != 0) {
                    double px = ctx.ltp(pair.ceId);
                    if (px > 0) legs.push_back({ px, spot, K, T, r, (double)q, true });
                }
            }
            if (pair.peId) {
                SIGNED_LONG q = ctx.netQty(GAMMA_SHORT_V5_STOCKS_ID, pair.peId);
                if (q != 0) {
                    double px = ctx.ltp(pair.peId);
                    if (px > 0) legs.push_back({ px, spot, K, T, r, (double)q, false });
                }
            }
        }
        if (legs.empty()) return {};

        auto pg = ctx.netGreeks(legs);
        ctx.log("gshedgev5stocks G = "+std::to_string(pg.G)+ " D= "+std::to_string(pg.D));
        if (std::abs(pg.G) < 1e-9) return {};

        double x = pg.D / pg.G;

        double dteDays = T;
        double hedgePoint;
        if (dteDays < 2.0) {
            double anchorCe = ctx.ltp(ce), anchorPe = ctx.ltp(pe);
            if (anchorCe <= 0 || anchorPe <= 0) return {};
            double straddlePrice = anchorCe + anchorPe;
            hedgePoint = straddlePrice / 3.0;
        } else {
            hedgePoint = std::sqrt(std::abs(pg.Thet) / (2.0 * std::abs(pg.G)));
        }
        if (hedgePoint <= 0.0) return {};
        double Tyrs = T/365;
        double ivCE = ctx.impliedVol(ctx.ltp(ce), spot, K0, Tyrs, r, true,  0.2);
        double ivPE = ctx.impliedVol(ctx.ltp(pe), spot, K0, Tyrs, r, false, 0.2);

        ctx.log("[GS5Stocks Hedge] D= " +std::to_string(pg.D)+" G ="+std::to_string(pg.G)+" pg.thet: "+std::to_string(pg.Thet)+" V="+std::to_string(pg.V)+ " hegPt: "+std::to_string(hedgePoint)+" x = "+std::to_string(x)
                 + " ivCE=" + std::to_string(ivCE*100.0) + "%"
                 + " ivPE=" + std::to_string(ivPE*100.0) + "%");

        if (std::abs(x) <= hedgePoint) return {};

        double qtyRaw = std::abs(pg.D)/2.0;
        if (qtyRaw < 1e-9) return {};
        SIGNED_LONG lots = (SIGNED_LONG)(qtyRaw / (double)_p.lotSize);
        if (lots <= 0) return {};
        SIGNED_LONG qty = lots * _p.lotSize;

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

        bool shortForward = (pg.D > 0);
        SignalType type = shortForward ? SignalType::FORWARD_HEDGE
                                        : SignalType::REVERSE_HEDGE;

        _lastHedgeMs = ctx.nowMs();

        char buf[200];
        snprintf(buf, sizeof(buf),
                 "D=%.4f G=%.6f Th=%.4f x=%.2f hedge_point=%.2f -> "
                 "%s forward K=%.0f ce=%lld pe=%lld qty=%lld",
                 pg.D, pg.G, pg.Thet, x, hedgePoint,
                 shortForward ? "SHORT" : "LONG",
                 atmK, (long long)atmCe, (long long)atmPe, (long long)qty);

        Signal sig;
        sig.type       = type;
        sig.strategyId = GAMMA_SHORT_V5_STOCKS_ID;
        sig.priority   = SIG_PRIORITY_HEDGE;
        sig.tsMs       = ctx.nowMs();
        sig.value      = (double)qty;
        sig.K          = atmK;
        sig.sym        = atmCe;

        ctx.log("[GS5Stocks Hedge] " + std::string(signalName(type)) + " " + buf);

        ctx.snapshotOrder(GAMMA_SHORT_V5_STOCKS_ID, spot, pg.D, pg.G, pg.Thet, x,
                          signalName(type));

        return {{sig, staticMeta(0)}};
    }

private:
    const GS5Stocks::Params&       _p;
    const GammaShortV5StocksSignal& _sig;
    int64_t _lastHedgeMs   = 0;
    int64_t _lastComputeMs = 0;
};
