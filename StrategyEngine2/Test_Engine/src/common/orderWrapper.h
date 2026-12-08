#pragma once
/**
 * includes_Test/src/common/orderWrapper.h
 *
 * Stand-in for muTrade's orderWrapper.h — OFFLINE UNIT TESTS ONLY.
 *
 * WHY THIS ODD PATH: includes/CircularOrderPool.h hardcodes
 *     #include <../src/common/orderWrapper.h>
 * an ANGLE-bracket include of a relative path, so the compiler resolves it
 * against each -I directory. With `-I includes_Test/mock_api` that lands
 * exactly here (mock_api/../src/common/). The directory layout is therefore
 * dictated by production code we deliberately do not modify.
 *
 * ── One class, up to three legs ───────────────────────────────────────────────
 * CircularOrderPool stores wrappers BY VALUE in a std::deque<OrderWrapper>, and
 * StrategyBase's combo pools feed it OrderWrapperAPI objects — which therefore
 * get SLICED down to OrderWrapper. StrategyBase then calls getLeg1OrderId() and
 * the multi-leg newOrder() overloads on the sliced result. For that to work at
 * all, every leg's state must live in OrderWrapper itself; OrderWrapperAPI only
 * adds constructors and no data members, so the slice loses nothing.
 *
 * ── OrderId stability ─────────────────────────────────────────────────────────
 * StrategyBase keys _recs on OrderId*. Wrappers are copied and moved constantly
 * inside the pool's deque, so OrderIds are held via shared_ptr: a copied wrapper
 * points at the SAME OrderId objects rather than relocating them.
 */
#include "sgContext.h"

#include <memory>
#include <vector>

namespace API2 {
namespace COMMON {

class OrderWrapper {
public:
    OrderWrapper() = default;

    // ── Single-leg (buildOrderPool / buildOrderPoolDay / buildOrderPoolMarket) ─
    OrderWrapper(Instrument* inst,
                 DATA_TYPES::OrderMode mode,
                 SGContext* /*ctx*/,
                 AccountDetail& /*acc*/,
                 DATA_TYPES::OrderType     type     = CONSTANTS::CMD_OrderType_LIMIT,
                 DATA_TYPES::OrderValidity validity = CONSTANTS::CMD_OrderValidity_IOC)
        : _type(type), _validity(validity) {
        _addLeg(inst, mode);
    }

    // ── Multi-leg combo. Multileg wrappers carry no validity flag in muTrade's
    //    API — they behave as IOC. ────────────────────────────────────────────
    OrderWrapper(SGContext* /*ctx*/,
                 Instrument* i1, DATA_TYPES::OrderMode m1, AccountDetail& /*a1*/,
                 Instrument* i2, DATA_TYPES::OrderMode m2, AccountDetail& /*a2*/)
        : _type(CONSTANTS::CMD_OrderType_LIMIT),
          _validity(CONSTANTS::CMD_OrderValidity_IOC) {
        _addLeg(i1, m1); _addLeg(i2, m2);
    }
    OrderWrapper(SGContext* /*ctx*/,
                 Instrument* i1, DATA_TYPES::OrderMode m1, AccountDetail& /*a1*/,
                 Instrument* i2, DATA_TYPES::OrderMode m2, AccountDetail& /*a2*/,
                 Instrument* i3, DATA_TYPES::OrderMode m3, AccountDetail& /*a3*/)
        : _type(CONSTANTS::CMD_OrderType_LIMIT),
          _validity(CONSTANTS::CMD_OrderValidity_IOC) {
        _addLeg(i1, m1); _addLeg(i2, m2); _addLeg(i3, m3);
    }

    virtual ~OrderWrapper() = default;

    // ── Leg order ids. _orderId is a PUBLIC member because StrategyBase's
    //    _placeOne() indexes _recs with `w->_orderId` directly. ───────────────
    OrderId* _orderId = nullptr;                       // leg 1 (single-leg path)
    OrderId* getLeg1OrderId() const { return _leg(0); }
    OrderId* getLeg2OrderId() const { return _leg(1); }
    OrderId* getLeg3OrderId() const { return _leg(2); }

    // ── Send ──────────────────────────────────────────────────────────────────
    // Single leg. StrategyBase calls newOrder(rs, px, qty, px) — the 4th arg is
    // the disclosed/trigger price and is unused offline.
    void newOrder(DATA_TYPES::RiskStatus& rs, SIGNED_LONG px, SIGNED_LONG qty,
                  SIGNED_LONG /*px2*/ = 0) {
        rs = CONSTANTS::RSP_RiskStatus_SUCCESS;
        _send(0, px, qty);
    }
    // Two-leg combo: newOrder(rs, p1, q1, p2, q2)
    void newOrder(DATA_TYPES::RiskStatus& rs,
                  SIGNED_LONG p1, SIGNED_LONG q1,
                  SIGNED_LONG p2, SIGNED_LONG q2) {
        rs = CONSTANTS::RSP_RiskStatus_SUCCESS;
        _send(0, p1, q1); _send(1, p2, q2);
    }
    // Three-leg combo: newOrder(rs, p1, q1, p2, q2, p3, q3)
    void newOrder(DATA_TYPES::RiskStatus& rs,
                  SIGNED_LONG p1, SIGNED_LONG q1,
                  SIGNED_LONG p2, SIGNED_LONG q2,
                  SIGNED_LONG p3, SIGNED_LONG q3) {
        rs = CONSTANTS::RSP_RiskStatus_SUCCESS;
        _send(0, p1, q1); _send(1, p2, q2); _send(2, p3, q3);
    }

