#pragma once
/**
 * includes/InternalNetter.h
 *
 * Cross-strategy netting. If Strategy A wants to BUY 100 CE
 * and Strategy B wants to SELL 100 CE, match them internally
 * (PM updated at mid-price, no exchange round-trip).
 *
 * Only the residual goes to market.
 */
#include "OrderReq.h"
#include "PositionManager.h"
#include <map>
#include <vector>
#include <functional>
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <set>

class InternalNetter {
public:
    struct InternalTrade {
        SIGNED_LONG sym;
        SIGNED_LONG qty;
        int         buyerSid;
        int         sellerSid;
        double      midPx;
    };

    // handleBase: starting handle for internal fills (use a range above
    //             normal order handles to avoid collisions)
    explicit InternalNetter(int handleBase = 80000)
        : _h(handleBase) {}

    // Nets orders across strategies.
    // Modifies pm (internal fills). Returns orders for market.
    std::vector<OrderReq> net(
        const std::vector<OrderReq>& ordersIn,
        PositionManager&             pm,
        std::function<double(SIGNED_LONG)> midFn,
        int lotSize = 1)
    {
        _trades.clear();
        if (ordersIn.empty()) return {};

        // Separate into buys and sells per symbol
        std::map<SIGNED_LONG, std::vector<OrderReq>> buys, sells;
        for (auto req : ordersIn) {
            SIGNED_LONG qty = _qty(req, lotSize);
            if (qty <= 0) continue;
            bool isBuy = (req.lotMultiple > 0) ||
                         (req.exactQty > 0 && req.lotMultiple >= 0);
            (isBuy ? buys : sells)[req.symbol].push_back(req);
        }

        std::vector<OrderReq> market;
        std::set<SIGNED_LONG> netted;

        for (auto& [sym, bv] : buys) {
            auto sit = sells.find(sym);
            if (sit == sells.end()) {
                for (auto& r : bv) if (_qty(r,lotSize)>0) market.push_back(r);
                continue;
            }
            netted.insert(sym);
            auto& sv = sit->second;

            SIGNED_LONG totalBuy  = _totalQty(bv, lotSize);
            SIGNED_LONG totalSell = _totalQty(sv, lotSize);
            SIGNED_LONG netQty    = std::min(totalBuy, totalSell);
            netQty = (netQty / lotSize) * lotSize;   // round to lot

            if (netQty <= 0) {
                for (auto& r : bv) market.push_back(r);
                for (auto& r : sv) market.push_back(r);
                continue;
            }

            double midPx   = midFn(sym);
            SIGNED_LONG px = (SIGNED_LONG)(midPx * 100.0);
            fprintf(stderr,"[Netter] sym=%lld internal=%lld lots midPx=%.2f\n",
                    (long long)sym,(long long)(netQty/lotSize),midPx);

            // Apply internal fills proportionally
            _applyInternal(bv,  netQty, sym, px, true,  pm, lotSize);
            _applyInternal(sv,  netQty, sym, px, false, pm, lotSize);

            // Residual to market
            for (auto& r : bv) if (_qty(r,lotSize) > 0) market.push_back(r);
            for (auto& r : sv) if (_qty(r,lotSize) > 0) market.push_back(r);
            _trades.push_back({sym, netQty, -1, -1, midPx});
        }

        // Symbols with no opposite side
        for (auto& [sym, sv] : sells)
            if (!netted.count(sym))
                for (auto& r : sv) if (_qty(r,lotSize)>0) market.push_back(r);

        return market;
    }

    const std::vector<InternalTrade>& lastTrades() const { return _trades; }

private:
    int _h;  // internal handle counter
    std::vector<InternalTrade> _trades;

    static SIGNED_LONG _qty(const OrderReq& r, int ls) {
        return r.exactQty > 0 ? r.exactQty
                               : (SIGNED_LONG)std::abs(r.lotMultiple) * ls;
    }
    static SIGNED_LONG _totalQty(const std::vector<OrderReq>& v, int ls) {
        SIGNED_LONG t=0; for(auto& r:v) t+=_qty(r,ls); return t;
    }

    // Apply up to netQty of internal fills to orders (modifies qty in place)
    void _applyInternal(std::vector<OrderReq>& orders, SIGNED_LONG netQty,
                        SIGNED_LONG sym, SIGNED_LONG pxPaise, bool isBuy,
                        PositionManager& pm, int ls) {
        SIGNED_LONG rem = netQty;
        for (auto& req : orders) {
            if (rem <= 0) break;
            SIGNED_LONG qty  = _qty(req, ls);
            SIGNED_LONG fill = std::min(qty, rem);
            fill = (fill / ls) * ls;
            if (fill <= 0) continue;

            pm.registerOrder(_h, req.strategyId, sym,
                             isBuy ? fill : -fill, ls, "internal_net");
            pm.onFill(_h++, pxPaise, fill);

            // Reduce remaining order qty
            if (req.exactQty > 0) req.exactQty -= fill;
            else req.lotMultiple -= (int)((isBuy?fill:-fill)/ls);
            rem -= fill;
        }
    }
};