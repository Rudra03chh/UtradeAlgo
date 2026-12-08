#pragma once
/**
 * includes_Test/mock_api/sgContext.h
 *
 * Stand-in for muTrade's sgContext.h — OFFLINE UNIT TESTS ONLY.
 *
 * Provides API2::SGContext (the base class includes/StrategyBase.h derives
 * from) backed by MockExchange: an in-process simulated exchange holding the
 * symbol registry, the quote book, and a matching engine.
 *
 * WHY THE CALLBACKS ARE PUBLIC HERE
 * StrategyBase overrides onTimerEvent/onMarketDataEvent/onFilled/... as PRIVATE
 * members. C++ checks access against the STATIC type, so calling them through
 * an API2::SGContext* still dispatches to StrategyBase's private override. That
 * is how MockExchange and TestHarness pump events into the strategy without a
 * single edit to production code.
 *
 * WHY FILLS ARE DEFERRED, NOT SYNCHRONOUS
 * Filling inside newOrder() would be wrong. StrategyBase::_placeOne() sends the
 * order, but OrderEngine::place() only calls pm.registerOrder(handle,...) AFTER
 * _placeOne returns. A synchronous onFilled would therefore hand PositionManager
 * a fill for a handle it has never seen, corrupting the position. So newOrder()
 * merely PARKS the order; MockExchange::match() delivers the fill callbacks once
 * the whole place pipeline has unwound. match() loops, because a fill can drive
 * _afterFill -> _placeAll -> more orders.
 */
#include "apiDataTypes.h"
#include "apiConstants.h"

#include <boost/shared_ptr.hpp>   // shim -> std::shared_ptr; see mock_api/boost/

#include <algorithm>
#include <cstdio>
#include <deque>
#include <map>
#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

namespace API2 {

class SGContext;

// =============================================================================
//  Instrument + static data
// =============================================================================
namespace COMMON {

class Instrument {
public:
    Instrument() = default;
    Instrument(SIGNED_LONG symId, const SymbolStaticData& sd)
        : _symId(symId), _sd(sd) {}

    SIGNED_LONG       getSymbolId() const { return _symId; }
    SymbolStaticData* getStaticData()     { return &_sd; }

private:
    SIGNED_LONG      _symId = 0;
    SymbolStaticData _sd;
};

/**
 * Order identity. StrategyBase keys its _recs map on OrderId* (raw pointer), so
 * these must have STABLE addresses across the copies/moves an OrderWrapper
 * undergoes inside CircularOrderPool's deque. OrderWrapper therefore owns its
 * OrderIds through shared_ptr — copying a wrapper shares the same OrderId
 * objects rather than relocating them.
 */
class OrderId {
public:
    explicit OrderId(SIGNED_LONG id = 0) : clOrderId(id) {}
    SIGNED_LONG clOrderId = 0;
};

class OrderWrapper;     // defined in mock_api/../src/common/orderWrapper.h

} // namespace COMMON

// =============================================================================
//  Order confirmation
// =============================================================================
class OrderConfirmation {
public:
    SIGNED_LONG getLastFillPrice()    const { return _fillPx;  }
    SIGNED_LONG getLastFillQuantity() const { return _fillQty; }
    SIGNED_LONG getOrderPrice()       const { return _px;      }
    SIGNED_LONG getOrderQuantity()    const { return _qty;     }

    void setLastFillPrice(SIGNED_LONG v)    { _fillPx  = v; }
    void setLastFillQuantity(SIGNED_LONG v) { _fillQty = v; }
    void setOrderPrice(SIGNED_LONG v)       { _px  = v; }
    void setOrderQuantity(SIGNED_LONG v)    { _qty = v; }

private:
    SIGNED_LONG _fillPx = 0, _fillQty = 0, _px = 0, _qty = 0;
};

// =============================================================================
//  Market data — one level of book depth is all StrategyBase reads
// =============================================================================
class MarketData {
public:
    SIGNED_LONG getLastTradePrice() const           { return ltp; }
    SIGNED_LONG getLastTradeQty()   const           { return lastQty; }
    SIGNED_LONG getBidPrice(int /*depth*/) const    { return bid; }
    SIGNED_LONG getAskPrice(int /*depth*/) const    { return ask; }
    SIGNED_LONG getBidQty(int /*depth*/)   const    { return bidQty; }
    SIGNED_LONG getAskQty(int /*depth*/)   const    { return askQty; }

