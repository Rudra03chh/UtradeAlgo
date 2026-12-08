#pragma once

/**
 * includes/StrategyBase.h
 *
 * Architecture:
 *  1. Blocks emit (Signal, SignalMeta) pairs
 *  2. STATIC signals: decision.onSignal() freezes order structure immediately
 *  3. DYNAMIC signals: decision.onExecute() called at execution time from PM
 *  4. Signals pushed into per-strategy StrategySignalQueue
 *  5. One signal active per strategy at a time (serial execution)
 *  6. batchLots caps how many lots placed per execution step
 *  7. Fill → queue.onFill() → if all filled → advance immediately
 *  8. InternalNetter nets cross-strategy same-symbol orders before market
 *  9. hasPending is per (strategyId, sym) — no cross-strategy blocking
 */

#include "sgContext.h"
#include "apiConstants.h"
#include "api2UserCommands.h"
#include "apiDataTypes.h"
#include "CircularOrderPool.h"

#include "GreeksComp.h"
#include "PortfolioGreeks.h"

#include "Signals.h"
#include "OrderReq.h"
#include "Logger.h"
#include "Candle.h"
#include "OrderSnapshot.h"
#include "Indicators.h"
#include "PositionManager.h"
#include "OrderEngine.h"
#include "IBlock.h"
#include "SignalQueue.h"
#include "InternalNetter.h"
#include "TradingCalender.h"
#include "ExpiryUtil.h"


#include <string>
#include <set>
#include <map>
#include <unordered_map>
#include <vector>
#include <list>
#include <functional>
#include <algorithm>
#include <chrono>
#include <ctime>
#include <cmath>
#include <cstdio>
#include <thread>
#include <deque>
#include <boost/shared_ptr.hpp>

class StrategyContext;

// =============================================================================
class StrategyBase : public API2::SGContext {
public:
    virtual ~StrategyBase() noexcept = default;

    // ── Constructor ───────────────────────────────────────────────────────────
    StrategyBase(API2::StrategyParameters* p,
                 const char* name = "Strategy")
        : API2::SGContext(p, name), _sp(p)
    {
        reqSendStrategyResponse(
            API2::CONSTANTS::RSP_ResponseType_STRATEGY_RUNNING,
            API2::CONSTANTS::RSP_RiskStatus_SUCCESS,
            API2::CONSTANTS::RSP_StrategyComment_USER_INPUT);
        _up = static_cast<API2::UserParams*>(p->getInfo());
    }

    static void drive(StrategyBase* sb, void* params) {
        boost::shared_ptr<API2::SGContext> obj(sb);
        obj->reqStartAlgo(true, false);
        API2::SGContext::registerStrategy(obj);
        obj->reqTimerEvent(20000);
    }

    // =========================================================================
    //  Block registration
    // =========================================================================
    void addSignal(ISignalBlock* b) {
        b->readParams(*this); _signals.push_back(b);
        _ensureQueue(b->strategyId());
    }
    void addHedge(IHedgeBlock* b) {
        b->readParams(*this); _hedges.push_back(b);
        _ensureQueue(b->strategyId());
    }
    void addDecision(IDecisionBlock* b) {
        b->readParams(*this); _decisions.push_back(b);
        _decMap[b->strategyId()] = b;
        _ensureQueue(b->strategyId());
    }
    void addExit(IExitBlock* b) {
        b->readParams(*this); _exits.push_back(b);
        _ensureQueue(b->strategyId());
    }
    void setLotSize(int sid, int ls) {
        _ls[sid] = ls;
        _ensureQueue(sid, ls);
    }
    void trackPeriod(int m) { _log.trackPeriod(m); _candles.trackPeriod(m); }
    void setLogFile(const std::string& p) { _log.setLogFile(p); }

    // ── RMS-reject back-off (OPT-IN, per strategy) ────────────────────────────
    // After an RMS rejection on `sid`, stop advancing that strategy's signal
    // queue for `ms` milliseconds, then resume automatically.
    //
    // OFF BY DEFAULT: no entry in _rmsPauseMs means no pause, i.e. exactly
    // today's behaviour. This matters because ONE StrategyBase instance runs
    // ALL strategies (see externalInterface.cpp — every addSignal/addExit call
    // registers onto the same object), so a plain member flag here would be a
    // global pause. Registering this for one sid changes nothing for any other
    // strategy sharing the instance.
    //
    // EXIT-priority signals are NEVER paused — see _rmsPaused(). Pausing a
    // squareoff would leave live exposure open for the whole back-off window,
    // which is the opposite of what a rejection should cause.
    void setRmsRejectPauseMs(int sid, int64_t ms) {
        if (ms > 0) _rmsPauseMs[sid] = ms;
        else        _rmsPauseMs.erase(sid);
    }

    // ── Pending handle registration (called by OrderEngine) ───────────────────
    // isResting: pass req.restingDay from the OrderReq that produced this
    // handle — a resting DAY order can legitimately stay pending for minutes
    // (waiting for the market to cross); only NON-resting (IOC/market)
    // handles are eligible for the stale-confirmation watchdog below.
    // isResting has NO default deliberately: a missed call site silently
    // defaulting to "not resting" would make a genuinely-resting order
    // eligible for the stale-confirmation watchdog below, risking a
    // force-cancel of a live resting order that's still correctly waiting
    // for the market to cross. Every caller must state it explicitly.
    void registerPendingHandle(int sid, OrderHandle h, bool isResting) {
        auto it = _queues.find(sid);
        if (it != _queues.end()) it->second.registerPending(h, nowMs(), isResting);
    }

    // Non-resting (IOC/market) orders resolve (fill or cancel) near-instantly
    // by definition — one still "pending" after kIocStaleMs is almost
    // certainly a lost/dropped confirmation, not a legitimately in-flight
    // order. advance()'s ordersPending() gate freezes the WHOLE strategy's
    // dynamic-signal execution while any handle is pending (batches must not
    // overlap), so a single lost confirmation otherwise stalls forever with
    // no self-healing path. Observed: a 3-leg IOC entry burst that stalled
    // 3+ minutes until a manual squareoff — this sweep runs every timer tick
    // (see onTimerEvent) so it self-heals within kIocStaleMs instead.
    static constexpr int64_t kIocStaleMs = 5000;   // generous vs IOC's sub-second norm
    void _purgeStaleHandles() {
        for (auto& [sid, queue] : _queues) {
            for (OrderHandle h : queue.staleHandles(nowMs(), kIocStaleMs)) {
                log("[SB] WARNING: sid=" + str(sid) + " handle=" + str(h)
                    + " pending >" + str((int)kIocStaleMs) + "ms with no fill/cancel "
                      "confirmation — treating as lost, force-clearing so the "
                      "strategy can resume (was otherwise stuck forever)");
                _pm.onCancel(h);
                _oe.onCancel(h);
                queue.onCancel(h);
                Rec* r = _recByHandle(h);
                if (r) {
                    // Mirror _release(oid) without a direct oid->Rec lookup:
                    // find the owning OrderId* the same way _recByHandle does.
                    for (auto it = _recs.begin(); it != _recs.end(); ++it) {
                        if (it->second.handle == h) { _release(it->first); break; }
                    }
                }
            }
        }
    }

    // Stamp the real strategyId/tag onto an order record after placement.
    // _placeOne() (burst / burst3 / single-order paths) creates Recs with a
    // hardcoded strategyId (=4) and empty tag because it is not told which
    // strategy the order belongs to. Only sendCombo() set them correctly, so
    // any burst-placed order for a strategy whose id != 4 was misattributed:
    // its fill notified the wrong (or no) queue, the queue's pending handle
    // never cleared, advance() stayed NONE, and the entry never continued past
    // the first slice. OrderEngine::place knows the truth from the OrderReq and
    // corrects it here. Also restores the tag so squareoff/PnL logic works.
    void setRecMeta(OrderHandle h, int sid, const std::string& tag) {
        Rec* r = _recByHandle(h);
        if (r) { r->strategyId = sid; r->tag = tag; }
    }

    // Read-only: the tag ("entry_ce", "hedge_short_ce", "squareoff", ...) of the
    // order record behind an exchange OrderId; "" if unknown. The tag lives only
    // in the private Rec, and nothing else exposes it — the offline test harness
    // needs it to label fills in its trade blotter. Pure accessor: no state is
    // touched, so it cannot affect live behaviour. On the real SDK this is simply
    // an unused public method.
    std::string tagOfOrder(API2::COMMON::OrderId* o) {
        Rec* r = _recByOid(o);
        return r ? r->tag : std::string();
    }

    // =========================================================================
    //  Params
    // =========================================================================
    template<typename V>
    void readParam(const char* key, V& out) {
        if (_up) _up->getValue(key, out);
    }
    void readParam(const char*, API2::AccountDetail&) {}

    void setModifyParams(API2::AbstractUserParams* np) {
        _up = static_cast<API2::UserParams*>(np);
    }
    void failInit(const char* r="") {
        _initFailed=true;
        fprintf(stderr,"[SB] failInit: %s\n",r); fflush(stderr);
    }

    // =========================================================================
    //  Market data
    // =========================================================================
    SIGNED_LONG getLTP(SIGNED_LONG sym) {
        auto* md=reqQryUpdateMarketData((UNSIGNED_LONG)sym);
        return md?md->getLastTradePrice():0;
    }
    SIGNED_LONG getBid(SIGNED_LONG sym) {
        auto* md=reqQryUpdateMarketData((UNSIGNED_LONG)sym);
        return md?md->getBidPrice(0):0;
    }
    SIGNED_LONG getAsk(SIGNED_LONG sym) {
        auto* md=reqQryUpdateMarketData((UNSIGNED_LONG)sym);
        return md?md->getAskPrice(0):0;
    }
    double ltp(SIGNED_LONG s) { return getLTP(s)/100.0; }
    double bid(SIGNED_LONG s) { return getBid(s)/100.0; }
    double ask(SIGNED_LONG s) { return getAsk(s)/100.0; }
    double mid(SIGNED_LONG s) { return (bid(s)+ask(s))/2.0; }

    // Order price resolution: an explicit limitPx wins; otherwise touch
    // (ask for a buy, bid for a sell); if the touch is unavailable (0 —
    // no live quote yet, illiquid leg, feed hasn't ticked this symbol
    // recently) fall back to LTP rather than silently sending price=0,
    // which the exchange/RMS rejects outright ("price=0" rejection) instead
    // of treating it as "market". Used by every OrderEngine::place send path
    // (single/burst/burst3/combo/combo3) — including marketOrder=true
    // requests, which have no separate price computation of their own here.
    SIGNED_LONG resolvePx(SIGNED_LONG sym, bool isBuy, SIGNED_LONG limitPx) {
        if (limitPx > 0) return limitPx;
        SIGNED_LONG touch = isBuy ? getAsk(sym) : getBid(sym);
        if (touch > 0) return touch;
        SIGNED_LONG last = getLTP(sym);
        if (last <= 0)
            log("[SB] WARNING: resolvePx sym=" + std::to_string((long long)sym)
                + " isBuy=" + std::to_string((int)isBuy)
                + " — no bid/ask/ltp available, order will be sent at price=0");
        return last;
    }

    // =========================================================================
    //  Spot / Greeks
    // =========================================================================
    double spotFromFutures(SIGNED_LONG f) { return ltp(f); }
    double spotFromParity(SIGNED_LONG ce,SIGNED_LONG pe,
                          double K,double r,double T) {
        double C=mid(ce),P=mid(pe);
        // DEBUG_VARSHOW(reqQryDebugLog(),"Call Price",C);
        // DEBUG_VARSHOW(reqQryDebugLog(),"Call Price",P);
        // DEBUG_VARSHOW(reqQryDebugLog(),"Strike",K);

        return (C>0&&P>0&&K>0)?(C-P)+K*std::exp(-r*T):0.0;
    }
    double impliedVol(double px,double S,double K,double T,
                      double r,bool call,double s0=0.20)
        { return ::impliedVol(px,S,K,T,r,call,s0); }
    BSMGreeks computeGreeks(double S,double K,double T,
                             double r,double iv,bool call)
        { return bsmGreeks(S,K,T,r,iv,call); }
    PortfolioGreeks netGreeks(const std::vector<OptionLeg>& l)
        { return computeNetGreeks(l); }