    // ── Amend / pull ──────────────────────────────────────────────────────────
    void replaceOrder(DATA_TYPES::RiskStatus& rs, SIGNED_LONG px, SIGNED_LONG qty) {
        rs = CONSTANTS::RSP_RiskStatus_SUCCESS;
        for (auto& lg : _legs) {
            if (!lg.sent) continue;
            lg.px = px; lg.qty = qty;
            MockExchange::instance().replace(lg.oid.get(), px, qty);
        }
    }
    void cancelOrder(DATA_TYPES::RiskStatus& rs) {
        rs = CONSTANTS::RSP_RiskStatus_SUCCESS;
        for (auto& lg : _legs)
            if (lg.sent) MockExchange::instance().cancel(lg.oid.get());
    }

    // ── Confirmation bookkeeping ──────────────────────────────────────────────
    // Mirrors the real wrapper: these getters only advance inside
    // processConfirmation(), which StrategyBase calls from the fill/cancel/reject
    // callbacks — never from onConfirmed. A freshly resting order therefore still
    // reads 0 here, which is precisely why StrategyBase keeps its own
    // Rec::liveQty / Rec::livePx mirror. Keep it that way.
    void processConfirmation(OrderConfirmation& c) {
        _lastFilledQty += c.getLastFillQuantity();
        _lastQty        = c.getOrderQuantity();
        _lastQuotedPx   = c.getOrderPrice();
    }
    SIGNED_LONG getLastQuantity()       const { return _lastQty; }
    SIGNED_LONG getLastFilledQuantity() const { return _lastFilledQty; }
    SIGNED_LONG getLastQuotedPrice()    const { return _lastQuotedPx; }

    // Returned to the pool: clear per-order state and drop any order the
    // exchange still holds against these OrderIds, so a reused wrapper can
    // never collide with its previous life.
    void reset() {
        for (auto& lg : _legs) {
            MockExchange::instance().forget(lg.oid.get());
            lg.sent = false; lg.px = 0; lg.qty = 0;
        }
        _lastQty = _lastFilledQty = _lastQuotedPx = 0;
    }

    size_t legCount() const { return _legs.size(); }

private:
    struct Leg {
        std::shared_ptr<OrderId> oid;    // shared so wrapper copies keep the address
        Instrument*              inst = nullptr;
        DATA_TYPES::OrderMode    mode = CONSTANTS::CMD_OrderMode_BUY;
        SIGNED_LONG              px = 0, qty = 0;
        bool                     sent = false;
    };

    void _addLeg(Instrument* inst, DATA_TYPES::OrderMode mode) {
        Leg lg;
        lg.oid  = std::make_shared<OrderId>(MockExchange::instance().nextOrderId());
        lg.inst = inst;
        lg.mode = mode;
        _legs.push_back(lg);
        _orderId = _legs.front().oid.get();   // leg-1 alias for _placeOne
    }

    OrderId* _leg(size_t i) const {
        return i < _legs.size() ? _legs[i].oid.get() : nullptr;
    }

    void _send(size_t i, SIGNED_LONG px, SIGNED_LONG qty) {
        if (i >= _legs.size()) return;
        Leg& lg = _legs[i];
        lg.px = px; lg.qty = qty; lg.sent = true;
        MockExchange::instance().submit(
            lg.oid.get(),
            lg.inst ? lg.inst->getSymbolId() : 0,
            px, qty,
            lg.mode == CONSTANTS::CMD_OrderMode_BUY,
            _type, _validity);
    }

    std::vector<Leg>          _legs;
    DATA_TYPES::OrderType     _type     = CONSTANTS::CMD_OrderType_LIMIT;
    DATA_TYPES::OrderValidity _validity = CONSTANTS::CMD_OrderValidity_IOC;
    SIGNED_LONG               _lastQty = 0, _lastFilledQty = 0, _lastQuotedPx = 0;
};

/**
 * Multileg wrapper. Adds ONLY constructors — no data members — so that being
 * sliced into OrderWrapper by CircularOrderPool::addWrapper(OrderWrapper) is
 * lossless. See the file header.
 */
class OrderWrapperAPI : public OrderWrapper {
public:
    OrderWrapperAPI(SGContext* ctx,
                    Instrument* i1, DATA_TYPES::OrderMode m1, AccountDetail& a1,
                    Instrument* i2, DATA_TYPES::OrderMode m2, AccountDetail& a2)
        : OrderWrapper(ctx, i1, m1, a1, i2, m2, a2) {}

    OrderWrapperAPI(SGContext* ctx,
                    Instrument* i1, DATA_TYPES::OrderMode m1, AccountDetail& a1,
                    Instrument* i2, DATA_TYPES::OrderMode m2, AccountDetail& a2,
                    Instrument* i3, DATA_TYPES::OrderMode m3, AccountDetail& a3)
        : OrderWrapper(ctx, i1, m1, a1, i2, m2, a2, i3, m3, a3) {}
};

} // namespace COMMON
} // namespace API2