    // All prices in PAISE, matching the live feed.
    SIGNED_LONG bid = 0, ask = 0, ltp = 0;
    SIGNED_LONG bidQty = 0, askQty = 0, lastQty = 1;
    SIGNED_LONG spot = 0;   // not read by StrategyBase; handy for tests
};

// =============================================================================
//  Debug log
// =============================================================================
class DebugLog {
public:
    void saveConfirmation(OrderConfirmation&) {}
    void message(const std::string& m) {
        if (verbose) { fprintf(stderr, "[DBG] %s\n", m.c_str()); fflush(stderr); }
    }
    bool verbose = false;
};

} // namespace API2

// Real SDK exposes this as a macro.
#define DEBUG_MESSAGE(dbg, msg) do { if (dbg) (dbg)->message(msg); } while (0)

namespace API2 {

// =============================================================================
//  Params
// =============================================================================
struct AccountDetail {
    std::string clientId  = "TEST_CLIENT";
    std::string accountId = "TEST_ACCOUNT";
};

class AbstractUserParams {
public:
    virtual ~AbstractUserParams() = default;
};

/**
 * Frontend params. StrategyBase::readParam(key, out) forwards to getValue(),
 * which must LEAVE `out` UNTOUCHED when the key is absent — that is how a
 * strategy's compiled-in defaults (declared in each strategy's
 * frontend_params.h) survive when the frontend does not send that field. Tests
 * therefore only need to set the params they actually care about.
 */
class UserParams : public AbstractUserParams {
public:
    void getValue(const std::string& key, SIGNED_LONG& out) const {
        auto it = _nums.find(key);
        if (it != _nums.end()) out = it->second;
    }
    void getValue(const std::string& key, int& out) const {
        auto it = _nums.find(key);
        if (it != _nums.end()) out = (int)it->second;
    }
    void getValue(const std::string& key, double& out) const {
        auto it = _nums.find(key);
        if (it != _nums.end()) out = (double)it->second;
    }
    void getValue(const std::string& key, std::string& out) const {
        auto it = _strs.find(key);
        if (it != _strs.end()) out = it->second;
    }
    void getValue(const std::string& /*key*/, AccountDetail& out) const {
        out = _account;
    }