    // =========================================================================
    //  Symbol helpers
    // =========================================================================
    double strikeOf(SIGNED_LONG sym) {
        auto* i=_inst(sym,false); if(!i) return 0.0;
        API2::SymbolStaticData* sd=i->getStaticData(); return sd?sd->strikePrice/100.0:0.0;
    }
    // Exchange-defined lot size (marketLot) straight from the symbol's own
    // static data — for strategies (e.g. stock options) where lot size
    // varies per underlying and can't be a single frontend param the way
    // index strategies use one fixed lotSize.
    SIGNED_LONG lotSizeOf(SIGNED_LONG sym) {
        auto* i=_inst(sym,false); if(!i) return 0;
        API2::SymbolStaticData* sd=i->getStaticData(); return sd?(SIGNED_LONG)sd->marketLot:0;
    }
    std::string expOf(SIGNED_LONG sym) {
        auto* i=_inst(sym,false); if(!i) return "";
        API2::SymbolStaticData* sd=i->getStaticData(); if(!sd) return "";
        std::string yearMon=std::to_string(sd->maturityYearmon);
        std::string day=std::to_string(sd->maturityDay);
        if(day.size()==1) day="0"+day;
        // return std::to_string(sd->maturityYearmon)+std::to_string(sd->maturityDay);
        return yearMon+day;
    }
    // Instrument/underlying name (e.g. "NIFTY") from static data.
    std::string instrumentNameOf(SIGNED_LONG sym) {
        auto* i=_inst(sym,false); if(!i) return "";
        API2::SymbolStaticData* sd=i->getStaticData(); if(!sd) return "";
        // scripName is usually the underlying (NIFTY); fall back to instrumentName.
        std::string full=!sd->scripName.empty() ? sd->scripName : sd->instrumentName;
        size_t sp = full.find(' ');
        return (sp == std::string::npos) ? full : full.substr(0, sp);
    }
    // Full exchange symbol descriptor (typically encodes underlying+expiry+
    // strike+right, e.g. "NIFTY...CE"). Used to derive the option right.
    std::string symbolNameOf(SIGNED_LONG sym) {
        auto* i=_inst(sym,false); if(!i) return "";
        API2::SymbolStaticData* sd=i->getStaticData(); return sd?sd->symbol:"";
    }
    // Option right "CE"/"PE" (or "" if not an option) — parsed from the symbol
    // descriptor, which reliably ends in CE/PE for option contracts.
    std::string optionRightOf(SIGNED_LONG sym) {
        std::string s=symbolNameOf(sym);
        if(s.size()>=2) {
            std::string tail=s.substr(s.size()-2);
            if(tail=="CE"||tail=="ce") return "CE";
            if(tail=="PE"||tail=="pe") return "PE";
        }
        if(s.find("CE")!=std::string::npos) return "CE";
        if(s.find("PE")!=std::string::npos) return "PE";
        return "";
    }
    // Time to expiry in years. Same trading-seconds/8212500 shape as the
    // original (session-anchored, so intraday precision at open/close is
    // preserved), plus one extra step: before the per-day 63900s
    // (non-session-hours) strip, x*86400 is removed up front, where x is
    // the count of weekends+holidays (calendar.csv, see TradingCalender.h)
    // between now and expiry — so a weekend/holiday now contributes 0
    // instead of a full day's worth of "remaining" time.
    double dteYearsOf(SIGNED_LONG sym) {
        auto* i=_inst(sym,false); if(!i) return 0.0;
        API2::SymbolStaticData* sd=i->getStaticData(); if(!sd) return 0.0;
        struct tm t={};
        t.tm_year=sd->maturityYearmon/100-1900;
        t.tm_mon =sd->maturityYearmon%100-1;
        t.tm_mday=sd->maturityDay; t.tm_hour=15; t.tm_min=30;
        time_t expiryTs=mktime(&t);
        time_t nowTs=(time_t)::time(nullptr);

        double s=(double)expiryTs-(double)nowTs;
        if (s<=0) return 0.0;

        static TradingCalendar s_cal;
        static bool s_calLoadAttempted=false;
        if(!s_calLoadAttempted){
            s_calLoadAttempted=true;
            s_cal.load("./configs_bg/Udit_logs/calender.csv");
        }

        // If TODAY is expiry day AND today is itself a holiday/weekend, there
        // is no time left to trade at all — return 0 immediately. This is the
        // ONE case nonTradingDaysBetween can't see for us: it only walks days
        // STRICTLY AFTER `now`'s day (by design — see TradingCalender.h), so
        // when now's day == expiry's day it short-circuits to 0 before ever
        // examining whether that shared day is itself a holiday.
        struct tm nowTm=*localtime(&nowTs);
        struct tm expTm=*localtime(&expiryTs);
        bool sameDay = (nowTm.tm_year==expTm.tm_year && nowTm.tm_yday==expTm.tm_yday);
        if (sameDay && !s_cal.isTradingDay(nowTm.tm_year+1900, nowTm.tm_mon+1, nowTm.tm_mday))
            return 0.0;

        // weekends+holidays strictly after today through expiry INCLUSIVE —
        // so a holiday/weekend landing exactly on expiry day already
        // contributes to x and gets zeroed out below; a normal trading-day
        // expiry contributes nothing here and keeps its own seconds via `s`.
        long x=s_cal.nonTradingDaysBetween(nowTs,expiryTs);
        s -= (double)x*86400.0;

        s -= std::floor((double)(s/86400.0))*63900;
        return s>0?(s/8212500.0):0.0;
    }

    std::string optionStr(const std::string& ul,const std::string& exp,
                          double K,bool isCall) {
        char buf[80];
        snprintf(buf,sizeof(buf),"DEFAULT NSEFO %s %s %lld %s",
                 ul.c_str(),exp.c_str(),(long long)(K*100),isCall?"C":"P");
        return buf;
    }
    std::string futuresStr(const std::string& ul,const std::string& exp)
        { return "DEFAULT NSEFO "+ul+" "+exp; }

    SIGNED_LONG subscribeInstrument(const std::string& s) {
        try {
            auto* i=createNewInstrument(s,true,true,false,false,5);
            return i?i->getSymbolId():0;
        } catch(...){ return 0; }
    }
    SIGNED_LONG subscribeInstrument(SIGNED_LONG sym) {
        auto* i=_inst(sym,true); return i?i->getSymbolId():0;
    }

    using StrikeCB=std::function<void(double,SIGNED_LONG,SIGNED_LONG)>;
    void subscribeOptionRange(const std::string& ul,SIGNED_LONG anchor,
                              double atm,int range,int step,StrikeCB cb) {
        std::string exp=expOf(anchor); int n=0;
        for(int i=-range;i<=range;++i) {
            double K=atm+i*step;
            try {
                log("{SB} optSTR: "+ optionStr(ul,exp,K,true)+" / "+optionStr(ul,exp,K,false));
                auto* ce=createNewInstrument(optionStr(ul,exp,K,true),true,true,false,false,5);
                auto* pe=createNewInstrument(optionStr(ul,exp,K,false),true,true,false,false,5);
                if(ce&&pe){cb(K,ce->getSymbolId(),pe->getSymbolId());++n;}
            } catch(...){}
        }
        fprintf(stderr,"[SB] subscribeOptionRange: %d strikes\n",n);
    }

    void buildOrderPool(int sid,SIGNED_LONG sym,bool isBuy,int depth=50) {
        int key=OrderEngine::poolKey(sid,sym,isBuy);
        if(_pools.count(key)) return;
        auto* i=_inst(sym,false);
        if(!i){fprintf(stderr,"[SB] buildPool: no inst %lld\n",(long long)sym);return;}
        API2::DATA_TYPES::OrderMode mode=isBuy?
            API2::CONSTANTS::CMD_OrderMode_BUY:
            API2::CONSTANTS::CMD_OrderMode_SELL;
        Pool& pl=_pools[key];
        pl.isBuy=isBuy; pl.sym=sym; pl.sid=sid;
        pl.circ=CircularOrderPool(depth);
        // LIMIT + IOC: fills immediately at the marketable price the dispatch
        // resolves (getAsk for a buy / getBid for a sell when limitPx=0), and
        // cancels any unfilled remainder instead of resting in the book. A
        // partial-fill+cancel is normal IOC behaviour — onCanceled() already
        // treats it that way and retries the remaining qty via _afterFill()
        // once every pending handle in the batch has cleared, so trackTarget
        // entries/hedges/squareoffs still reach full size across batches.
        // Multileg combo pools (buildBurstPool/buildBurstPool3) are already
        // IOC by construction (no validity flag on that wrapper variant).
        for(int j=0;j<depth;++j)
            pl.circ.addWrapper(API2::COMMON::OrderWrapper(i,mode,this,_acc,
                API2::CONSTANTS::CMD_OrderType_LIMIT,
                API2::CONSTANTS::CMD_OrderValidity_IOC));
    }

    // ── Resting DAY pool: same single-leg Pool machinery as buildOrderPool,
    // but LIMIT+DAY validity — the order rests in the book at whatever
    // limitPx the caller requests instead of being cancelled if not
    // immediately marketable. Distinct key namespace (bit28 tag) so it
    // never collides with buildOrderPool's plain poolKey (empirically
    // always < 2^27), burstPoolKey3 (bit29) or burstPoolKey (bit30).
    // Used by OrderReq::restingDay via OrderEngine::place.
    static int dayPoolKey(int sid,SIGNED_LONG sym,bool isBuy) {
        int64_t k=((int64_t)sid*100003LL+(sym%100003LL))*2LL+(isBuy?0:1);
        return (int)((k&0x0FFFFFFF)|0x10000000);
    }
    void buildOrderPoolDay(int sid,SIGNED_LONG sym,bool isBuy,int depth=50) {
        int key=dayPoolKey(sid,sym,isBuy);
        if(_pools.count(key)) return;
        auto* i=_inst(sym,false);
        if(!i){fprintf(stderr,"[SB] buildPoolDay: no inst %lld\n",(long long)sym);return;}
        API2::DATA_TYPES::OrderMode mode=isBuy?
            API2::CONSTANTS::CMD_OrderMode_BUY:
            API2::CONSTANTS::CMD_OrderMode_SELL;
        Pool& pl=_pools[key];
        pl.isBuy=isBuy; pl.sym=sym; pl.sid=sid;
        pl.circ=CircularOrderPool(depth);
        for(int j=0;j<depth;++j)
            pl.circ.addWrapper(API2::COMMON::OrderWrapper(i,mode,this,_acc,
                API2::CONSTANTS::CMD_OrderType_LIMIT,
                API2::CONSTANTS::CMD_OrderValidity_DAY));
    }

    // ── True MARKET+IOC pool: no limit price at all — sweeps as much of the
    // book as needed to fill the requested qty right now (vs the plain IOC
    // pool above, which is a marketable LIMIT pinned to the current touch
    // price and only fills what's resting at exactly that price level).
    // Used by sendAggressive's leg-sync catch-up (see GS5 exit's onFill),
    // where "instantly fill the full gap" matters more than capping the
    // worst-case execution price. Distinct key namespace (bit26 tag) —
    // clear of poolKey (empirically <2^27), dayPoolKey (bit28),
    // burstPoolKey3 (bit29) and burstPoolKey (bit30).
    static int marketPoolKey(int sid,SIGNED_LONG sym,bool isBuy) {
        int64_t k=((int64_t)sid*100003LL+(sym%100003LL))*2LL+(isBuy?0:1);
        return (int)((k&0x03FFFFFF)|0x04000000);
    }
    void buildOrderPoolMarket(int sid,SIGNED_LONG sym,bool isBuy,int depth=50) {
        int key=marketPoolKey(sid,sym,isBuy);
        if(_pools.count(key)) return;
        auto* i=_inst(sym,false);
        if(!i){fprintf(stderr,"[SB] buildPoolMarket: no inst %lld\n",(long long)sym);return;}
        API2::DATA_TYPES::OrderMode mode=isBuy?
            API2::CONSTANTS::CMD_OrderMode_BUY:
            API2::CONSTANTS::CMD_OrderMode_SELL;
        Pool& pl=_pools[key];
        pl.isBuy=isBuy; pl.sym=sym; pl.sid=sid;
        pl.circ=CircularOrderPool(depth);
        for(int j=0;j<depth;++j)
            pl.circ.addWrapper(API2::COMMON::OrderWrapper(i,mode,this,_acc,
                API2::CONSTANTS::CMD_OrderType_MARKET,
                API2::CONSTANTS::CMD_OrderValidity_IOC));
    }

    // ── Two-leg combo pool: both CE+PE sent in ONE OrderWrapperAPI::newOrder ──
    static int burstPoolKey(int sid,SIGNED_LONG s1,bool b1,SIGNED_LONG s2,bool b2) {
        int64_t k=((int64_t)sid*100003LL+(s1%100003LL)+(s2%100003LL)*7LL)*4LL
                  +(b1?1:0)+(b2?2:0);
        return (int)((k&0x3FFFFFFF)|0x40000000);  // bit30 set → never collides with poolKey
    }
    //
    void buildBurstPool(int sid,SIGNED_LONG sym1,bool buy1,SIGNED_LONG sym2,bool buy2,int depth=50) {
        int key=burstPoolKey(sid,sym1,buy1,sym2,buy2);
        if(_twoPools.count(key)) return;
        auto* i1=_inst(sym1,false); auto* i2=_inst(sym2,false);
        if(!i1||!i2){
            fprintf(stderr,"[SB] buildBurstPool: inst not found %lld %lld\n",(long long)sym1,(long long)sym2);
            return;
        }
        auto m1=buy1?API2::CONSTANTS::CMD_OrderMode_BUY:API2::CONSTANTS::CMD_OrderMode_SELL;
        auto m2=buy2?API2::CONSTANTS::CMD_OrderMode_BUY:API2::CONSTANTS::CMD_OrderMode_SELL;
        TwoLegPool& pl=_twoPools[key];
        pl.sym1=sym1; pl.sym2=sym2; pl.buy1=buy1; pl.buy2=buy2;
        pl.circ=CircularOrderPool(depth);
        for(int j=0;j<depth;++j)
            pl.circ.addWrapper(API2::COMMON::OrderWrapperAPI(this,i1,m1,_acc,i2,m2,_acc));
    }
    bool hasBurstPool(int k) const {
        auto it=_twoPools.find(k);
        return it!=_twoPools.end()&&it->second.circ.getAvailableCount()>0;
    }
    //2 orders , type and validity according to the pool k
    BurstResult sendCombo(int k,int sid,
                          SIGNED_LONG s1,SIGNED_LONG p1,SIGNED_LONG q1,const std::string& t1,
                          SIGNED_LONG s2,SIGNED_LONG p2,SIGNED_LONG q2,const std::string& t2) {
        auto it=_twoPools.find(k);
        if(it==_twoPools.end()||it->second.circ.getAvailableCount()==0) return {};
        auto* w=it->second.circ.acquire(); if(!w) return {};
        OrderHandle h1=_nextH++, h2=_nextH++;
        _recs[w->getLeg1OrderId()]={w,k,sid,h1,s1,0,t1};
        _recs[w->getLeg2OrderId()]={w,k,sid,h2,s2,0,t2};
        _wrapperLegsRemaining[w]=2;
        log("[ORDER-COMBO] s1="+std::to_string(s1)+" px1="+std::to_string(p1/100.0)
            +" qty="+std::to_string(q1)+" s2="+std::to_string(s2)
            +" px2="+std::to_string(p2/100.0)+" qty2="+std::to_string(q2));
        if(!_dryRun){
            API2::DATA_TYPES::RiskStatus rs=0;
            w->newOrder(rs,p1,q1,p2,q2);
        }
        return {true,h1,h2};
    }