    void set(const std::string& key, SIGNED_LONG v)        { _nums[key] = v; }
    void set(const std::string& key, const std::string& v) { _strs[key] = v; }
    void setAccount(const AccountDetail& a)                { _account = a; }
    bool has(const std::string& key) const                 { return _nums.count(key) || _strs.count(key); }

private:
    std::map<std::string, SIGNED_LONG> _nums;
    std::map<std::string, std::string> _strs;
    AccountDetail                      _account;
};

class StrategyParameters {
public:
    explicit StrategyParameters(AbstractUserParams* info = nullptr) : _info(info) {}
    AbstractUserParams* getInfo() const { return _info; }
    void setInfo(AbstractUserParams* i) { _info = i; }

private:
    AbstractUserParams* _info = nullptr;
};

// =============================================================================
//  MockExchange — symbol registry + quote book + matching engine
// =============================================================================

/** How the next order should behave. AUTO runs the matching engine below. */
enum class FillMode {
    AUTO,       // marketability decides (see MockExchange::_matchOne)
    FULL,       // fill the whole qty at the resolved price, regardless
    PARTIAL,    // fill `frac` of qty; IOC then cancels the remainder
    CANCEL,     // zero-fill cancel
    REJECT,     // exchange/RMS reject
};

struct OrderScript {
    FillMode mode = FillMode::AUTO;
    double   frac = 1.0;    // only for PARTIAL
};

/** One order the strategy has sent and the exchange has not yet retired. */
struct MockOrder {
    COMMON::OrderId* oid   = nullptr;
    SIGNED_LONG      sym   = 0;
    SIGNED_LONG      px    = 0;     // paise; 0 for MARKET
    SIGNED_LONG      qty   = 0;
    SIGNED_LONG      cumFill = 0;
    bool             isBuy = false;
    int              type     = CONSTANTS::CMD_OrderType_LIMIT;
    int              validity = CONSTANTS::CMD_OrderValidity_IOC;
    OrderScript      script;
    bool             emitted  = false;   // a terminal event has been delivered
};

/** Append-only record of every order the strategy sent — the assertion surface. */
struct OrderRecord {
    SIGNED_LONG sym = 0, px = 0, qty = 0, filledQty = 0, fillPx = 0;
    bool        isBuy = false;
    int         type = 0, validity = 0;
    std::string outcome;   // "FILLED" | "PARTIAL" | "CANCELED" | "REJECTED" | "RESTING"
    std::string tag;       // "entry_ce" | "hedge_short_ce" | "squareoff" | ...
};

class MockExchange {
public:
    static MockExchange& instance() { static MockExchange e; return e; }

    // ── Lifecycle ─────────────────────────────────────────────────────────────
    void reset() {
        _instByName.clear(); _instById.clear();
        _quotes.clear(); _live.clear(); _log.clear(); _scripted.clear();
        _strategy = nullptr; _nextOid = 1; _nextSynthSym = 900000;
        _unknownSymbolIsError = true;
    }
    void attach(SGContext* s) { _strategy = s; }
    SGContext* strategy() const { return _strategy; }

    // ── Symbol registry ───────────────────────────────────────────────────────
    // Registers a contract under BOTH its numeric id and its exchange string
    // (the "DEFAULT ESMNSE NIFTY 20260630 2350000 C" form StrategyBase::optionStr
    // builds), so createNewInstrument resolves either way.
    COMMON::Instrument* addInstrument(SIGNED_LONG symId,
                                      const std::string& exchStr,
                                      const SymbolStaticData& sd) {
        auto inst = std::make_unique<COMMON::Instrument>(symId, sd);
        auto* raw = inst.get();
        _owned.push_back(std::move(inst));
        _instById[symId] = raw;
        if (!exchStr.empty()) _instByName[exchStr] = raw;
        return raw;
    }

    COMMON::Instrument* findByName(const std::string& s) const {
        auto it = _instByName.find(s);
        return it == _instByName.end() ? nullptr : it->second;
    }
    COMMON::Instrument* findById(SIGNED_LONG id) const {
        auto it = _instById.find(id);
        return it == _instById.end() ? nullptr : it->second;
    }
    bool hasSymbol(SIGNED_LONG id) const { return _instById.count(id) > 0; }

    // ── Quote book (paise) ────────────────────────────────────────────────────
    void setQuote(SIGNED_LONG sym, SIGNED_LONG bid, SIGNED_LONG ask,
                  SIGNED_LONG ltp, SIGNED_LONG spot = 0) {
        auto& q = _quotes[sym];
        q.bid = bid; q.ask = ask; q.ltp = ltp;
        if (spot) q.spot = spot;
        q.lastQty = 1;
    }
    MarketData* quote(SIGNED_LONG sym) {
        auto it = _quotes.find(sym);
        return it == _quotes.end() ? nullptr : &it->second;
    }
    SIGNED_LONG bid(SIGNED_LONG s) { auto* q = quote(s); return q ? q->bid : 0; }
    SIGNED_LONG ask(SIGNED_LONG s) { auto* q = quote(s); return q ? q->ask : 0; }
    SIGNED_LONG ltp(SIGNED_LONG s) { auto* q = quote(s); return q ? q->ltp : 0; }

    // ── Fill scripting ────────────────────────────────────────────────────────
    // Consumed one per order, in send order. Anything past the end runs AUTO.
    void script(OrderScript s)                 { _scripted.push_back(s); }
    void scriptPartial(double frac)            { _scripted.push_back({FillMode::PARTIAL, frac}); }
    void scriptCancel()                        { _scripted.push_back({FillMode::CANCEL, 0.0}); }
    void scriptReject()                        { _scripted.push_back({FillMode::REJECT, 0.0}); }
    void clearScript()                         { _scripted.clear(); }

    // ── Order intake (called from OrderWrapper::newOrder) ─────────────────────
    void submit(COMMON::OrderId* oid, SIGNED_LONG sym, SIGNED_LONG px,
                SIGNED_LONG qty, bool isBuy, int type, int validity) {
        MockOrder o;
        o.oid = oid; o.sym = sym; o.px = px; o.qty = qty;
        o.isBuy = isBuy; o.type = type; o.validity = validity;
        if (!_scripted.empty()) { o.script = _scripted.front(); _scripted.pop_front(); }
        _live.push_back(o);
    }

    void cancel(COMMON::OrderId* oid) {
        for (auto& o : _live)
            if (o.oid == oid && !o.emitted) o.script = {FillMode::CANCEL, 0.0};
    }

    /**
     * An aggressive counterparty crosses the spread and takes `qty` off every
     * order resting on `sym`, AT THAT ORDER'S OWN LIMIT PRICE. qty < 0 means
     * "take the whole thing".
     *
     * This is the only way a passively-resting order can fill, and it has to be
     * explicit. A resting SELL sits AT the ask, so it can never be crossed by
     * the book's own bid — and GS5's exit block reprices it back to the current
     * ask on every tick (_chaseRestingPrice), so no amount of moving the market
     * will ever make it marketable. In a real book such an order fills when a
     * buyer LIFTS THE OFFER, which is exactly what this models.
     *
     * Emits FILLED (or PARTIAL, leaving a DAY order resting for the remainder).
     */
    void hitResting(SIGNED_LONG sym, SIGNED_LONG qty = -1) {
        // Snapshot the targets first: the fill callbacks below can place new
        // orders, and we must not try to fill those in the same sweep.
        std::vector<size_t> targets;
        for (size_t i = 0; i < _live.size(); ++i)
            if (_live[i].sym == sym && !_live[i].emitted) targets.push_back(i);

        for (size_t i : targets) {
            MockOrder& o = _live[i];
            if (o.emitted) continue;
            const SIGNED_LONG remaining = o.qty - o.cumFill;
            if (remaining <= 0) continue;

            const SIGNED_LONG take = (qty < 0) ? remaining : std::min(qty, remaining);
            if (take <= 0) continue;

            const SIGNED_LONG px = o.px > 0 ? o.px
                                            : (o.isBuy ? ask(o.sym) : bid(o.sym));
            o.cumFill += take;
            if (o.cumFill >= o.qty) {
                o.emitted = true;
                _emit(o, "FILLED", px, take);
            } else {
                _emit(o, "PARTIAL", px, take);   // DAY order keeps resting
            }
        }
    }
    void replace(COMMON::OrderId* oid, SIGNED_LONG px, SIGNED_LONG qty) {
        for (auto& o : _live)
            if (o.oid == oid && !o.emitted) { o.px = px; o.qty = qty; }
    }
    // Wrapper returned to its pool — drop any stale order still keyed on its
    // OrderIds so a later reuse of the same wrapper cannot collide.
    void forget(COMMON::OrderId* oid) {
        for (auto it = _live.begin(); it != _live.end(); )
            it = (it->oid == oid) ? _live.erase(it) : it + 1;
    }

    // ── Matching ──────────────────────────────────────────────────────────────
    // Delivers callbacks for every order that reaches a terminal state. Loops,
    // because onFilled -> _afterFill -> _placeAll can send more orders. DAY
    // orders that are not marketable stay live and are retried on the next tick.
    void match(int maxRounds = 32);