    // ── Three-leg combo pool: all 3 legs in ONE OrderWrapperAPI::newOrder ──────
    // Same idea as the two-leg combo above, one leg wider — muTrade's multileg
    // OrderWrapperAPI supports up to 3 legs per wrapper. Key namespace is kept
    // distinct from single pools (< 0x20000000) and two-leg combos (bit30 set,
    // >= 0x40000000) by tagging bit29 only → [0x20000000, 0x3FFFFFFF].
    static int burstPoolKey3(int sid,SIGNED_LONG s1,bool b1,SIGNED_LONG s2,bool b2,
                             SIGNED_LONG s3,bool b3) {
        int64_t k=((int64_t)sid*100003LL+(s1%100003LL)+(s2%100003LL)*7LL
                   +(s3%100003LL)*13LL)*8LL+(b1?1:0)+(b2?2:0)+(b3?4:0);
        return (int)((k&0x1FFFFFFF)|0x20000000);
    }
    // 
    void buildBurstPool3(int sid,SIGNED_LONG sym1,bool buy1,SIGNED_LONG sym2,bool buy2,
                         SIGNED_LONG sym3,bool buy3,int depth=50) {
        int key=burstPoolKey3(sid,sym1,buy1,sym2,buy2,sym3,buy3);
        if(_threePools.count(key)) return;
        auto* i1=_inst(sym1,false); auto* i2=_inst(sym2,false); auto* i3=_inst(sym3,false);
        if(!i1||!i2||!i3){
            fprintf(stderr,"[SB] buildBurstPool3: inst not found %lld %lld %lld\n",
                    (long long)sym1,(long long)sym2,(long long)sym3);
            return;
        }
        auto m1=buy1?API2::CONSTANTS::CMD_OrderMode_BUY:API2::CONSTANTS::CMD_OrderMode_SELL;
        auto m2=buy2?API2::CONSTANTS::CMD_OrderMode_BUY:API2::CONSTANTS::CMD_OrderMode_SELL;
        auto m3=buy3?API2::CONSTANTS::CMD_OrderMode_BUY:API2::CONSTANTS::CMD_OrderMode_SELL;
        ThreeLegPool& pl=_threePools[key];
        pl.sym1=sym1; pl.sym2=sym2; pl.sym3=sym3;
        pl.buy1=buy1; pl.buy2=buy2; pl.buy3=buy3;
        pl.circ=CircularOrderPool(depth);
        for(int j=0;j<depth;++j)
            pl.circ.addWrapper(API2::COMMON::OrderWrapperAPI(this,i1,m1,_acc,i2,m2,_acc,i3,m3,_acc));
    }
    bool hasBurstPool3(int k) const {
        auto it=_threePools.find(k);
        return it!=_threePools.end()&&it->second.circ.getAvailableCount()>0;
    }
    //3 orders , type and validity according to the pool k
    BurstResult sendCombo3(int k,int sid,
                           SIGNED_LONG s1,SIGNED_LONG p1,SIGNED_LONG q1,const std::string& t1,
                           SIGNED_LONG s2,SIGNED_LONG p2,SIGNED_LONG q2,const std::string& t2,
                           SIGNED_LONG s3,SIGNED_LONG p3,SIGNED_LONG q3,const std::string& t3) {
        auto it=_threePools.find(k);
        if(it==_threePools.end()||it->second.circ.getAvailableCount()==0) return {};
        auto* w=it->second.circ.acquire(); if(!w) return {};
        OrderHandle h1=_nextH++, h2=_nextH++, h3=_nextH++;
        _recs[w->getLeg1OrderId()]={w,k,sid,h1,s1,0,t1};
        _recs[w->getLeg2OrderId()]={w,k,sid,h2,s2,0,t2};
        _recs[w->getLeg3OrderId()]={w,k,sid,h3,s3,0,t3};
        _wrapperLegsRemaining[w]=3;
        log("[ORDER-COMBO3] s1="+std::to_string(s1)+" px1="+std::to_string(p1/100.0)
            +" qty1="+std::to_string(q1)+" s2="+std::to_string(s2)
            +" px2="+std::to_string(p2/100.0)+" qty2="+std::to_string(q2)
            +" s3="+std::to_string(s3)+" px3="+std::to_string(p3/100.0)
            +" qty3="+std::to_string(q3));
        if(!_dryRun){
            API2::DATA_TYPES::RiskStatus rs=0;
            w->newOrder(rs,p1,q1,p2,q2,p3,q3);
        }
        return {true,h1,h2,h3};
    }

    // =========================================================================
    //  Order placement (called by OrderEngine)
    // =========================================================================
    BurstResult sendBurst(int k1,SIGNED_LONG s1,SIGNED_LONG p1,SIGNED_LONG q1,
                          int k2,SIGNED_LONG s2,SIGNED_LONG p2,SIGNED_LONG q2) {
        if(!_poolOk(k1)||!_poolOk(k2)) return {};
        API2::DATA_TYPES::RiskStatus rs=0;
        OrderHandle h1=_placeOne(_pools[k1],rs,s1,p1,q1,k1);
        OrderHandle h2=_placeOne(_pools[k2],rs,s2,p2,q2,k2);
        return {true,h1,h2};
    }
    // 3-leg burst — all 3 placed atomically (muTrade supports ≤3 legs per wrapper)
    BurstResult sendBurst3(
        int k1,SIGNED_LONG s1,SIGNED_LONG p1,SIGNED_LONG q1,
        int k2,SIGNED_LONG s2,SIGNED_LONG p2,SIGNED_LONG q2,
        int k3,SIGNED_LONG s3,SIGNED_LONG p3,SIGNED_LONG q3) {
        if(!_poolOk(k1)||!_poolOk(k2)||!_poolOk(k3)) return {};
        API2::DATA_TYPES::RiskStatus rs=0;
        OrderHandle h1=_placeOne(_pools[k1],rs,s1,p1,q1,k1);
        OrderHandle h2=_placeOne(_pools[k2],rs,s2,p2,q2,k2);
        OrderHandle h3=_placeOne(_pools[k3],rs,s3,p3,q3,k3);
        return {true,h1,h2,h3};
    }

    OrderHandle sendOrder(int key,SIGNED_LONG sym,SIGNED_LONG px,SIGNED_LONG qty) {
        if(!_poolOk(key)) return INVALID_ORDER_HANDLE;
        API2::DATA_TYPES::RiskStatus rs=0;
        return _placeOne(_pools[key],rs,sym,px,qty,key);
    }
    void cancelOrder(OrderHandle h) {
        Rec* r=_recByHandle(h); if(!r) return;
        API2::DATA_TYPES::RiskStatus rs=0;
        r->wrapper->cancelOrder(rs);
    }
    // Shrink a resting order's remaining (unfilled) size by byQty, via a
    // price-preserving replace — leaves whatever's already filled and
    // whatever's still resting beyond byQty completely undisturbed. Used
    // when a paired leg needs to instantly steal exactly byQty of this
    // leg's resting quantity for an aggressive market fill (see GS5
    // exit's onFill leg-sync) instead of cancelling the whole thing.
    // Uses Rec::liveQty/cumFill (our own bookkeeping) rather than the
    // wrapper's getLastQuantity()/getLastFilledQuantity() — see the Rec
    // struct comment for why those read 0 on a still-resting order that
    // hasn't had a fill/cancel event yet. Falls back to a full cancel if
    // the shrink would leave nothing resting.
    void reducePending(int sid,SIGNED_LONG sym,SIGNED_LONG byQty) {
        if(byQty<=0) return;
        for(auto h:_pm.pendingHandlesForSym(sid,sym)) {
            Rec* r=_recByHandle(h); if(!r) continue;
            SIGNED_LONG remaining=r->liveQty-r->cumFill;
            SIGNED_LONG shrinkBy=std::min(byQty,remaining);
            if(shrinkBy<=0) {
                log("[SB] reduce Pending sid="+str(sid)+" sym=="+str(sym)+" byQty="+str(byQty)
                    +" liveQty="+str(r->liveQty)+" cumFill="+str(r->cumFill)
                    +" -> nothing left to shrink, skipped");
                continue;
            }
            SIGNED_LONG newTotal=r->liveQty-shrinkBy;
            API2::DATA_TYPES::RiskStatus rs=0;
            if(newTotal<=r->cumFill) {
                log("[SB] reducePending sid="+str(sid)+" sym="+str(sym)+" liveQty="+str(r->liveQty)
                    +" cumFill="+str(r->cumFill)+" shrinkBy="+str(shrinkBy)
                    +" -> newTotal<=cumFill, cancelling remainder instead of replacing");
                r->wrapper->cancelOrder(rs);
                r->liveQty=r->cumFill;
            } else {
                log("[SB] reducePending sid="+str(sid)+" sym="+str(sym)+" liveQty "+str(r->liveQty)
                    +"->"+str(newTotal)+" (cumFill="+str(r->cumFill)+" shrinkBy="+str(shrinkBy)
                    +") px="+str(r->livePx/100.0)+" -> replaceOrder sent");
                r->wrapper->replaceOrder(rs,r->livePx,newTotal);
                r->liveQty=newTotal;
            }
        }
    }
    // Like reducePending, but ONLY shrinks orders in the resting DAY pool
    // (bit28) — never a market/IOC order. GS5 leg-sync uses this to pull qty
    // off the other leg's own passive ASK order without accidentally
    // cancelling the aggressive catch-up it just fired (plain reducePending
    // walks ALL pending handles for the symbol and would hit whichever comes
    // first, including that market order).
    void reducePendingResting(int sid,SIGNED_LONG sym,SIGNED_LONG byQty) {
        if(byQty<=0) return;
        for(auto h:_pm.pendingHandlesForSym(sid,sym)) {
            Rec* r=_recByHandle(h); if(!r) continue;
            if((r->poolKey & 0x10000000)==0) continue;   // skip non-resting (market/IOC)
            SIGNED_LONG remaining=r->liveQty-r->cumFill;
            SIGNED_LONG shrinkBy=std::min(byQty,remaining);
            if(shrinkBy<=0) continue;
            SIGNED_LONG newTotal=r->liveQty-shrinkBy;
            API2::DATA_TYPES::RiskStatus rs=0;
            if(newTotal<=r->cumFill) {
                log("[SB] reducePendingResting sid="+str(sid)+" sym="+str(sym)+" liveQty="
                    +str(r->liveQty)+" cumFill="+str(r->cumFill)+" shrinkBy="+str(shrinkBy)
                    +" -> newTotal<=cumFill, cancelling remainder instead of replacing");
                r->wrapper->cancelOrder(rs);
                r->liveQty=r->cumFill;
            } else {
                log("[SB] reducePendingResting sid="+str(sid)+" sym="+str(sym)+" liveQty "
                    +str(r->liveQty)+"->"+str(newTotal)+" (cumFill="+str(r->cumFill)
                    +" shrinkBy="+str(shrinkBy)+") -> replaceOrder sent");
                r->wrapper->replaceOrder(rs,r->livePx,newTotal);
                r->liveQty=newTotal;
            }
            byQty-=shrinkBy;
            if(byQty<=0) return;
        }
    }
    // Repin a resting order's price to the current touch (e.g. ask-offset
    // for a sell) — used to chase a moving market instead of leaving the
    // order stuck at whatever price it was first placed at. No-op if the
    // order is already quoted at newPxRupees (avoids a replace storm on
    // every tick when the price hasn't actually moved) or if there's
    // nothing left resting to reprice.
    void repriceResting(int sid,SIGNED_LONG sym,double newPxRupees) {
        SIGNED_LONG newPx=(SIGNED_LONG)std::llround(newPxRupees*100.0);
        if(newPx<=0) return;
        for(auto h:_pm.pendingHandlesForSym(sid,sym)) {
            Rec* r=_recByHandle(h); if(!r) continue;
            if(r->livePx==newPx) continue;
            SIGNED_LONG remaining=r->liveQty-r->cumFill;
            if(remaining<=0) continue;
            API2::DATA_TYPES::RiskStatus rs=0;
            log("[SB] repriceResting sid="+str(sid)+" sym="+str(sym)+" px "
                +str(r->livePx/100.0)+"->"+str(newPx/100.0)+" qty="+str(r->liveQty)
                +" -> replaceOrder sent (chasing market)");
            r->wrapper->replaceOrder(rs,newPx,r->liveQty);
            r->livePx=newPx;
        }
    }
    // One-shot TRUE MARKET+IOC order (see buildOrderPoolMarket) dispatched
    // through the standard _placeAll pipeline (netting + PM/queue tracking)
    // — used to instantly catch up a leg that just lost a fill-race (see
    // GS5 exit's onFill) with no price ceiling/floor, so the requested qty
    // fills in full right now rather than being limited to whatever's
    // resting exactly at the current touch price. Not trackTarget: this is
    // a single fixed-qty shot; if the book genuinely can't supply the full
    // qty even sweeping every level (rare — no counterparty liquidity left
    // at all) it partial-fills-then-cancels like any IOC, and the EXISTING
    // onCanceled → _afterFill → onExecute retry loop picks up the remainder
    // naturally, since the handle is registered with the active queue item
    // exactly like any other order placed through _placeAll.
    void sendAggressive(int sid,SIGNED_LONG sym,bool isBuy,SIGNED_LONG qty,
                        const std::string& tag) {
        log("in aggressive");
        if(qty<=0) return;
        OrderReq req;
        req.strategyId  = sid;
        req.symbol      = sym;
        req.lotMultiple = isBuy? 1 : -1;
        req.exactQty    = qty;
        req.limitPx     = 0;      // ignored for MARKET orders; harmless
        req.marketOrder = true;   // sweeps the book — no price limit
        req.waitForFill = false;
        req.tag         = tag;
        req.priority    = SIG_PRIORITY_ENTRY;
        log("[SB] sendAggressive sid="+str(sid)+" sym="+str(sym)
            +" side="+std::string(isBuy?"BUY":"SELL")+" qty="+str(qty)+" tag="+tag
            +" -> MARKET+IOC dispatched (no price limit, sweeps book for full qty)");
        _placeAll({req});
    }
    OrderHandle reserveHandle() { return _nextH++; }
    bool isDryRun() const { return _dryRun; }

    // =========================================================================
    //  Position queries
    // =========================================================================
    bool hasAnyPending(int sid) const { return _pm.hasAnyPending(sid); }
    SIGNED_LONG netQty(int sid,SIGNED_LONG sym) const { return _pm.netQty(sid,sym); }

    // Per-strategy per-symbol (no cross-strategy blocking)
    bool hasPending(int sid,SIGNED_LONG sym) const { return _pm.hasPending(sid,sym); }
    // Global fallback
    bool hasPending(SIGNED_LONG sym) const { return _pm.hasPending(sym); }

    // True only if (sid,sym) has a pending order in a resting DAY pool
    // (dayPoolKey's bit28 tag — see buildOrderPoolDay) — NOT just any
    // pending order. A market/IOC order is technically "pending" for the
    // few microseconds between dispatch and fill confirmation too, but
    // that's not a passive order worth cancel-and-replacing; callers that
    // want to react specifically to a still-resting leg (e.g. GS5's
    // leg-sync) should gate on this instead of the plain hasPending, or
    // risk firing a redundant extra order against a leg that's already
    // independently in flight via its own market order.
    bool hasRestingPending(int sid,SIGNED_LONG sym) {
        for(auto h:_pm.pendingHandlesForSym(sid,sym)) {
            Rec* r=_recByHandle(h);
            if(r && (r->poolKey & 0x10000000)!=0) return true;
        }
        return false;
    }