    // ── Assertion surface ─────────────────────────────────────────────────────
    const std::vector<OrderRecord>& orders() const { return _log; }
    size_t liveCount() const {
        size_t n = 0;
        for (auto& o : _live) if (!o.emitted) ++n;
        return n;
    }
    void clearLog() { _log.clear(); }

    // A symbol with no quote is normally a test bug (a leg was never fed).
    // Flip this off for strategies that legitimately probe unsubscribed legs.
    bool _unknownSymbolIsError = true;
    SIGNED_LONG nextSynthSymbolId() { return _nextSynthSym++; }
    SIGNED_LONG nextOrderId()       { return _nextOid++; }

private:
    MockExchange() = default;

    void _emit(MockOrder& o, const char* kind, SIGNED_LONG fillPx, SIGNED_LONG fillQty);
    bool _matchOne(MockOrder& o);   // true if a terminal event was emitted

    SGContext*                                        _strategy = nullptr;
    std::vector<std::unique_ptr<COMMON::Instrument>>  _owned;
    std::map<std::string, COMMON::Instrument*>        _instByName;
    std::map<SIGNED_LONG, COMMON::Instrument*>        _instById;
    std::map<SIGNED_LONG, MarketData>                 _quotes;
    // DEQUE, not vector, and deliberately so: a fill callback runs INSIDE the
    // matching loop and can place new orders (GS5's leg-race fires a market
    // order from onFilled). deque::push_back leaves references to existing
    // elements valid; vector reallocation would dangle the MockOrder& the
    // matcher is holding, and the corruption would be silent.
    std::deque<MockOrder>                             _live;
    std::deque<OrderScript>                           _scripted;
    std::vector<OrderRecord>                          _log;
    SIGNED_LONG                                       _nextOid      = 1;
    SIGNED_LONG                                       _nextSynthSym = 900000;
};

// =============================================================================
//  SGContext — the base class StrategyBase derives from
// =============================================================================
class SGContext {
public:
    SGContext(StrategyParameters* p, const char* /*name*/) : _params(p) {
        MockExchange::instance().attach(this);
    }
    virtual ~SGContext() = default;

    // ── Instrument creation ───────────────────────────────────────────────────
    // By exchange string: this is the string->symbolId map the strategy relies
    // on (StrategyBase::subscribeInstrument / subscribeOptionRange). Unknown
    // strings return nullptr, which StrategyBase already handles — that is how
    // subscribeOptionRange naturally skips strikes outside the loaded chain.
    COMMON::Instrument* createNewInstrument(const std::string& sym,
                                            bool, bool, bool, bool, int) {
        return MockExchange::instance().findByName(sym);
    }
    // By symbol id (StrategyBase::_inst).
    COMMON::Instrument* createNewInstrument(UNSIGNED_LONG symId,
                                            bool, bool, bool, bool, int) {
        return MockExchange::instance().findById((SIGNED_LONG)symId);
    }

    // ── Market data ───────────────────────────────────────────────────────────
    MarketData* reqQryUpdateMarketData(UNSIGNED_LONG sym) {
        return MockExchange::instance().quote((SIGNED_LONG)sym);
    }

    DebugLog* reqQryDebugLog() { return &_dbg; }

    // ── Strategy lifecycle (no-ops offline; recorded so tests can assert) ─────
    void reqTimerEvent(SIGNED_LONG us)          { _lastTimerReqUs = us; ++timerRequests; }
    void reqStartAlgo(bool, bool)               { ++startAlgoCalls; }
    void reqSendStrategyResponse(int, int, int) { ++responsesSent; }
    void reqAddStrategyComment(int c)           { lastComment = c; }
    void reqTerminateStrategy()                 { terminated = true; }
    static void registerStrategy(boost::shared_ptr<SGContext>) {}