    // Total remaining (unfilled) qty still live across (sid,sym)'s pending
    // order(s) — same liveQty-cumFill bookkeeping reducePending uses to
    // shrink an order, exposed read-only so a caller can tell how much a
    // leg's OWN order can still deliver on its own before deciding whether
    // it needs any forcing on top (see GS5 leg-sync: a leg that already
    // has enough resting to reach parity by itself needs no aggressive
    // top-up at all, and — critically — no cancel/replace of that resting
    // order either, since replaceOrder/cancelOrder are not instantaneous:
    // an order can still match in the book for a few seconds after the
    // request is sent, so shrinking an order to "make room" for an
    // aggressive top-up is itself a double-fill risk, not a fix for one).
    SIGNED_LONG pendingQty(int sid,SIGNED_LONG sym) {
        SIGNED_LONG total=0;
        for(auto h:_pm.pendingHandlesForSym(sid,sym)) {
            Rec* r=_recByHandle(h);
            if(r) total+=(r->liveQty-r->cumFill);
        }
        return total;
    }

    // Split of pendingQty by pool type (bit28 = resting DAY pool, see
    // buildOrderPoolDay). RESTING = the leg's own passive ASK order (a
    // cancel-and-replace candidate); MARKET = aggressive/IOC (bid-side) orders
    // still in flight. GS5 leg-sync needs the split: it CANCELS the other
    // leg's resting (ask) qty and crosses it, but must SUBTRACT the market
    // (bid) qty already in flight so it doesn't re-cross what a prior catch-up
    // is already delivering (the cause of the 325->455 runaway).
    SIGNED_LONG pendingQtyResting(int sid,SIGNED_LONG sym) {
        SIGNED_LONG total=0;
        for(auto h:_pm.pendingHandlesForSym(sid,sym)) {
            Rec* r=_recByHandle(h);
            if(r && (r->poolKey & 0x10000000)!=0) total+=(r->liveQty-r->cumFill);
        }
        return total;
    }
    SIGNED_LONG pendingQtyMarket(int sid,SIGNED_LONG sym) {
        SIGNED_LONG total=0;
        for(auto h:_pm.pendingHandlesForSym(sid,sym)) {
            Rec* r=_recByHandle(h);
            if(r && (r->poolKey & 0x10000000)==0) total+=(r->liveQty-r->cumFill);
        }
        return total;
    }

    Candle lastCandle(SIGNED_LONG s,int p) const { return _log.lastCandle(s,p); }
    bool   candleReady(SIGNED_LONG s,int p) const { return _log.candleReady(s,p); }

    // Rolling candle history (CandleStore) — look back over past bars.
    size_t candleCount (SIGNED_LONG s,int p) const { return _candles.count(s,p); }
    bool   candlesReady(SIGNED_LONG s,int p,int n=1) const { return _candles.ready(s,p,n); }
    Candle candleLatest(SIGNED_LONG s,int p) const { return _candles.latest(s,p); }
    Candle candleAgo   (SIGNED_LONG s,int p,int n) const { return _candles.ago(s,p,n); }
    std::vector<Candle> candleHistory(SIGNED_LONG s,int p,int n) const
        { return _candles.recent(s,p,n); }
    void   setCandleHistory(int n) { _candles.setMaxHistory(n); }

    // Order-time snapshot (OrderSnapshot.h) — see the file for full docs.
    void snapshotOrder(int sid, double spot, double delta, double gamma,
                       double theta, double po, const std::string& signalName) {
        _orderSnaps.set(sid, spot, delta, gamma, theta, po, signalName);
    }
    const OrderSnapshot& lastOrderSnapshot(int sid) const { return _orderSnaps.get(sid); }

    // =========================================================================
    //  Indicators
    // =========================================================================
    void trackEMA(SIGNED_LONG s,int p,int n) { _ind.trackEMA(s,p,n); }
    void trackSMA(SIGNED_LONG s,int p,int n) { _ind.trackSMA(s,p,n); }
    void trackBB (SIGNED_LONG s,int p,int n) { _ind.trackBB(s,p,n);  }
    double ema    (SIGNED_LONG s,int p,int n) const { return _ind.ema(s,p,n);     }
    double sma    (SIGNED_LONG s,int p,int n) const { return _ind.sma(s,p,n);     }
    double bbUpper(SIGNED_LONG s,int p,int n) const { return _ind.bbUpper(s,p,n); }
    double bbLower(SIGNED_LONG s,int p,int n) const { return _ind.bbLower(s,p,n); }
    double bbMid  (SIGNED_LONG s,int p,int n) const { return _ind.bbMid(s,p,n);   }
    bool indicatorReady(SIGNED_LONG s,int p,int n) const
        { return _ind.indicatorReady(s,p,n); }
    void warmupIndicators(const std::string& path) {
        auto hist = _log.warmupFromLog(path);
        _ind.warmup(hist);
        _candles.warmup(hist);   // seed rolling candle history too
    }

    // =========================================================================
    //  Time
    // =========================================================================
    int64_t nowMs() const {
        using namespace std::chrono;
        return duration_cast<milliseconds>(
            steady_clock::now().time_since_epoch()).count();
    }
    // Real wall-clock epoch ms (system_clock) — unlike nowMs() above
    // (steady_clock, monotonic "time since an arbitrary point"), this is a
    // genuine timestamp usable for the per-fill trade log's TIME column
    // (Rec::placedAtMs / FillInfo::orderThrownMs — see _placeOne/onFilled).
    static int64_t _wallClockMs() {
        using namespace std::chrono;
        return duration_cast<milliseconds>(
            system_clock::now().time_since_epoch()).count();
    }
    bool timeReached(int h,int m) const {
        time_t t=::time(nullptr); struct tm* lt=localtime(&t);
        return lt->tm_hour*60+lt->tm_min>=h*60+m;
    }
    bool pastTime(int hour,int min) {
        int key=hour*100+min;
        time_t t=::time(nullptr); struct tm* lt=localtime(&t);
        int today=lt->tm_yday,now=lt->tm_hour*60+lt->tm_min,tgt=hour*60+min;
        auto& g=_gates[key];
        if(today!=g.day){g.day=today;g.fired=false;}
        if(!g.fired&&now>=tgt){g.fired=true;return true;}
        return false;
    }
    std::string epochToYYYYMMDD(SIGNED_LONG e) const {
        time_t t=(time_t)e; struct tm* lt=localtime(&t);
        char buf[16];
        snprintf(buf,sizeof(buf),"%04d%02d%02d",
                 1900+lt->tm_year,1+lt->tm_mon,lt->tm_mday);
        return buf;
    }
    double dteYears(SIGNED_LONG epoch) const {
        double s=(double)epoch-(double)::time(nullptr);
        return s>0?s/31557600.0:0.0;
    }

    // =========================================================================
    //  Lifecycle
    // =========================================================================
    void setDone() {
        if(_done) return; _done=true;
        // for(int sid:_allSids()) _clearPosFile(sid);
        reqAddStrategyComment(
            API2::CONSTANTS::RSP_StrategyComment_STRATEGY_COMPLETED_SUCCESSFULLY);
        reqTerminateStrategy();
    }
    void setError(const char* r="") {
        if(_done) return; _done=true;
        fprintf(stderr,"[SB] ERROR: %s\n",r); fflush(stderr);
        reqAddStrategyComment(
            API2::CONSTANTS::RSP_StrategyComment_STRATEGY_ERROR_STATE);
        reqTerminateStrategy();
    }
    bool isDone() const { return _done; }
    void log(const std::string& msg) {
        fprintf(stderr,"%s\n",msg.c_str()); fflush(stderr);
        auto* d=reqQryDebugLog(); if(d) DEBUG_MESSAGE(d,msg);
    }

    // Push a free-text status string to the frontend (the strategy's custom
    // comment field, shown as-is — see sgContext.h's reqAddStrategyComment(
    // const String&) doc: "shown as it is at frontend"). Unlike log(), which
    // only reaches the debug log, this reaches the UI. Sets the comment then
    // immediately fires a STRATEGY_RUNNING response so it's actually
    // delivered now rather than riding along on whatever response happens
    // next — safe to call frequently (e.g. every hedge-greeks recompute,
    // ~500ms) since it's just a string swap + one response send, not a new
    // connection/heavy round trip.
    void displayComment(const std::string& text) {
        reqAddStrategyComment(text);
        reqSendStrategyResponse(
            API2::CONSTANTS::RSP_ResponseType_STRATEGY_RUNNING,
            API2::CONSTANTS::RSP_RiskStatus_SUCCESS);
    }

    // Push NAMED display fields to the frontend's dedicated read-only
    // spinbox fields (e.g. deltaGSv1/gammaGSv1/thetaGSv1/pointsOutGSv1 in
    // Params/params_v1.txt) — the mechanism SampleClearingAlgo's
    // display_greeks() uses (see sampleClearingAlgo.cpp), NOT
    // reqAddStrategyComment/displayComment above (that's one free-text
    // field, not these typed per-field slots). Each entry is
    // "<bareParamName>:<value>" — the bare params_txt key (e.g. "deltaGSv1"),
    // NOT its display label ("GS Delta") and NOT a shortened alias — the
    // frontend matches display fields back to their schema entry by this
    // exact key.
    //
    // reqQrySendCustomResponseEx (not the plain -Response variant) because
    // this strategy is built as an externally-linked .so module, matching
    // sgContext.h's doc split ("...Ex - for frontend externally created api2
    // strategy" vs the plain one for internally-created strategies).
    bool displayFields(const std::list<std::string>& fields, int rowId = 0) {
        std::string customData;
        return reqQrySendCustomResponseEx(customData, fields, rowId);
    }

    static std::string str(SIGNED_LONG v)   { return std::to_string(v); }
    static std::string str(UNSIGNED_LONG v) { return std::to_string(v); }
    static std::string str(int v)           { return std::to_string(v); }
    static std::string str(double v)        { return std::to_string(v); }

protected:
    bool _initFailed = false;

private:
    // ── muTrade / lifecycle ───────────────────────────────────────────────────
    API2::StrategyParameters* _sp  = nullptr;
    API2::UserParams*         _up  = nullptr;
    API2::AccountDetail       _acc;
    bool _setupDone=false, _done=false, _dryRun=false;
    bool _modify=false;   // set by onCMDModifyStrategy, consumed on trading thread
    // Session latches, set by onCMDSessionUpdate, polled on the trading thread.
    bool _casTransition=false, _casOrderCollection=false;
    int  _nextH=1;

    // ── Core ──────────────────────────────────────────────────────────────────
    Logger           _log;
    CandleStore      _candles;   // rolling history of completed bars (Candle.h)
    OrderSnapshotStore _orderSnaps;  // "at order time" spot/greeks per sid (OrderSnapshot.h)
    Indicators       _ind;
    PositionManager  _pm;
    OrderEngine      _oe;

    // ── Block registries ──────────────────────────────────────────────────────
    std::vector<ISignalBlock*>   _signals;
    std::vector<IHedgeBlock*>    _hedges;
    std::vector<IDecisionBlock*> _decisions;
    std::vector<IExitBlock*>     _exits;
    std::map<int,int>            _ls;      // sid → lotSize
    std::set<int>                _exiting;

    // ── Per-strategy queues ───────────────────────────────────────────────────
    std::map<int,StrategySignalQueue> _queues;
    std::map<int,IDecisionBlock*>     _decMap;
    InternalNetter                    _netter;

    // ── RMS-reject back-off ───────────────────────────────────────────────────
    // _rmsPauseMs:    sid → configured back-off. ABSENT = feature off for that
    //                 sid, which is the default for every strategy that never
    //                 calls setRmsRejectPauseMs().
    // _rmsPauseUntil: sid → nowMs() value at which that sid may trade again.
    std::map<int,int64_t> _rmsPauseMs;
    std::map<int,int64_t> _rmsPauseUntil;

    // Arm the back-off for sid. No-op unless this strategy opted in.
    void _armRmsPause(int sid) {
        auto cfg = _rmsPauseMs.find(sid);
        if (cfg == _rmsPauseMs.end()) return;
        _rmsPauseUntil[sid] = nowMs() + cfg->second;
        log("[SB] sid=" + str(sid) + " RMS reject — pausing entries/hedges for "
            + str((int)cfg->second) + "ms (exits still allowed)");
    }

    // True if sid's queue must not advance right now. `topPriority` comes from
    // StrategySignalQueue::peekTopPriority(): EXIT-priority work bypasses the
    // pause entirely so a rejected squareoff still retries immediately.
    //
    // Resume needs no trigger. onTimerEvent re-arms itself every 2000ms and
    // market ticks arrive faster; both re-drive _advance(), so the first call
    // past the deadline simply returns false and the queue picks up exactly
    // where it left off. Nothing was popped while paused, so nothing is lost.
    //
    // nowMs() is steady_clock — monotonic, immune to wall-clock adjustment,
    // which is what an interval measurement wants.
    bool _rmsPaused(int sid, int topPriority) {
        auto it = _rmsPauseUntil.find(sid);
        if (it == _rmsPauseUntil.end()) return false;
        if (nowMs() >= it->second) {
            log("[SB] sid=" + str(sid) + " RMS reject pause expired — resuming");
            _rmsPauseUntil.erase(it);
            return false;
        }
        if (topPriority == SIG_PRIORITY_EXIT) return false;   // exits never wait
        return true;
    }

    // ── Time gates ────────────────────────────────────────────────────────────
    struct Gate { int day=-1; bool fired=false; };
    std::map<int,Gate> _gates;

    // ── Instrument cache ──────────────────────────────────────────────────────
    mutable std::unordered_map<SIGNED_LONG,API2::COMMON::Instrument*> _ic;
    API2::COMMON::Instrument* _inst(SIGNED_LONG sym,bool live) {
        auto it=_ic.find(sym);
        if(it!=_ic.end()) return it->second;
        try {
            auto* i=createNewInstrument((UNSIGNED_LONG)sym,live,!live,false,false,5);
            _ic[sym]=i; return i;
        } catch(...){
            fprintf(stderr,"[SB] _inst failed %lld\n",(long long)sym);
            return nullptr;
        }
    }

    // ── Order pools ───────────────────────────────────────────────────────────
    struct Pool { CircularOrderPool circ; bool isBuy=false; SIGNED_LONG sym=0; int sid=0; };
    std::unordered_map<int,Pool> _pools;
    bool _poolOk(int k) const {
        auto it=_pools.find(k);
        return it!=_pools.end()&&it->second.circ.getAvailableCount()>0;
    }

    // ── Two-leg combo pools (one OrderWrapperAPI::newOrder per CE+PE pair) ──
    struct TwoLegPool {
        CircularOrderPool circ;
        SIGNED_LONG sym1=0, sym2=0;
        bool buy1=false, buy2=false;
    };
    std::unordered_map<int,TwoLegPool> _twoPools;

    // ── Three-leg combo pools (one OrderWrapperAPI::newOrder per 3-leg set) ──
    struct ThreeLegPool {
        CircularOrderPool circ;
        SIGNED_LONG sym1=0, sym2=0, sym3=0;
        bool buy1=false, buy2=false, buy3=false;
    };
    std::unordered_map<int,ThreeLegPool> _threePools;

    std::unordered_map<API2::COMMON::OrderWrapper*,int> _wrapperLegsRemaining;

    // ── Order records ─────────────────────────────────────────────────────────
    // liveQty/livePx are OUR OWN mirror of the order's current total size/price
    // — NOT read from the wrapper's getLastQuantity()/getLastQuotedPrice(),
    // which only update inside processConfirmation() and we only call that
    // from onFilled/onPartialFill/onCanceled/onNewReject — NOT from onConfirmed
    // (the initial "order accepted, now resting" ack, which is a no-op here).
    // A brand-new resting order that hasn't yet had a fill/cancel event
    // therefore reads 0/0 from those getters even though it's fully live —
    // reducePending/repriceResting need a reliable number *before* any fill,
    // so they use liveQty/livePx instead, updated by us at every placement
    // and every successful reduce/reprice.
    struct Rec {
        API2::COMMON::OrderWrapper* wrapper=nullptr;
        int poolKey=0, strategyId=0;
        OrderHandle handle=INVALID_ORDER_HANDLE;
        SIGNED_LONG sym=0, cumFill=0;
        std::string tag;
        SIGNED_LONG liveQty=0;   // current total order size (filled + still resting), paise-qty units
        SIGNED_LONG livePx=0;    // current resting price, paise
        int64_t     placedAtMs=0; // real wall-clock ms when _placeOne sent this
                                   // order — see FillInfo::orderThrownMs.
    };
    std::unordered_map<API2::COMMON::OrderId*,Rec> _recs;

    OrderHandle _placeOne(Pool& pl,API2::DATA_TYPES::RiskStatus& rs,
                          SIGNED_LONG sym,SIGNED_LONG px,
                          SIGNED_LONG qty,int key) {
        auto w=pl.circ.acquire();
        OrderHandle h=_nextH++;
        _recs[w->_orderId]={w,key,pl.sid,h,sym,0,"",qty,px,_wallClockMs()};   // real strategyId from the pool (was hardcoded 4)
        log("[ORDER] sym= px= qty= isBuy= client=  "+
            std::to_string((long long)pl.sym) + " " +std::to_string(px/100.0)+" " +std::to_string((long long)qty)+ " "+std::to_string(pl.isBuy));
        if(!_dryRun) w->newOrder(rs,px,qty,px);
        return h;
    }
    Rec* _recByOid(API2::COMMON::OrderId* o) {
        auto it=_recs.find(o); return it!=_recs.end()?&it->second:nullptr;
    }
    Rec* _recByHandle(OrderHandle h) {
        for(auto&[o,r]:_recs) if(r.handle==h) return &r;
        return nullptr;
    }
    void _release(API2::COMMON::OrderId* o) {
        auto it=_recs.find(o); if(it==_recs.end()) return;
        auto* w=it->second.wrapper;
        int k=it->second.poolKey;
        _recs.erase(it);
        // Multi-leg combo wrapper (2- or 3-leg): only return to its pool once
        // ALL of its legs have released.
        auto twit=_wrapperLegsRemaining.find(w);
        if(twit!=_wrapperLegsRemaining.end()) {
            if(--twit->second>0) return;
            _wrapperLegsRemaining.erase(twit);
            w->reset();
            if(_twoPools.count(k))        _twoPools[k].circ.addWrapper(*w);
            else if(_threePools.count(k)) _threePools[k].circ.addWrapper(*w);
            return;
        }
        w->reset();
        if(_pools.count(k)) _pools[k].circ.addWrapper(*w);
    }

    // =========================================================================
    //  Queue helpers
    // =========================================================================
    void _ensureQueue(int sid,int ls=-1) {
        if(_queues.count(sid)) {
            if(ls>0) _queues[sid]=StrategySignalQueue(sid,ls); return;
        }
        int lotSz=(ls>0)?ls:(_ls.count(sid)?_ls.at(sid):1);
        _queues[sid]=StrategySignalQueue(sid,lotSz);
    }

    IDecisionBlock* _dec(int sid) {
        auto it=_decMap.find(sid);
        return it!=_decMap.end()?it->second:nullptr;
    }
    int _lotSize(int sid) const {
        auto it=_ls.find(sid); return it!=_ls.end()?it->second:1;
    }
    std::set<int> _allSids() const {
        std::set<int> s;
        for(auto* b:_signals)   s.insert(b->strategyId());
        for(auto* b:_decisions) s.insert(b->strategyId());
        return s;
    }

    // ── Enqueue one (Signal, SignalMeta) ──────────────────────────────────────
    void _enqueue(const Signal& sig, const SignalMeta& meta) {
        int sid = sig.strategyId;

        // EXIT signals mark strategy as exiting
        // if(sig.priority >= SIG_PRIORITY_EXIT)
        //     _exiting.insert(sid);

        // An EXIT signal PERMANENTLY disables this sid's signal/hedge blocks
        // for the rest of the run (terminal exit: EOD / stop-loss / manual
        // squareoff — done for the day, must not re-enter).
        //
        // Two CYCLIC exits are exceptions — they square off but MUST be able
        // to keep trading afterward, so they must NOT set _exiting:
        //   SKEW_REVERT: Skew is a multi-day mean-reversion trade that squares
        //     off when the skew reverts to its entry mean, then re-enters when
        //     the band is breached again (via the signal block; see
        //     signal/Skew.h's _selected reset).
        //   REPOSITION: V4's FAR-mode hedge closes every leg and immediately
        //     rebuilds a fresh ATM straddle (see decision/GammaShorting_v4.h).
        //     It is emitted by the HEDGE block at EXIT priority — if it set
        //     _exiting it would permanently freeze the hedge block after the
        //     first reposition, leaving the rebuilt straddle un-hedged (no
        //     further hedges, no further repositions) for the rest of the run.
        // The hasAnyPending gate in _collect already blocks signal/hedge
        // interference while the squareoff/rebuild is in flight, so skipping
        // _exiting for these is safe.
        if(sig.priority == SIG_PRIORITY_EXIT &&
           sig.type != SignalType::SKEW_REVERT &&
           sig.type != SignalType::REPOSITION) {
            bool wasAlreadyExiting = _exiting.count(sid) > 0;
            _exiting.insert(sid);
            if (!wasAlreadyExiting) {
                log("[SB] _exiting SET for sid=" + str(sid)
                    + " by signal type=" + std::string(signalName(sig.type))
                    + " reason=" + sig.reason
                    + " — hedge/signal blocks for this sid are now PERMANENTLY"
                    + " disabled for the rest of this run");
            }
        }


        auto* db = _dec(sid);

        SignalQueueItem item;
        item.signal      = sig;
        item.isStatic    = meta.isStatic;
        item.isExclusive = meta.isExclusive;
        item.batchLots   = meta.batchLots;
        item.validator   = meta.validator;  // std::function<bool(StrategyContext&)>

        if(meta.isStatic) {
            if(!db) return;
            auto pos    = _pm.positions(sid);
            auto orders = db->onSignal(sig, pos, _ctx());
            if(orders.empty()) return;   // decision rejected this signal
            item.frozenOrders.assign(orders.begin(), orders.end());
        }

        _ensureQueue(sid);
        _queues[sid].push(std::move(item));
    }

    // ── Collect signals from all blocks ──────────────────────────────────────
    void _collect(SIGNED_LONG sym, const std::vector<Candle>& candles) {
        // Signal blocks — skip if exiting
        for(auto* b:_signals) {
            if(_exiting.count(b->strategyId())) continue;
            if(_pm.hasAnyPending(b->strategyId())) continue;
            for(auto&[s,m]:b->onTick(sym,_ctx()))   _enqueue(s,m);
            // for(auto& c:candles)
            //     for(auto&[s,m]:b->onCandle(c.periodMin,c,_ctx())) _enqueue(s,m);
        }
        // Hedge blocks — skip if exiting
        for(auto* b:_hedges) {
            if(_exiting.count(b->strategyId())) continue;
            if(_pm.hasAnyPending(b->strategyId())) continue;
            for(auto&[s,m]:b->onTick(sym,_ctx())) _enqueue(s,m);
        }
        // Exit blocks — always run (they drive the exit). Deliberately NOT
        // gated on hasAnyPending: a resting order IS a pending order, so
        // that gate would skip onTick for the entire time there's a resting
        // leg to chase (see GS5's _chaseRestingPrice) or a stop-loss to
        // monitor — exactly the situations exit blocks most need to run in.
        for(auto* b:_exits) {
            auto pos=_pm.positions(b->strategyId());
            for(auto&[s,m]:b->onTick(sym,pos,_ctx())) _enqueue(s,m);
        }
    }

    // ── Advance all queues → collect orders ───────────────────────────────────
    std::vector<OrderReq> _advance() {
        std::vector<OrderReq> all;
        for(auto&[sid,queue]:_queues) {
            // RMS-reject back-off: skip this sid's queue ENTIRELY rather than
            // advancing it and dropping the output downstream. advance() pops
            // the batch off frozenOrders, so discarding the result (e.g. in
            // _placeAll) would silently lose those lots — the signal would
            // believe it had placed them. Skipping here leaves the queue
            // untouched, so it resumes intact when the window expires.
            if(_rmsPaused(sid, queue.peekTopPriority())) continue;
            auto out = queue.advance(_ctx());
            switch(out.result) {

            case StrategySignalQueue::AdvanceResult::STATIC_ORDERS:
                for(auto& r:out.orders) all.push_back(r);
                break;

            case StrategySignalQueue::AdvanceResult::DYNAMIC_EXEC: {
                auto* db=_dec(sid); if(!db){queue.signalDone();break;}
                auto pos=_pm.positions(sid);
                auto orders=db->onExecute(out.activeSignal,pos,_ctx());
                if(orders.empty()) {
                    queue.signalDone();
                } else {
                    orders=_resolveQty(orders,out.batchLots,sid);
                    if(orders.empty()) { queue.signalDone(); break; }
                    for(auto& r:orders) all.push_back(r);
                }
                break;
            }
            default: break;
            }
        }
        return all;
    }

    // ── Batch cap — per instrument (not cumulative) ──────────────────────────
    // muTrade allows 20 lots per instrument per burst.
    // Each leg is independently capped; all legs included in output.
    std::vector<OrderReq> _cap(const std::vector<OrderReq>& in,
                                int batchLots, int sid) {
        if(batchLots<=0) return in;
        int ls=_lotSize(sid);
        std::vector<OrderReq> out;
        for(auto req:in) {
            SIGNED_LONG qty=req.exactQty>0?req.exactQty:
                (SIGNED_LONG)std::abs(req.lotMultiple)*ls;
            SIGNED_LONG lots=qty/ls;
            // Cap this instrument independently
            if(lots > (SIGNED_LONG)batchLots)
                req.exactQty=(SIGNED_LONG)batchLots*ls;
            out.push_back(req);   // all legs included, each capped
        }
        return out;
    }

    // ── PM-aware qty resolver for dynamic target-tracking orders ─────────────
    // For orders with trackTarget=true:
    //   remaining = req.exactQty - |PM.netQty(sid, sym)|
    //   batchQty  = min(batchLots * lotSize, remaining)
    //   Skips legs where remaining <= 0 (already at target).
    // For orders with trackTarget=false: applies standard _cap logic.
    // Returns empty only when ALL trackTarget legs are at target
    // (non-trackTarget legs are always included as-is with lot cap).
    // Caller should call queue.signalDone() when this returns empty.
    std::vector<OrderReq> _resolveQty(std::vector<OrderReq> orders,
                                       int batchLots, int sid) {
        int ls = _lotSize(sid);
        if (ls <= 0) ls = 1;
        std::vector<OrderReq> result;
        for (auto req : orders) {
            SIGNED_LONG fullQty = req.exactQty > 0
                ? req.exactQty
                : (SIGNED_LONG)std::abs(req.lotMultiple) * ls;

            if (req.trackTarget) {
                // Progress-tracking: cap to min(batchLots*ls, remaining)
                SIGNED_LONG filled = std::abs(_pm.netQty(req.strategyId, req.symbol));
                SIGNED_LONG remaining = fullQty - filled;
                if (remaining <= 0) continue;  // this leg already at target
                SIGNED_LONG batchQty = (batchLots > 0)
                    ? std::min(remaining, (SIGNED_LONG)batchLots * ls)
                    : remaining;
                req.exactQty = batchQty;
                result.push_back(req);
            } else {
                // Standard lot-based cap (unchanged behavior)
                SIGNED_LONG lots = fullQty / ls;
                if (batchLots > 0 && lots > (SIGNED_LONG)batchLots)
                    req.exactQty = (SIGNED_LONG)batchLots * ls;
                else
                    req.exactQty = fullQty;
                result.push_back(req);
            }
        }
        return result;
    }

    // ── Place: net + market ───────────────────────────────────────────────────
    void _placeAll(std::vector<OrderReq> orders) {
        if(orders.empty()) return;
        auto market=_netter.net(orders,_pm,
            [this](SIGNED_LONG s){return mid(s);},(SIGNED_LONG)1);
        if(!market.empty()) _oe.place(market,*this,_pm,_ls);
    }