    // ── Callbacks: platform -> strategy ───────────────────────────────────────
    // PUBLIC on purpose — see the file header. StrategyBase overrides these
    // privately; dispatching through SGContext* is still legal and lets the
    // harness/exchange drive them with zero production edits.
    virtual void onTimerEvent() {}
    virtual void onMarketDataEvent(UNSIGNED_LONG) {}
    virtual void onFilled(OrderConfirmation&, COMMON::OrderId*) {}
    virtual void onPartialFill(OrderConfirmation&, COMMON::OrderId*) {}
    virtual void onCanceled(OrderConfirmation&, COMMON::OrderId*) {}
    virtual void onNewReject(OrderConfirmation&, COMMON::OrderId*) {}
    virtual void onRmsReject(OrderConfirmation&, COMMON::OrderId*) {}
    virtual void onCancelRejected(OrderConfirmation&, COMMON::OrderId*) {}
    virtual void onReplaceRejected(OrderConfirmation&, COMMON::OrderId*) {}
    virtual void onConfirmed(OrderConfirmation&, COMMON::OrderId*) {}
    virtual void onReplaced(OrderConfirmation&, COMMON::OrderId*) {}
    virtual void onCMDModifyStrategy(AbstractUserParams*) {}
    virtual void onCMDTerminateStartegy() {}
    virtual void onDefaultEvent() {}

    /**
     * The order's tag ("entry_ce", "hedge_short_ce", "squareoff", ...).
     *
     * StrategyBase declares a method with this exact signature, which therefore
     * IMPLICITLY OVERRIDES this virtual (C++ needs no `override` keyword for
     * that) — so MockExchange, holding only an SGContext*, still reaches the
     * real tag, which otherwise lives solely in StrategyBase's private Rec.
     *
     * The real muTrade SGContext has no such virtual, so on the trading box
     * StrategyBase::tagOfOrder is just an inert unused accessor.
     */
    virtual std::string tagOfOrder(COMMON::OrderId*) { return {}; }