    // ── After fill: advance queue and place next batch ────────────────────────
    void _afterFill(int sid) {
        auto it=_queues.find(sid); if(it==_queues.end()) return;
        auto& queue=it->second;
        // Same back-off gate as _advance(), and for the same reason: return
        // BEFORE queue.advance() so nothing is popped. The next timer tick or
        // market tick re-drives this queue through _advance() once the window
        // expires, so no explicit resume path is needed here.
        if(_rmsPaused(sid, queue.peekTopPriority())) {
            log("[CONT] sid="+str(sid)+" _afterFill suppressed — RMS reject pause");
            return;
        }
        auto out=queue.advance(_ctx());
        log("[CONT] sid="+str(sid)+" _afterFill advance.result="+str((int)out.result)
            +" pending="+str((int)queue.ordersPending())
            +" hasDyn="+str((int)queue.hasActiveDynamic()));
        std::vector<OrderReq> orders;
        if(out.result==StrategySignalQueue::AdvanceResult::STATIC_ORDERS) {
            orders=out.orders;
        } else if(out.result==StrategySignalQueue::AdvanceResult::DYNAMIC_EXEC) {
            auto* db=_dec(sid);
            if(db) {
                auto pos=_pm.positions(sid);
                orders=db->onExecute(out.activeSignal,pos,_ctx());
                log("[CONT] sid="+str(sid)+" onExecute returned "+str((int)orders.size())+" legs");
                if(orders.empty()) { queue.signalDone(); return; }
                orders=_resolveQty(orders,out.batchLots,sid);
                log("[CONT] sid="+str(sid)+" _resolveQty returned "+str((int)orders.size())
                    +" legs batchLots="+str(out.batchLots));
                if(orders.empty()) { queue.signalDone(); return; }
            }
        }
        if(!orders.empty()) _placeAll(orders);
    }

    // =========================================================================
    //  Position persistence
    // =========================================================================
    std::string _posPath(int sid) const
        { return "positions_"+std::to_string(sid)+".csv"; }
    void _loadPos(int sid) {
        auto rows=PositionManager::loadFromFile(_posPath(sid));
        if(rows.empty()) return;
        fprintf(stderr,"[SB] RECOVERY sid=%d: %zu positions\n",sid,rows.size());
        for(auto& r:rows)
            _pm.injectPosition(r.strategyId,r.sym,r.netQty,r.avgPxRupees);
    }
    void _savePos(int sid) { _pm.persistAll(_posPath(sid)); }
    void _clearPosFile(int sid) { std::remove(_posPath(sid).c_str()); }

    // =========================================================================
    //  Frontend modify — apply the params staged in onCMDModifyStrategy.
    //  Signal blocks own the live Params struct; applyStagedParams() is just
    //  a cheap struct-copy from the already-safely-snapshotted staging copy
    //  (see onCMDModifyStrategy) — no dereferencing of the (possibly stale)
    //  modify-params pointer happens here. Decision/exit blocks hold a const&
    //  to the signal block's _p, so they see the refreshed values immediately
    //  with no action of their own needed (their readParams() is a no-op).
    //  Hedge/decision/exit readParams() are still called for completeness —
    //  harmless no-ops for every strategy today, since none owns its own
    //  Params — but kept in case a future block ever does.
    //  Equivalent to SampleClearingAlgo's mapModifiedParameters().
    // =========================================================================
    void _applyModify() {
        for(auto* b:_signals)   b->applyStagedParams();
        for(auto* b:_hedges)    b->readParams(*this);
        for(auto* b:_decisions) b->readParams(*this);
        for(auto* b:_exits)     b->readParams(*this);
        log("[SB] staged params applied after frontend modify");
    }

    // =========================================================================
    //  muTrade callbacks
    // =========================================================================
    void onTimerEvent() override {
        if(_done) return;
        if(!_setupDone) {
            _setupDone=true;
            if(_initFailed){setError("initFailed");return;}
            _runSetup();
            reqSendStrategyResponse(
                API2::CONSTANTS::RSP_ResponseType_STRATEGY_RUNNING,
                API2::CONSTANTS::RSP_RiskStatus_SUCCESS,
                API2::CONSTANTS::RSP_StrategyComment_USER_INPUT);
        }
        // Apply any pending frontend modify (re-read params into the blocks).
        if(_modify) { _applyModify(); _modify=false; }
        // Timer-based exits
        for(auto* eb:_exits) {
            auto pos=_pm.positions(eb->strategyId());
            for(auto&[s,m]:eb->onTimer(pos,_ctx())) _enqueue(s,m);
        }
        // Timer-based signal entries — see ISignalBlock::onTimer (IBlock.h):
        // default no-op, opted into only by blocks whose entry timing must
        // survive a gap in market ticks (e.g. GammaShorting_v3's scheduled
        // tranches). Gated on _exiting only — NOT hasAnyPending: a strategy-
        // wide pending gate here would also block hedge from firing while
        // an entry batch is in flight, which some strategies (e.g. V1/V3's
        // hedge) deliberately need to do — a partially-built, already
        // delta-imbalanced position must be hedgeable mid-build, not just
        // after. Signal-block-level re-fire protection against a SPECIFIC
        // still-pending entry order is each block's own responsibility (see
        // GammaShortV3Signal::_checkTranches's per-symbol hasPending guard).
        for(auto* sb2:_signals) {
            if(_exiting.count(sb2->strategyId())) continue;
            for(auto&[s,m]:sb2->onTimer(_ctx())) _enqueue(s,m);
        }
        // Timer-based hedge recompute — see IHedgeBlock::onTimer (IBlock.h):
        // default no-op, opted into only by blocks whose Greeks/display push
        // must run on a reliable cadence instead of only on a market tick
        // (e.g. GammaShorting_v1/v3's frontend delta/gamma/theta/pointsOut
        // display fields). Gated on _exiting only — see comment on the
        // signals loop above for why hasAnyPending is deliberately NOT used
        // here; each hedge block guards against stacking its OWN repeated
        // hedge signals via a pending-order check scoped to the symbols it
        // would trade (see GammaShortV3Hedge's _hedgeOrderPending).
        for(auto* hb:_hedges) {
            if(_exiting.count(hb->strategyId())) continue;
            for(auto&[s,m]:hb->onTimer(_ctx())) _enqueue(s,m);
        }
        // Self-heal any IOC/market order whose fill/cancel confirmation never
        // arrived — see _purgeStaleHandles. Runs every tick (this is the
        // existing 20ms/2s timer loop) so a stuck queue recovers within
        // kIocStaleMs instead of needing manual intervention.
        _purgeStaleHandles();
        auto orders=_advance();
        _placeAll(orders);
        if(!_done) reqTimerEvent(2000);
    }

    void onMarketDataEvent(UNSIGNED_LONG usym) override {
        if(_done||!_setupDone) return;
        SIGNED_LONG sym=(SIGNED_LONG)usym;

        // Step 1: Logger + Indicators
        auto* md=reqQryUpdateMarketData(usym);
        SIGNED_LONG qty=md?md->getLastTradeQty():1;
        auto candles=_log.update(sym,ltp(sym),qty,nowMs());
        for(auto& c:candles) { _ind.onCandle(c); _candles.onCandle(c); }

        // Step 2: Collect signals → queues
        _collect(sym,candles);

        // Step 3: Advance queues → orders
        auto orders=_advance();

        // Step 4: Net + place
        _placeAll(orders);
    }

    void onFilled(API2::OrderConfirmation& c,
                  API2::COMMON::OrderId* o) override {
        reqQryDebugLog()->saveConfirmation(c);
        Rec* r=_recByOid(o); if(!r) return;
        r->wrapper->processConfirmation(c);
        SIGNED_LONG px=c.getLastFillPrice(),qty=c.getLastFillQuantity();
        r->cumFill+=qty;
        _pm.onFill(r->handle,px,qty);
        _oe.onFill(r->handle);
        int sid=r->strategyId;
        // _savePos(sid);

        // Notify queue → advance if all fills received
        auto it=_queues.find(sid);
        if(it!=_queues.end()) {
            bool allFilled=it->second.onFill(r->handle);
            log("[CONT] sid="+str(sid)+" onFilled allFilled="+str((int)allFilled)
                +" pending="+str((int)it->second.ordersPending())
                +" hasDyn="+str((int)it->second.hasActiveDynamic())+" tag="+r->tag);
            // Once a batch fully fills, advance the queue to place the next slice
            // for BOTH static and dynamic signals. Dynamic trackTarget entries
            // (ENTER_STRADDLE) whose target exceeds batchLots*lotSize need this
            // to scale into the full position; without it they stall after slice 1.
            if(allFilled) _afterFill(sid);
        }

        // Fill-based exit signals
        FillInfo fi{sid,r->sym,px,qty,r->cumFill,false,r->tag};
        fi.appOrderId      = std::to_string(c.getClOrderId());
        fi.exchangeOrderId = c.getExchangeOrderId();
        fi.orderThrownMs   = r->placedAtMs;
        fi.orderGenMs      = (int64_t)c.getExchangeEntryTime() * 1000LL;
        _release(o);
        for(auto* eb:_exits) {
            if(eb->strategyId()!=sid) continue;
            auto pos=_pm.positions(sid);
            for(auto&[s,m]:eb->onFill(fi,pos,_ctx())) _enqueue(s,m);
        }
    }

    void onPartialFill(API2::OrderConfirmation& c,
                       API2::COMMON::OrderId* o) override {
        reqQryDebugLog()->saveConfirmation(c);
        Rec* r=_recByOid(o); if(!r) return;
        r->wrapper->processConfirmation(c);
        SIGNED_LONG px=c.getLastFillPrice(),qty=c.getLastFillQuantity();
        r->cumFill+=qty;
        _pm.onPartial(r->handle,px,qty);
        // Stay pending — no queue advance, no _release, on partial (the order
        // is still live, awaiting more fills or an eventual cancel). But the
        // exit block must still see this fill: with IOC validity, a partial
        // fill followed by a cancel of the remainder is the common case, not
        // an edge case — skipping onFill() here would silently drop that
        // fill's cash flow from the exit's realized-PnL accumulator (and its
        // [TRADE] log line) even though PositionManager already applied it to
        // the true net position above.
        int sid=r->strategyId;
        FillInfo fi{sid,r->sym,px,qty,r->cumFill,false,r->tag};
        fi.appOrderId      = std::to_string(c.getClOrderId());
        fi.exchangeOrderId = c.getExchangeOrderId();
        fi.orderThrownMs   = r->placedAtMs;
        fi.orderGenMs      = (int64_t)c.getExchangeEntryTime() * 1000LL;
        for(auto* eb:_exits) {
            if(eb->strategyId()!=sid) continue;
            auto pos=_pm.positions(sid);
            for(auto&[s,m]:eb->onFill(fi,pos,_ctx())) _enqueue(s,m);
        }
    }

    // void onCanceled(API2::OrderConfirmation& c,
    //                 API2::COMMON::OrderId* o) override {
    //     reqQryDebugLog()->saveConfirmation(c);
    //     Rec* r=_recByOid(o); if(!r) return;
    //     r->wrapper->processConfirmation(c);
    //     bool isSq=(r->tag=="squareoff");
    //     int sid=r->strategyId;
    //     _pm.onCancel(r->handle);
    //     _oe.onCancel(r->handle);
    //     auto it=_queues.find(sid);
    //     if(it!=_queues.end()) it->second.onCancel(r->handle);
    //     _release(o);
    //     if(isSq) _afterFill(sid);   // retry squareoff
    // }
    void onCanceled(API2::OrderConfirmation& c, API2::COMMON::OrderId* o) override {
        reqQryDebugLog()->saveConfirmation(c);
        Rec* r=_recByOid(o); if(!r) return;
        r->wrapper->processConfirmation(c);
        bool isSq=(r->tag=="squareoff");
        int sid=r->strategyId;
        _pm.onCancel(r->handle);
        _oe.onCancel(r->handle);
        auto it=_queues.find(sid);
        if(it!=_queues.end()) {
            it->second.onCancel(r->handle);
            if(isSq) {
                _release(o);
                _afterFill(sid);   // retry squareoff
                return;
            }
            // Dynamic signal (e.g. trackTarget entry): partial-fill + cancel is
            // normal IOC behaviour — retry remaining qty once ALL pending
            // handles for this batch have cleared. BUT only retry IMMEDIATELY
            // if this order made progress (a fill): a pure ZERO-fill cancel
            // means the price wasn't executable, and instant-retrying at the
            // same tick-frozen price just busy-loops at microsecond speed
            // (spamming the exchange, starving market-data processing). For a
            // zero-fill cancel, defer to the next onTimerEvent/onMarketDataEvent
            // _advance, which re-runs onExecute with a FRESH price (e.g. V5's
            // IOC-at-ask entry re-reads the live ask each cycle). The timer is
            // 20ms; market ticks arrive faster — so the retry is naturally
            // paced instead of a tight loop.
            if(!it->second.ordersPending() && it->second.hasActiveDynamic()) {
                bool madeProgress = (r->cumFill > 0);
                _release(o);
                if(madeProgress) _afterFill(sid);   // else: next tick/timer re-drives
                return;
            }
            // Static signal leg cancelled: abandon if nothing else pending
            if(it->second.discardIfAbandoned())
                log("[SB] sid="+str(sid)+" queue released after cancel (entry abandoned)");
        }
        _release(o);
    }

    void onNewReject(API2::OrderConfirmation& c,
                     API2::COMMON::OrderId* o) override {
        reqQryDebugLog()->saveConfirmation(c);
        Rec* r=_recByOid(o); if(!r) return;
        r->wrapper->processConfirmation(c);
        log("[SB] REJECT sym="+str(r->sym)+" tag="+r->tag);
        bool isSq=(r->tag=="squareoff");
        int sid=r->strategyId;
        _pm.onCancel(r->handle);
        _oe.onCancel(r->handle);
        auto it=_queues.find(sid);
        if(it!=_queues.end()) {
            it->second.onCancel(r->handle);
            if(isSq) {
                _release(o);
                _afterFill(sid);
                return;
            }  
            if(it->second.discardIfAbandoned()) {
                log("[SB] sid="+str(sid)+" queue released after reject (entry abandoned)");
            }
        }
        _release(o);
    }

    // RMS rejection. Cleanup is identical to a plain exchange reject, so the
    // body still delegates to onNewReject() — the only addition is arming the
    // opt-in back-off (setRmsRejectPauseMs), which stops this strategy sending
    // new entry/hedge orders for the configured window.
    //
    // Armed BEFORE onNewReject() runs, deliberately: onNewReject() erases the
    // order record via _release(o), after which _recByOid(o) returns nullptr
    // and the strategyId is no longer recoverable. Arming first also means the
    // squareoff-retry path inside onNewReject() already sees the pause — which
    // is harmless, since exits bypass it by design (see _rmsPaused).
    //
    // Only RMS rejects trigger the back-off; plain exchange rejects still go
    // straight to onNewReject() with no pause.
    void onRmsReject(API2::OrderConfirmation& c,
                     API2::COMMON::OrderId* o) override {
        Rec* r = _recByOid(o);            // pure map lookup, safe to call twice
        if(r) _armRmsPause(r->strategyId);
        onNewReject(c,o);
    }
    void onCancelRejected(API2::OrderConfirmation& c,
                          API2::COMMON::OrderId* o) override
        { reqQryDebugLog()->saveConfirmation(c); (void)o; }
    void onReplaceRejected(API2::OrderConfirmation& c,
                           API2::COMMON::OrderId* o) override
        { reqQryDebugLog()->saveConfirmation(c); (void)o; }
    void onConfirmed(API2::OrderConfirmation& c,
                     API2::COMMON::OrderId* o) override
        { reqQryDebugLog()->saveConfirmation(c); (void)o; }
    void onReplaced(API2::OrderConfirmation& c,
                    API2::COMMON::OrderId* o) override
        { reqQryDebugLog()->saveConfirmation(c); (void)o; }
    void onCMDModifyStrategy(API2::AbstractUserParams* np) override {
        // Two-stage modify, mirroring SampleClearingAlgo's
        // setInternalParameters(customParams,_modParams) -> _modify ->
        // mapModifiedParameters() exactly:
        //
        //   1. RIGHT NOW, synchronously, while `np` is guaranteed valid: read
        //      every value out of it into each signal block's staging copy
        //      (stageModifiedParams). Never retain `np`/`_up` past this call —
        //      the platform is not guaranteed to keep the modify-params object
        //      alive until the next timer tick, so holding onto the pointer
        //      and dereferencing it later (the previous implementation) risked
        //      a use-after-free that could silently corrupt or simply fail to
        //      apply frontend param changes.
        //   2. On the NEXT timer tick (trading thread): applyStagedParams()
        //      does a cheap struct-copy from the staging copy into the live
        //      Params, so params are never mutated mid-evaluation — same
        //      safety property the deferred design was protecting.
        API2::UserParams* prevUp = _up;
        _up = static_cast<API2::UserParams*>(np);
        for (auto* b : _signals) b->stageModifiedParams(*this);
        _up = prevUp;
        _modify = true;
        reqSendStrategyResponse(
            API2::CONSTANTS::RSP_ResponseType_STRATEGY_RUNNING,
            API2::CONSTANTS::RSP_RiskStatus_SUCCESS,
            API2::CONSTANTS::RSP_StrategyComment_USER_INPUT);
    }
    // ── Exchange session transitions ─────────────────────────────────────────
    // The platform calls this as the NSECM session moves through its phases.
    // Only the CAS (closing auction) transition is acted on: it is the exact
    // moment the closing-auction reference price becomes readable off an
    // instrument's static data, which is what signal/CasIntrinsic.h waits for.
    //
    // A latch, not an event queue: strategies poll casTransitionSeen() on their
    // next tick rather than doing work on this callback. The callback arrives
    // on the platform's thread, and every block in this engine expects to run
    // on the trading thread — the same reason onCMDModifyStrategy stages rather
    // than applies.
    void onCMDSessionUpdate(const API2::DATA_TYPES::CommandCategory &command) override
    {
        switch(command)
        {
            case API2::CONSTANTS::CMD_CommandCategory_NSECM_MARKETSESSION_PREOPEN:
                log("[SB] session: NSECM PREOPEN");
                break;
            case API2::CONSTANTS::CMD_CommandCategory_NSECM_MARKETSESSION_OPEN:
                log("[SB] session: NSECM OPEN");
                break;
            case API2::CONSTANTS::CMD_CommandCategory_NSECM_CAS_TRANSITION:
                _casTransition = true;
                log("[SB] session: NSECM CAS TRANSITION — casReferencePrice is now readable");
                break;
            case API2::CONSTANTS::CMD_CommandCategory_NSECM_CAS_ORDER_COLLECTION:
                _casOrderCollection = true;
                log("[SB] session: NSECM CAS ORDER COLLECTION");
                break;
            default:
                break;
        }
    }

public:
    // Latched at the CAS transition and never cleared — the transition happens
    // once per session, and a strategy that ticks after it must still see it.
    // PUBLIC deliberately: this whole callbacks section is private, but
    // StrategyContext forwards these to the strategy blocks, so they have to be
    // reachable from outside the class.
    bool casTransitionSeen()      const { return _casTransition; }
    bool casOrderCollectionSeen() const { return _casOrderCollection; }

private:
    void onCMDTerminateStartegy() override { setDone(); }
    void onDefaultEvent() override {}

    // Deferred (need StrategyContext)
    void _runSetup();
    StrategyContext& _ctx();
};

// =============================================================================
//  StrategyContext
// =============================================================================
class StrategyContext {
public:
    StrategyContext()=default;
    StrategyContext(StrategyBase* sb,PositionManager* pm,Logger* lg)
        :_sb(sb),_pm(pm),_lg(lg){}

    double      ltp(SIGNED_LONG s)    { return _sb->ltp(s); }
    double      bid(SIGNED_LONG s)    { return _sb->bid(s); }
    double      ask(SIGNED_LONG s)    { return _sb->ask(s); }
    double      mid(SIGNED_LONG s)    { return _sb->mid(s); }
    SIGNED_LONG getLTP(SIGNED_LONG s) { return _sb->getLTP(s); }
    SIGNED_LONG getBid(SIGNED_LONG s) { return _sb->getBid(s); }
    SIGNED_LONG getAsk(SIGNED_LONG s) { return _sb->getAsk(s); }
    // Exchange session latches — see StrategyBase::onCMDSessionUpdate.
    bool casTransitionSeen()      { return _sb->casTransitionSeen(); }
    bool casOrderCollectionSeen() { return _sb->casOrderCollectionSeen(); }

    double spotFromFutures(SIGNED_LONG s){ return _sb->spotFromFutures(s); }
    double spotFromParity(SIGNED_LONG ce,SIGNED_LONG pe,double K,double r,double T)
        { return _sb->spotFromParity(ce,pe,K,r,T); }

    double impliedVol(double px,double S,double K,double T,double r,
                      bool call,double s0=0.20)
        { return _sb->impliedVol(px,S,K,T,r,call,s0); }
    BSMGreeks computeGreeks(double S,double K,double T,double r,double iv,bool call)
        { return _sb->computeGreeks(S,K,T,r,iv,call); }
    PortfolioGreeks netGreeks(const std::vector<OptionLeg>& l)
        { return _sb->netGreeks(l); }

    double      strikeOf(SIGNED_LONG s)           { return _sb->strikeOf(s);    }
    SIGNED_LONG lotSizeOf(SIGNED_LONG s)           { return _sb->lotSizeOf(s);   }
    // For strategies whose real lot size isn't known at wiring time (e.g.
    // per-underlying stock lot sizes, resolved from SymbolStaticData only
    // once onSetup knows the traded symbol) — call this from onSetup once
    // the real value is known, to correct whatever getDriver()'s initial
    // sb->setLotSize(...) registered (0, before onSetup ran).
    void        setLotSize(int sid, int ls)       { _sb->setLotSize(sid, ls);   }
    std::string expOf(SIGNED_LONG s)               { return _sb->expOf(s);       }
    double      dteYearsOf(SIGNED_LONG s)         { return _sb->dteYearsOf(s);  }
    std::string instrumentNameOf(SIGNED_LONG s)   { return _sb->instrumentNameOf(s); }
    std::string symbolNameOf(SIGNED_LONG s)       { return _sb->symbolNameOf(s); }
    std::string optionRightOf(SIGNED_LONG s)      { return _sb->optionRightOf(s); }
    SIGNED_LONG subscribeInstrument(const std::string& s){ return _sb->subscribeInstrument(s); }
    SIGNED_LONG subscribeInstrument(SIGNED_LONG s)       { return _sb->subscribeInstrument(s); }
    std::string optionStr(const std::string& ul,const std::string& exp,double K,bool c)
        { return _sb->optionStr(ul,exp,K,c); }
    std::string futuresStr(const std::string& ul,const std::string& exp)
        { return _sb->futuresStr(ul,exp); }
    void subscribeOptionRange(const std::string& ul,SIGNED_LONG a,
                              double atm,int range,int step,StrategyBase::StrikeCB cb)
        { _sb->subscribeOptionRange(ul,a,atm,range,step,cb); }
    void buildOrderPool(int sid,SIGNED_LONG sym,bool isBuy,int depth=50)
        { _sb->buildOrderPool(sid,sym,isBuy,depth); }
    void buildOrderPoolDay(int sid,SIGNED_LONG sym,bool isBuy,int depth=50)
        { _sb->buildOrderPoolDay(sid,sym,isBuy,depth); }
    void buildOrderPoolMarket(int sid,SIGNED_LONG sym,bool isBuy,int depth=50)
        { _sb->buildOrderPoolMarket(sid,sym,isBuy,depth); }
    void reducePending(int sid,SIGNED_LONG sym,SIGNED_LONG byQty)
        { _sb->reducePending(sid,sym,byQty); }
    void reducePendingResting(int sid,SIGNED_LONG sym,SIGNED_LONG byQty)
        { _sb->reducePendingResting(sid,sym,byQty); }
    void repriceResting(int sid,SIGNED_LONG sym,double newPxRupees)
        { _sb->repriceResting(sid,sym,newPxRupees); }
    void sendAggressive(int sid,SIGNED_LONG sym,bool isBuy,SIGNED_LONG qty,
                        const std::string& tag)
        { _sb->sendAggressive(sid,sym,isBuy,qty,tag); }
    void buildBurstPool(int sid,SIGNED_LONG s1,bool b1,SIGNED_LONG s2,bool b2,int depth=50)
        { _sb->buildBurstPool(sid,s1,b1,s2,b2,depth); }
    void buildBurstPool3(int sid,SIGNED_LONG s1,bool b1,SIGNED_LONG s2,bool b2,
                         SIGNED_LONG s3,bool b3,int depth=50)
        { _sb->buildBurstPool3(sid,s1,b1,s2,b2,s3,b3,depth); }

    Candle lastCandle(SIGNED_LONG s,int p) { return _lg->lastCandle(s,p); }
    bool   candleReady(SIGNED_LONG s,int p){ return _lg->candleReady(s,p); }
    void   setLogFile(const std::string& p){ _sb->setLogFile(p); }

    // Rolling candle history (CandleStore) — see includes/Candle.h.
    size_t candleCount (SIGNED_LONG s,int p)          { return _sb->candleCount(s,p); }
    bool   candlesReady(SIGNED_LONG s,int p,int n=1)  { return _sb->candlesReady(s,p,n); }
    Candle candleLatest(SIGNED_LONG s,int p)          { return _sb->candleLatest(s,p); }
    Candle candleAgo   (SIGNED_LONG s,int p,int n)    { return _sb->candleAgo(s,p,n); }
    std::vector<Candle> candleHistory(SIGNED_LONG s,int p,int n)
        { return _sb->candleHistory(s,p,n); }

    // Order-time snapshot (OrderSnapshot.h) — see the file for full docs.
    void snapshotOrder(int sid, double spot, double delta, double gamma,
                       double theta, double po, const std::string& signalName) {
        _sb->snapshotOrder(sid, spot, delta, gamma, theta, po, signalName);
    }
    const OrderSnapshot& lastOrderSnapshot(int sid) { return _sb->lastOrderSnapshot(sid); }

    void   trackEMA(SIGNED_LONG s,int p,int n) { _sb->trackEMA(s,p,n); }
    void   trackSMA(SIGNED_LONG s,int p,int n) { _sb->trackSMA(s,p,n); }
    void   trackBB (SIGNED_LONG s,int p,int n) { _sb->trackBB(s,p,n);  }
    double ema    (SIGNED_LONG s,int p,int n) const { return _sb->ema(s,p,n);     }
    double sma    (SIGNED_LONG s,int p,int n) const { return _sb->sma(s,p,n);     }
    double bbUpper(SIGNED_LONG s,int p,int n) const { return _sb->bbUpper(s,p,n); }
    double bbLower(SIGNED_LONG s,int p,int n) const { return _sb->bbLower(s,p,n); }
    double bbMid  (SIGNED_LONG s,int p,int n) const { return _sb->bbMid(s,p,n);   }
    bool   indicatorReady(SIGNED_LONG s,int p,int n) const
        { return _sb->indicatorReady(s,p,n); }
    void   warmupIndicators(const std::string& path){ _sb->warmupIndicators(path); }

    // Position — per (strategyId, sym) — no cross-strategy blocking
    SIGNED_LONG netQty(int sid,SIGNED_LONG sym)        { return _pm->netQty(sid,sym);  }
    double avgEntryPx(int sid,SIGNED_LONG sym)         { return _pm->avgEntryPx(sid,sym); }
    // Seed the PositionManager directly from a persisted qty/avgPx, bypassing
    // fill tracking — for restart recovery only (e.g. Skew restoring an
    // overnight position from position.txt). Without this, a fresh process's
    // PositionManager starts every symbol at netQty=0 regardless of what a
    // strategy's own recovery file says, so ctx.positions()/ctx.netQty()
    // would report "flat" even though the real book (and the recovery file)
    // still shows an open position — call this BEFORE any tick can be
    // processed, right after reading the recovery file.
    void injectPosition(int sid,SIGNED_LONG sym,SIGNED_LONG qty,double avgPxRupees)
        { _pm->injectPosition(sid,sym,qty,avgPxRupees); }
    bool hasPending(int sid,SIGNED_LONG sym)            { return _sb->hasPending(sid,sym); }
    bool hasPending(SIGNED_LONG sym)                    { return _sb->hasPending(sym);     }
    bool hasRestingPending(int sid,SIGNED_LONG sym)     { return _sb->hasRestingPending(sid,sym); }
    SIGNED_LONG pendingQty(int sid,SIGNED_LONG sym)     { return _sb->pendingQty(sid,sym); }
    SIGNED_LONG pendingQtyResting(int sid,SIGNED_LONG sym) { return _sb->pendingQtyResting(sid,sym); }
    SIGNED_LONG pendingQtyMarket(int sid,SIGNED_LONG sym)  { return _sb->pendingQtyMarket(sid,sym); }
    bool hasAnyPending(int sid)                          { return _sb->hasAnyPending(sid);  }
    std::vector<Position> positions(int sid)            { return _pm->positions(sid);   }