    // ── Test observability ────────────────────────────────────────────────────
    int  timerRequests  = 0;
    int  startAlgoCalls = 0;
    int  responsesSent  = 0;
    int  lastComment    = -1;
    bool terminated     = false;
    SIGNED_LONG lastTimerReqUs() const { return _lastTimerReqUs; }
    DebugLog& debugLog() { return _dbg; }

protected:
    StrategyParameters* _params = nullptr;

private:
    DebugLog    _dbg;
    SIGNED_LONG _lastTimerReqUs = 0;
};

// =============================================================================
//  MockExchange matching engine (needs the full SGContext definition)
// =============================================================================
inline void MockExchange::_emit(MockOrder& o, const char* kind,
                                SIGNED_LONG fillPx, SIGNED_LONG fillQty) {
    OrderRecord rec;
    rec.sym = o.sym; rec.px = o.px; rec.qty = o.qty;
    rec.isBuy = o.isBuy; rec.type = o.type; rec.validity = o.validity;
    rec.filledQty = fillQty; rec.fillPx = fillPx; rec.outcome = kind;
    // Ask the strategy what this order was FOR. Must happen BEFORE the callback
    // below: StrategyBase::onFilled/_release() erases the order record, after
    // which the tag is gone.
    if (_strategy) rec.tag = _strategy->tagOfOrder(o.oid);
    _log.push_back(rec);

    if (!_strategy) return;

    OrderConfirmation c;
    c.setLastFillPrice(fillPx);
    c.setLastFillQuantity(fillQty);
    c.setOrderPrice(o.px);
    c.setOrderQuantity(o.qty);

    std::string k = kind;
    if      (k == "FILLED")   _strategy->onFilled(c, o.oid);
    else if (k == "PARTIAL")  _strategy->onPartialFill(c, o.oid);
    else if (k == "CANCELED") _strategy->onCanceled(c, o.oid);
    else if (k == "REJECTED") _strategy->onNewReject(c, o.oid);
}

inline bool MockExchange::_matchOne(MockOrder& o) {
    if (o.emitted) return false;

    const SIGNED_LONG b = bid(o.sym);
    const SIGNED_LONG a = ask(o.sym);
    const SIGNED_LONG l = ltp(o.sym);

    // Price this order would actually trade at right now.
    SIGNED_LONG touch = o.isBuy ? a : b;
    if (touch <= 0) touch = l;

    switch (o.script.mode) {
    case FillMode::REJECT:
        o.emitted = true;
        _emit(o, "REJECTED", 0, 0);
        return true;

    case FillMode::CANCEL:
        o.emitted = true;
        _emit(o, "CANCELED", 0, 0);
        return true;

    case FillMode::FULL: {
        SIGNED_LONG px = o.px > 0 ? o.px : touch;
        o.cumFill = o.qty;
        o.emitted = true;
        _emit(o, "FILLED", px, o.qty);
        return true;
    }

    case FillMode::PARTIAL: {
        SIGNED_LONG px  = o.px > 0 ? o.px : touch;
        SIGNED_LONG qty = (SIGNED_LONG)(o.qty * o.script.frac);
        if (qty <= 0)      qty = 1;
        if (qty >= o.qty)  qty = o.qty - 1;
        if (qty <= 0) {    // qty of 1 cannot be split — treat as a full fill
            o.cumFill = o.qty; o.emitted = true;
            _emit(o, "FILLED", px, o.qty);
            return true;
        }
        o.cumFill += qty;
        _emit(o, "PARTIAL", px, qty);
        // IOC kills the remainder; DAY keeps resting for it.
        if (o.validity == CONSTANTS::CMD_OrderValidity_IOC) {
            o.emitted = true;
            _emit(o, "CANCELED", 0, 0);
        } else {
            o.script = {FillMode::AUTO, 1.0};   // rest of the order matches normally
        }
        return true;
    }

    case FillMode::AUTO:
    default:
        break;
    }

    // ── AUTO: real marketability rules ────────────────────────────────────────
    const SIGNED_LONG remaining = o.qty - o.cumFill;
    if (remaining <= 0) { o.emitted = true; return false; }

    // MARKET sweeps the book right now, at whatever the touch is.
    if (o.type == CONSTANTS::CMD_OrderType_MARKET) {
        SIGNED_LONG px = touch;
        o.cumFill = o.qty;
        o.emitted = true;
        _emit(o, "FILLED", px, remaining);
        return true;
    }

    // LIMIT: marketable only if it crosses the opposite touch.
    //   buy  fills when ask <= limit   sell fills when bid >= limit
    const bool marketable = o.isBuy ? (a > 0 && o.px >= a)
                                    : (b > 0 && o.px <= b);
    if (marketable) {
        o.cumFill = o.qty;
        o.emitted = true;
        _emit(o, "FILLED", o.px, remaining);
        return true;
    }

    // Not marketable. IOC dies now; DAY rests and is re-checked on later ticks.
    if (o.validity == CONSTANTS::CMD_OrderValidity_IOC) {
        o.emitted = true;
        _emit(o, "CANCELED", 0, 0);
        return true;
    }
    return false;   // still resting
}

inline void MockExchange::match(int maxRounds) {
    for (int round = 0; round < maxRounds; ++round) {
        bool progressed = false;
        // Index-based: a callback can append to _live while we iterate.
        for (size_t i = 0; i < _live.size(); ++i)
            if (_matchOne(_live[i])) progressed = true;

        // Retire everything terminal so the next round only sees resting orders.
        for (auto it = _live.begin(); it != _live.end(); )
            it = it->emitted ? _live.erase(it) : it + 1;

        if (!progressed) return;
    }
    fprintf(stderr, "[MockExchange] WARNING: match() hit maxRounds=%d — "
                    "possible order/fill feedback loop in the strategy\n", maxRounds);
}

// Anything still resting when the book is snapshotted gets logged as RESTING by
// the harness; see TestHarness::restingOrders().

} // namespace API2