    int64_t     nowMs()               { return _sb->nowMs(); }
    bool        pastTime(int h,int m) { return _sb->pastTime(h,m); }
    bool        timeReached(int h,int m){ return _sb->timeReached(h,m); }
    double      dteYears(SIGNED_LONG e){ return _sb->dteYears(e); }
    std::string epochToYYYYMMDD(SIGNED_LONG e){ return _sb->epochToYYYYMMDD(e); }

    void log(const std::string& msg) { _sb->log(msg); }
    void displayComment(const std::string& text) { _sb->displayComment(text); }
    bool displayFields(const std::list<std::string>& fields, int rowId = 0)
        { return _sb->displayFields(fields, rowId); }

private:
    StrategyBase*    _sb=nullptr;
    PositionManager* _pm=nullptr;
    Logger*          _lg=nullptr;
};

// =============================================================================
//  Deferred StrategyBase methods
// =============================================================================
inline void StrategyBase::_runSetup() {
    if(_up) _up->getValue("Acc Detail 1",_acc);

    // ── Exchange Algo ID registration ────────────────────────────────────────
    // ONE StrategyBase instance runs whichever strategy build_deploy.py
    // compiled in (GammaShorting V1/V2/V3/.../CAS/Skew — see externalInterface
    // .cpp) — there is no single frontend param name common to all of them to
    // read a symbol from. So registration is done here, at the ENGINE level,
    // off a FIXED reference instrument (current-month NIFTY future) that has
    // nothing to do with whatever the compiled-in strategy actually trades.
    // Every strategy this engine ever runs gets the identical algo ID as a
    // result — nothing strategy-specific needs to call this itself.
    //
    // Runs here (top of _runSetup, i.e. the first timer tick) rather than in
    // the constructor: at construction time drive() has not yet called
    // reqStartAlgo/registerStrategy, and createNewInstrument() is only ever
    // exercised elsewhere in this codebase AFTER that registration (inside a
    // block's onSetup) — calling it any earlier is unverified here.
    //
    // marketId is exchange/segment-level (not contract-specific), so any
    // live NSE F&O instrument works as the reference — it does not need to be
    // (and deliberately isn't) whatever the strategy itself trades.
    //
    // blockName/fileName = "StrategyEngine2" — expects a conf file
    // StrategyEngine2.txt with a section:
    //   [StrategyEngine2]
    //   NSE_ALGO_ID = <your id>
    // (key is exchange-prefixed because useExchName=true). That file does not
    // exist yet — this call will find nothing to register until it's created
    // on the deployment box; wired now so nothing else needs to change once
    // it is.
    try {
        std::string algoIdExp = ExpiryUtil::currentMonthlyExpiryYYYYMMDD();
        auto* algoIdRef = createNewInstrument(
            futuresStr("NIFTY", algoIdExp), true, true, false, false, 5);
        if (algoIdRef) {
            _algoIdSet.insert(algoIdRef->getStaticData()->marketId);
            // readConfForAlgoid("StrategyEngine2", "StrategyEngine2.txt", "_ALGO_ID", true);
            readConfForAlgoid("SAMPLE_BIDDING", "SampleBidding_deba.txt", "_ALGO_ID", true);
            
            log("[SB] algo ID registration attempted (marketId="
                + algoIdRef->getStaticData()->marketId + ")");
        } else {
            log("[SB] WARNING: algo-ID reference instrument unavailable — "
                "algo ID not registered");
        }
    } catch (...) {
        log("[SB] WARNING: algo-ID registration threw — continuing without it");
    }

    // ticks_ CSV file logging DISABLED for now (per request). This is the
    // global per-tick market-data log. With the file never opened, Logger's
    // _enabled stays false, so _writeTick/_writeCandle no-op — but update()
    // still builds candles, so indicators/candles are unaffected. Re-enable
    // by uncommenting the two lines below.
    // auto lf=_log.openDefault("ticks");

    // Init queues
    for(int s:_allSids()) _ensureQueue(s);

    // Crash recovery
    for(int s:_allSids()) _loadPos(s);

    StrategyContext ctx(this,&_pm,&_log);
    for(auto* b:_signals)   b->onSetup(ctx);
    for(auto* b:_hedges)    b->onSetup(ctx);
    for(auto* b:_decisions) b->onSetup(ctx);
    for(auto* b:_exits)     b->onSetup(ctx);

    log("[SB] setup done — sig="+str((int)_signals.size())
        +" hdg="+str((int)_hedges.size())
        +" dec="+str((int)_decisions.size())
        +" ext="+str((int)_exits.size()));
}

inline StrategyContext& StrategyBase::_ctx() {
    static thread_local StrategyContext ctx;
    ctx=StrategyContext(this,&_pm,&_log);
    return ctx;
}

// =============================================================================
//  OrderEngine::place (needs full StrategyBase)
// =============================================================================
inline void OrderEngine::place(const std::vector<OrderReq>& orders,
                                StrategyBase& sb,PositionManager& pm,
                                const std::map<int,int>& ls) {
    if(sb.isDryRun()) return;
                                
    // Helper: resolve qty, direction, pool key for one order
    auto prep=[&](const OrderReq& req, int& lotSz, SIGNED_LONG& qty, bool& isBuy, int& key) {
        lotSz=1; { auto it=ls.find(req.strategyId); if(it!=ls.end()) lotSz=it->second; }
        qty=req.exactQty>0?req.exactQty:(SIGNED_LONG)std::abs(req.lotMultiple)*lotSz;
        isBuy=(req.lotMultiple>0)||(req.exactQty>0&&req.lotMultiple>=0);
        key=req.restingDay  ? StrategyBase::dayPoolKey(req.strategyId,req.symbol,isBuy)
          : req.marketOrder ? StrategyBase::marketPoolKey(req.strategyId,req.symbol,isBuy)
                             : OrderEngine::poolKey(req.strategyId,req.symbol,isBuy);
    };

    // Net position adjustment — DISABLED.
    // These strategies emit orders as position DELTAS (buy/sell N more), not as
    // a target net position: trackTarget entries are already resolved to
    // remaining = target - |net| before we get here, and hedges/squareoffs are
    // the change to apply. The old logic re-interpreted the delta as a target
    // and added |net| whenever the order opposed the current position, which
    // double-counted and ballooned the qty (e.g. a 65-lot hedge buy-back
    // against a 780 short became 845, flipping the leg). Place the qty as-is.
    auto adjustNet=[&](const OrderReq& /*req*/, SIGNED_LONG& /*qty*/, bool /*isBuy*/) {
        return;   // no-op: qty is the delta the strategy asked for
    };

    // Register fill tracking for a placed order
    auto track=[&](OrderHandle h, const OrderReq& req, SIGNED_LONG qty, bool isBuy, int lotSz) {
        pm.registerOrder(h,req.strategyId,req.symbol,isBuy?qty:-qty,lotSz,req.tag);
        _trackPending(h,req.symbol,req.strategyId);
        sb.registerPendingHandle(req.strategyId,h,req.restingDay);
        sb.setRecMeta(h,req.strategyId,req.tag);  // fix _placeOne's hardcoded sid=4/empty tag
    };

    size_t i=0;
    while(i<orders.size()) {
        const OrderReq& r0=orders[i];
        int ls0; SIGNED_LONG q0; bool buy0; int k0;
        prep(r0,ls0,q0,buy0,k0);
        if(q0<=0){++i;continue;}
        // adjustNet(r0,q0,buy0);

        bool done=false;

        // ── Try 3-leg COMBO (true three-leg OrderWrapperAPI — one newOrder call) ─
        // Preferred over the 3-separate-orders sendBurst3 fallback below when a
        // three-leg combo pool has been built for exactly these 3 syms+sides
        // (e.g. Skew's 50CE/W1CE/W2CE entry).
        // if(!done && i+2<orders.size()) {
        //     const OrderReq& r1=orders[i+1];
        //     const OrderReq& r2=orders[i+2];
        //     if(r1.strategyId==r0.strategyId &&
        //        r2.strategyId==r0.strategyId &&
        //        r1.symbol!=r0.symbol &&
        //        r2.symbol!=r0.symbol &&
        //        r2.symbol!=r1.symbol) {
        //         int ls1,ls2; SIGNED_LONG q1,q2; bool buy1,buy2; int k1,k2;
        //         prep(r1,ls1,q1,buy1,k1);
        //         prep(r2,ls2,q2,buy2,k2);
        //         int kCombo3=StrategyBase::burstPoolKey3(r0.strategyId,
        //                       r0.symbol,buy0, r1.symbol,buy1, r2.symbol,buy2);
        //         if(sb.hasBurstPool3(kCombo3) && q1>0 && q2>0) {
        //             // adjustNet(r1,q1,buy1);
        //             // adjustNet(r2,q2,buy2);
        //             SIGNED_LONG p0=sb.resolvePx(r0.symbol,buy0,r0.limitPx);
        //             SIGNED_LONG p1=sb.resolvePx(r1.symbol,buy1,r1.limitPx);
        //             SIGNED_LONG p2=sb.resolvePx(r2.symbol,buy2,r2.limitPx);
        //             auto res=sb.sendCombo3(kCombo3,r0.strategyId,
        //                                    r0.symbol,p0,q0,r0.tag,
        //                                    r1.symbol,p1,q1,r1.tag,
        //                                    r2.symbol,p2,q2,r2.tag);
        //             if(res.ok) {
        //                 track(res.leg1,r0,q0,buy0,ls0);
        //                 track(res.leg2,r1,q1,buy1,ls1);
        //                 track(res.leg3,r2,q2,buy2,ls2);
        //                 i+=3; done=true;
        //             }
        //         }
        //     }
        // }

        // ── Try 3-leg burst ───────────────────────────────────────────────────
        if(!done && i+2<orders.size()) {
            const OrderReq& r1=orders[i+1];
            const OrderReq& r2=orders[i+2];
            // Same strategy, 3 distinct symbols
            if(r1.strategyId==r0.strategyId &&
               r2.strategyId==r0.strategyId &&
               r1.symbol!=r0.symbol &&
               r2.symbol!=r0.symbol &&
               r2.symbol!=r1.symbol) {
                int ls1,ls2; SIGNED_LONG q1,q2; bool buy1,buy2; int k1,k2;
                prep(r1,ls1,q1,buy1,k1);
                prep(r2,ls2,q2,buy2,k2);
                // adjustNet(r1,q1,buy1);
                // adjustNet(r2,q2,buy2);
                if(q1>0&&q2>0) {
                    SIGNED_LONG p0=sb.resolvePx(r0.symbol,buy0,r0.limitPx);
                    SIGNED_LONG p1=sb.resolvePx(r1.symbol,buy1,r1.limitPx);
                    SIGNED_LONG p2=sb.resolvePx(r2.symbol,buy2,r2.limitPx);
                    auto res=sb.sendBurst3(k0,r0.symbol,p0,q0,
                                           k1,r1.symbol,p1,q1,
                                           k2,r2.symbol,p2,q2);
                    if(res.ok) {
                        track(res.leg1,r0,q0,buy0,ls0);
                        track(res.leg2,r1,q1,buy1,ls1);
                        track(res.leg3,r2,q2,buy2,ls2);
                        i+=3; done=true;
                    }
                }
            }
        }

        // ── Try 2-leg COMBO (true two-leg OrderWrapperAPI — one newOrder call) ─
        if(!done && i+1<orders.size()) {
            const OrderReq& r1=orders[i+1];
            if(r1.strategyId==r0.strategyId && r1.symbol!=r0.symbol) {
                int ls1; SIGNED_LONG q1; bool buy1; int k1;
                prep(r1,ls1,q1,buy1,k1);
                int kCombo=StrategyBase::burstPoolKey(r0.strategyId,r0.symbol,buy0,r1.symbol,buy1);
                if(sb.hasBurstPool(kCombo)&&q1>0) {
                    // adjustNet(r1,q1,buy1);
                    SIGNED_LONG p0=sb.resolvePx(r0.symbol,buy0,r0.limitPx);
                    SIGNED_LONG p1=sb.resolvePx(r1.symbol,buy1,r1.limitPx);
                    auto res=sb.sendCombo(kCombo,r0.strategyId,
                                          r0.symbol,p0,q0,r0.tag,
                                          r1.symbol,p1,q1,r1.tag);
                    if(res.ok) {
                        track(res.leg1,r0,q0,buy0,ls0);
                        track(res.leg2,r1,q1,buy1,ls1);
                        i+=2; done=true;
                    }
                }
            }
        }

        // ── Try 2-leg burst (two separate _placeOne calls, fallback) ─────────
        if(!done && i+1<orders.size()) {
            const OrderReq& r1=orders[i+1];
            if(r1.strategyId==r0.strategyId && r1.symbol!=r0.symbol) {
                int ls1; SIGNED_LONG q1; bool buy1; int k1;
                prep(r1,ls1,q1,buy1,k1);
                adjustNet(r1,q1,buy1);
                if(q1>0) {
                    SIGNED_LONG p0=sb.resolvePx(r0.symbol,buy0,r0.limitPx);
                    SIGNED_LONG p1=sb.resolvePx(r1.symbol,buy1,r1.limitPx);
                    sb.log("[sb]: before send burst q0= "+std::to_string(q0)+" p0= "+std::to_string(p0));
                    auto res=sb.sendBurst(k0,r0.symbol,p0,q0,k1,r1.symbol,p1,q1);
                    if(res.ok) {
                        track(res.leg1,r0,q0,buy0,ls0);
                        track(res.leg2,r1,q1,buy1,ls1);
                        i+=2; done=true;
                    }
                }
            }
        }

        // ── Single order ──────────────────────────────────────────────────────
        if(!done) {
            SIGNED_LONG px=sb.resolvePx(r0.symbol,buy0,r0.limitPx);
            OrderHandle h=sb.sendOrder(k0,r0.symbol,px,q0);
            if(h!=INVALID_ORDER_HANDLE) track(h,r0,q0,buy0,ls0);
            ++i;
        }
    }
}

inline void OrderEngine::cancelAll(int sid,StrategyBase& sb) {
    std::vector<OrderHandle> v;
    for(auto&[h,s]:_hToSid) if(s==sid) v.push_back(h);
    for(auto h:v) sb.cancelOrder(h);
}
