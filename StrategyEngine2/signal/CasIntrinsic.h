#pragma once
/**
 * signal/CasIntrinsic.h
 *
 * CAS INTRINSIC-VALUE ARBITRAGE — buy-only, one strike, scaled in.
 *
 * ── The idea ─────────────────────────────────────────────────────────────────
 * An option is never worth less than its intrinsic value: at settlement it pays
 * exactly max(S-K,0) for a call, max(K-S,0) for a put. Once the NIFTY CAS close
 * is known, any leg whose ASK sits below that by more than MIN_EDGE is being
 * handed over below what it must eventually be worth. We buy it.
 *
 * Price diff is always measured against the ASK, because the ask is what we
 * actually pay:
 *
 *      edge = intrinsic(casClose, K) - ask
 *
 * ── Everything is derived from SYMBOL LEG1 ───────────────────────────────────
 * The frontend supplies one instrument. From its own SymbolStaticData we take:
 *      underlying  -> ctx.instrumentNameOf()   e.g. "NIFTY"
 *      expiry      -> ctx.expOf()              the chain to scan
 *      lot size    -> ctx.lotSizeOf()          resolved at setup, not wired
 * Plus SingleOrderLimit (lots per order) and MaximumTradingQty (total lots).
 * Nothing else is configurable — see strategies/CasIntrinsic/frontend_params.h
 * for the fixed policy constants.
 *
 * ── Sequence ─────────────────────────────────────────────────────────────────
 *   1. Every market event is logged (see _logMarketEvent), so the whole session
 *      around the CAS is captured on disk.
 *   2. The exchange announces the closing auction via onCMDSessionUpdate ->
 *      CMD_CommandCategory_NSECM_CAS_TRANSITION, which StrategyBase latches.
 *      That callback is the trigger — no clock guessing, no watching a field
 *      for a change. WINDOW_END is only a give-up bound so a session where CAS
 *      never arrives stops rescanning.
 *   3. On the first tick after the transition, the CAS price is read off the
 *      index instrument's static data (casReferencePrice), frozen in _casClose,
 *      and never re-read. It is retried for a few ticks, since the callback can
 *      land marginally before the price is populated.
 *   4. Scan ATM +/- STRIKES_RANGE x {CE, PE} and pick the SINGLE best edge,
 *      among legs whose ask is at most MAX_OPTION_PRICE. That strike and right
 *      are frozen for the day — selected exactly once.
 *   5. The decision block buys it in batches of SingleOrderLimit lots up to
 *      maxLots, re-checking BOTH the edge and the price ceiling against the
 *      LIVE ask before every batch. The first batch that fails either check
 *      stops the scale-in for good.
 *
 * ── Where the CAS price comes from ───────────────────────────────────────────
 * The index is created BY NAME (CAS::INDEX_INSTRUMENT = "DEFAULT NSECM CNX
 * Nifty") via SGContext::createNewInstrument, and the Instrument* is kept —
 * not just its symbol id — because the price lives on the instrument's static
 * data:
 *
 *      _indexInst->getStaticData()->casReferencePrice     (paise)
 *
 * This is the exchange's own closing-auction reference price for the index,
 * which is exactly what index options settle against. readParams() is handed a
 * StrategyBase&, and StrategyBase derives publicly from API2::SGContext, so the
 * block can call createNewInstrument itself.
 *
 * REQUIRES an SDK that exposes onCMDSessionUpdate, the two NSECM CAS command
 * categories, and SymbolStaticData::casReferencePrice. Those are present in the
 * live headers; a simulator build needs them synced in first.
 *
 * ── Signal type ──────────────────────────────────────────────────────────────
 * Emitted as BUY_SKEW. There is no ENTER_INTRINSIC_ARB in includes/Signals.h
 * and this strategy does not add one. That is safe: StrategyBase dispatches to
 * a decision block by strategyId (_dec(sid)), so CasIntrinsicDecision is the
 * only block that will ever be handed this signal — Skew's decision block,
 * which owns the other meaning of BUY_SKEW, has a different sid and never sees
 * it.
 */
#include "../includes/StrategyBase.h"
#include "../includes/IBlock.h"
#include "../includes/PositionLogger.h"     // LogTree
#include "../strategies/CasIntrinsic/frontend_params.h"
#include "../strategies/CasIntrinsic/id.h"
#include <cmath>
#include <map>
#include <string>
#include <vector>
#include <fstream>
#include <algorithm>
#include <cstdio>
#include <chrono>
#include <ctime>

// The single option leg this strategy commits to for the day.
struct CasArbLeg {
    SIGNED_LONG sym       = 0;
    double      K         = 0.0;
    bool        isCall    = true;
    double      intrinsic = 0.0;   // from the frozen CAS close
    double      ask       = 0.0;   // ask at SELECTION time (not re-used later)
    double      edge      = 0.0;   // intrinsic - ask at selection time
    bool        valid() const { return sym != 0; }
};

class CasIntrinsicSignal : public ISignalBlock {
public:
    CasIntrinsicSignal() = default;
    int strategyId() const override { return CAS_INTRINSIC_ID; }

    // ── readParams ────────────────────────────────────────────────────────────
    void readParams(StrategyBase& sb) override {
        // Kept so onSetup can call createNewInstrument() for the index, and so
        // _closePaise() can reach reqQryUpdateMarketData() for the market-event
        // log. StrategyBase outlives every block it owns, so this cannot dangle.
        _sb = &sb;

        CAS::readParams(sb, _p);
        if (!_p.symbolLeg1)
            sb.failInit("CAS: SYMBOL LEG1 not set");
        if (_p.singleOrderLimit <= 0)
            sb.failInit("CAS: SingleOrderLimit must be > 0 (lots per order)");
        if (_p.maximumTradingQty <= 0)
            sb.failInit("CAS: MaximumTradingQty must be > 0 (total lots)");

        sb.log("[CAS] leg=" + StrategyBase::str(_p.symbolLeg1)
               + " singleOrderLimit=" + StrategyBase::str(_p.singleOrderLimit) + " lots"
               + " maximumTradingQty=" + StrategyBase::str(_p.maximumTradingQty) + " lots"
               + " | trigger=CAS_TRANSITION giveUpAt="
               + StrategyBase::str(CAS::WINDOW_END_HOUR) + ":"
               + StrategyBase::str(CAS::WINDOW_END_MIN)
               + " minEdge=" + StrategyBase::str(CAS::MIN_EDGE)
               + " maxOptionPrice=" + StrategyBase::str(CAS::MAX_OPTION_PRICE)
               + " scan=+/-" + StrategyBase::str(CAS::STRIKES_RANGE));
    }

    // ── onSetup ───────────────────────────────────────────────────────────────
    void onSetup(StrategyContext& ctx) override {
        _openMarketLog(ctx);

        // Everything about WHAT to trade comes off SYMBOL LEG1's static data.
        const std::string underlying = ctx.instrumentNameOf(_p.symbolLeg1);
        const std::string expiry     = ctx.expOf(_p.symbolLeg1);

        // Lot size is resolved here, not wired: getDriver() ran
        // sb->setLotSize(CAS_INTRINSIC_ID, 0) before onSetup could know it.
        // Correct the registration now, exactly as GammaShorting_V5_stocks does.
        _lotSize = ctx.lotSizeOf(_p.symbolLeg1);
        if (_lotSize <= 0) {
            ctx.log("[CAS] FATAL: lotSizeOf(SYMBOL LEG1=" + StrategyBase::str(_p.symbolLeg1)
                    + ") returned " + StrategyBase::str(_lotSize)
                    + " — cannot size orders, strategy will not trade");
            return;
        }
        ctx.setLotSize(CAS_INTRINSIC_ID, (int)_lotSize);

        // MaximumTradingQty is entered in LOTS, same unit as SingleOrderLimit,
        // so the two are directly comparable (e.g. 5 per order, 30 total). No
        // conversion — the scale-in works in lots throughout, and lotSize is
        // only applied when an order's exactQty is finally built.
        _maxLots = _p.maximumTradingQty;

        // ── The index whose CAS reference price drives everything ────────────
        // Created by NAME, and the Instrument* is kept: the CAS price is read
        // off getStaticData()->casReferencePrice, which needs the instrument
        // itself, not just a symbol id. regMktData=true so it also ticks and
        // gives a live spot for the setup-time chain anchor.
        if (_sb) {
            
            _indexInst = _sb->createNewInstrument(CAS::INDEX_INSTRUMENT,
                                                  true, true, false, false, 5);
        }
        if (!_indexInst) {
            ctx.log("[CAS] FATAL: could not create index instrument '"
                    + std::string(CAS::INDEX_INSTRUMENT)
                    + "' — the CAS price cannot be read, no trade will fire");
        } else {
            _spotSym = (SIGNED_LONG)_indexInst->getSymbolId();
            ctx.log("[CAS] index '" + std::string(CAS::INDEX_INSTRUMENT)
                    + "' sym=" + StrategyBase::str(_spotSym));
        }

        // Only ONE strike is ever traded, but which one is not known until the
        // CAS release, so subscribe a wide band around the setup-time ATM.
        double spotNow = _spotSym ? ctx.ltp(_spotSym) : 0.0;
        double anchorK = (spotNow > 0)
            ? std::round(spotNow / CAS::STRIKE_STEP) * CAS::STRIKE_STEP
            : ctx.strikeOf(_p.symbolLeg1);

        ctx.subscribeOptionRange(underlying, _p.symbolLeg1,
            anchorK, CAS::SUBSCRIBE_RANGE, (int)CAS::STRIKE_STEP,
            [this, &ctx](double K, SIGNED_LONG ce, SIGNED_LONG pe) {
                _chain[K] = {ce, pe};
                // BUY pools: the only orders this strategy opens with.
                ctx.buildOrderPool(CAS_INTRINSIC_ID, ce, true);
                ctx.buildOrderPool(CAS_INTRINSIC_ID, pe, true);
                // SELL pools: never used to open — kept so a squareoff is
                // possible if one is ever driven manually.
                ctx.buildOrderPool(CAS_INTRINSIC_ID, ce, false);
                ctx.buildOrderPool(CAS_INTRINSIC_ID, pe, false);
            });

        ctx.log("[CAS] setup: underlying=" + underlying + " expiry=" + expiry
                + " lotSize=" + StrategyBase::str(_lotSize)
                + " maxLots=" + StrategyBase::str(_maxLots)
                + " (" + StrategyBase::str(_maxLots * _lotSize) + " units)"
                + " anchorK=" + StrategyBase::str(anchorK)
                + " subscribed=" + StrategyBase::str((int)_chain.size()) + " strikes"
                + " futSym=" + StrategyBase::str(_spotSym));

        // ── Restart recovery ─────────────────────────────────────────────────
        // PositionManager has persisted positions loaded before signal blocks'
        // onSetup. If anything is already held, today's selection was already
        // made — do not select a second strike.
        for (auto& [K, leg] : _chain) {
            SIGNED_LONG ceQ = leg.ceId ? ctx.netQty(CAS_INTRINSIC_ID, leg.ceId) : 0;
            SIGNED_LONG peQ = leg.peId ? ctx.netQty(CAS_INTRINSIC_ID, leg.peId) : 0;
            if (ceQ == 0 && peQ == 0) continue;
            _fired         = true;
            _chosen.sym    = ceQ != 0 ? leg.ceId : leg.peId;
            _chosen.K      = K;
            _chosen.isCall = (ceQ != 0);
            ctx.log("[CAS] RECOVERED open position at K=" + StrategyBase::str(K)
                    + " " + (_chosen.isCall ? "CE" : "PE")
                    + " — selection suppressed, scale-in resumes from PM qty");
            break;
        }
    }

    // ── onTick ────────────────────────────────────────────────────────────────
    std::vector<std::pair<Signal,SignalMeta>>
    onTick(SIGNED_LONG sym, StrategyContext& ctx) override {
        // (1) Log EVERY market event, before any gate, so the CAS release is on
        // disk whether or not we end up trading.
        _logMarketEvent(ctx, sym);

        // Setup could not resolve a lot size / tradable size.
        if (_lotSize <= 0 || _maxLots <= 0) return {};

        // (1b) Scale-in continuation. Once selected, _fired stays true and no
        // NEW strike is ever chosen — but the scale-in may have been cut short
        // by something transient (no ask at the instant a batch was due).
        // onExecute returning empty ends the signal permanently, so the
        // decision block flags that case and we re-emit the SAME leg here.
        // StrategyBase only calls signal blocks when nothing is pending for
        // this sid, so this cannot race an in-flight batch.
        if (_fired) {
            if (_scalePaused && !_scaleStopped && _chosen.valid()) {
                _scalePaused = false;
                // Bounded: a leg that stays unquoted would otherwise re-emit on
                // every tick for the rest of the session, spamming the log for
                // no benefit.
                if (++_resumes > kMaxResumes) {
                    _scaleStopped = true;
                    ctx.log("[CAS] giving up scale-in after "
                            + StrategyBase::str(kMaxResumes)
                            + " resume attempts — leg stayed unquoted");
                    return {};
                }
                ctx.log("[CAS] resuming scale-in on "
                        + StrategyBase::str(_chosen.sym) + " "
                        + (_chosen.isCall ? "CE" : "PE") + "@"
                        + StrategyBase::str(_chosen.K)
                        + " (attempt " + StrategyBase::str(_resumes) + ")");
                return { _buySignal(ctx, "scale-in resume") };
            }
            return {};
        }

        if (!_indexInst) return {};

        // (2) Give-up bound. The trigger below is event-driven, so this is not
        // a gate on when we may trade — it only stops an endless rescan once
        // the session is over, whether or not CAS ever arrived.
        if (ctx.timeReached(CAS::WINDOW_END_HOUR, CAS::WINDOW_END_MIN)) {
            _fired = true;
            ctx.log(_casClose > 0.0
                ? "[CAS] done for today — CAS price seen but no strike ever qualified"
                : "[CAS] done for today — CAS transition never arrived");
            return {};
        }

        // (3) Wait for the exchange to announce the CAS transition. This is the
        // authoritative trigger — the platform tells us the closing auction has
        // begun, so casReferencePrice is now populated. No clock guessing and no
        // watching a field for a change.
        if (!ctx.casTransitionSeen()) return {};

        // (3) Read the CAS close off the index instrument's static data.
        // Retried each tick: the transition callback can land a moment before
        // the price itself is populated.
        if (_casClose <= 0.0) {
            auto* sd = _indexInst->getStaticData();
            SIGNED_LONG casPaise = sd ? (SIGNED_LONG)sd->casReferencePrice : 0;
            if (casPaise <= 0) {
                if (!_casWaitLogged) {
                    _casWaitLogged = true;
                    ctx.log("[CAS] CAS transition seen — waiting for "
                            "casReferencePrice to populate on "
                            + std::string(CAS::INDEX_INSTRUMENT));
                }
                return {};
            }
            _casClose = casPaise / 100.0;
            _atmK     = std::round(_casClose / CAS::STRIKE_STEP) * CAS::STRIKE_STEP;
            _flushMarketLog();   // the release row must survive a crash
            ctx.log("[CAS] *** CAS PRICE *** casReferencePrice="
                    + StrategyBase::str(_casClose)
                    + " -> atmK=" + StrategyBase::str(_atmK));
        }

        // (4) Select the single best leg. Retried each tick until something
        // clears MIN_EDGE or the window shuts — but once selected, frozen.
        CasArbLeg best = _scanBest(ctx);
        if (!best.valid()) return {};

        _chosen = best;
        _fired  = true;

        char buf[224];
        snprintf(buf, sizeof(buf),
                 "casClose=%.2f atmK=%.0f pick=%s@%.0f ask=%.2f intrinsic=%.2f edge=%.2f",
                 _casClose, _atmK, best.isCall ? "CE" : "PE", best.K,
                 best.ask, best.intrinsic, best.edge);
        ctx.log("[CAS] SELECTED " + std::string(buf)
                + " — scaling to " + StrategyBase::str(_maxLots)
                + " lots in batches of " + StrategyBase::str(_p.singleOrderLimit));

        ctx.snapshotOrder(CAS_INTRINSIC_ID, _casClose, 0.0, 0.0, 0.0, 0.0,
                          "INTRINSIC_ARB");
        return { _buySignal(ctx, buf) };
    }

    // ── Scale-in state, driven by the decision block ─────────────────────────
    // paused  = could not price a batch this instant; re-emit and retry.
    // stopped = a decision about the trade (edge gone, or maxLots reached);
    //           never buy again this session.
    void notifyScalePaused()  { _scalePaused  = true; }
    void notifyScaleStopped() { _scaleStopped = true; _scalePaused = false; }

    // ── Accessors (decision / exit blocks) ───────────────────────────────────
    const CasArbLeg&   chosen()    const { return _chosen;   }
    double             casClose()  const { return _casClose; }
    double             atmK()      const { return _atmK;     }
    SIGNED_LONG        lotSize()   const { return _lotSize;  }
    SIGNED_LONG        maxLots()   const { return _maxLots;  }
    SIGNED_LONG        sliceLots() const { return _p.singleOrderLimit; }
    const CAS::Params& params()    const { return _p; }
    const std::map<double,StrikePair>& chain() const { return _chain; }

    // Intrinsic of the chosen leg against the FROZEN close. The decision block
    // re-derives the edge from this and the live ask on every batch.
    double chosenIntrinsic() const {
        if (!_chosen.valid() || _casClose <= 0.0) return 0.0;
        return _chosen.isCall ? std::max(_casClose - _chosen.K, 0.0)
                              : std::max(_chosen.K - _casClose, 0.0);
    }

private:
    CAS::Params   _p;
    CAS::Params   _stagedP;
    StrategyBase* _sb = nullptr;

    void stageModifiedParams(StrategyBase& sb) override {
        CAS::readParams(sb, _stagedP);
        sb.log("[CAS modify] STAGED singleOrderLimit="
               + StrategyBase::str(_stagedP.singleOrderLimit)
               + " maximumTradingQty="
               + StrategyBase::str(_stagedP.maximumTradingQty));
    }
    void applyStagedParams() override {
        // Only the two size fields are safe to change mid-session. SYMBOL LEG1
        // is deliberately NOT re-applied: the chain, lot size and pools were
        // all built from it at setup, and swapping it underneath them would
        // leave the strategy trading a chain it never subscribed.
        _p.singleOrderLimit  = _stagedP.singleOrderLimit;
        _p.maximumTradingQty = _stagedP.maximumTradingQty;
        _maxLots = _p.maximumTradingQty;   // lots, see onSetup
    }

    std::map<double, StrikePair> _chain;
    CasArbLeg   _chosen;
    SIGNED_LONG _spotSym = 0;
    SIGNED_LONG _lotSize = 0;
    SIGNED_LONG _maxLots = 0;
    double      _casClose = 0.0;
    double      _atmK     = 0.0;
    bool        _fired    = false;
    bool        _scalePaused  = false;   // transient: re-emit and retry
    bool        _scaleStopped = false;   // final: done buying for the session
    int         _resumes      = 0;
    static constexpr int kMaxResumes = 100;
    bool        _atmMissLogged      = false;
    bool        _casWaitLogged      = false;
    // Held (not just the symbol id) because casReferencePrice lives on the
    // instrument's static data. Owned by SGContext, which outlives this block.
    API2::COMMON::Instrument* _indexInst = nullptr;

    std::ofstream _mktLog;
    int           _mktRows = 0;

    // The scale-in signal for the already-chosen leg. Emitted once at selection
    // and again on every resume — identical either way, since the leg is frozen
    // and all the batching logic lives in onExecute().
    //
    // DYNAMIC, not static: onExecute() must re-read the LIVE ask before every
    // batch so the scale-in stops the moment the edge is gone. A static signal
    // would freeze every batch up front and keep buying into a price that had
    // already moved against us.
    std::pair<Signal,SignalMeta> _buySignal(StrategyContext& ctx,
                                            const std::string& why) const {
        Signal sig;
        sig.type       = SignalType::BUY_SKEW;   // see header: dispatched by sid
        sig.strategyId = CAS_INTRINSIC_ID;
        sig.priority   = SIG_PRIORITY_ENTRY;
        sig.tsMs       = ctx.nowMs();
        sig.value      = _chosen.edge;
        sig.spot       = _casClose;
        sig.K          = _chosen.K;
        sig.sym        = _chosen.sym;
        sig.reason     = why;
        return { sig, dynamicMeta((int)_p.singleOrderLimit) };
    }

    // ── The real exchange close, in paise ────────────────────────────────────
    // Reads MktData::getClosePrice() straight off the SDK context. Mirrors the
    // shape of StrategyBase::getLTP; 0 if the symbol has no market data yet.
    SIGNED_LONG _closePaise(SIGNED_LONG sym) const {
        if (!_sb || !sym) return 0;
        auto* md = _sb->reqQryUpdateMarketData((UNSIGNED_LONG)sym);
        return md ? (SIGNED_LONG)md->getClosePrice() : 0;
    }

    // ── Market-event log ─────────────────────────────────────────────────────
    void _openMarketLog(StrategyContext& ctx) {
        if (!CAS::LOG_MARKET_EVENTS) return;
        std::string dir = LogTree::entryDir("CAS_MKT");
        if (dir.empty()) {
            ctx.log("[CAS] WARNING: cannot create market-event log dir");
            return;
        }
        _mktLog.open(dir + "/market_events.csv", std::ios::out | std::ios::trunc);
        if (!_mktLog.is_open()) {
            ctx.log("[CAS] WARNING: cannot open " + dir + "/market_events.csv");
            return;
        }
        _mktLog << "timestamp,sym,isRef,ltp,bid,ask,closePrice,casSeen\n";
        _mktLog.flush();
        ctx.log("[CAS] market events -> " + dir + "/market_events.csv");
    }

    // One row per market event, for EVERY ticked symbol. closePrice is the
    // field the CAS release lands in, so the exact tick it changed on is
    // recoverable from this file afterwards.
    void _logMarketEvent(StrategyContext& ctx, SIGNED_LONG sym) {
        if (!_mktLog.is_open()) return;
        _mktLog << _wallClock() << ',' << sym << ','
                << (sym == _spotSym ? 1 : 0) << ','
                << ctx.ltp(sym) << ',' << ctx.bid(sym) << ',' << ctx.ask(sym) << ','
                << (_closePaise(sym) / 100.0) << ','
                << (_casClose > 0.0 ? 1 : 0) << '\n';
        // Batched flush: at full tick rate across a subscribed chain this file
        // grows fast, and flushing every row would put disk I/O in the market
        // data path. The CAS release itself is flushed explicitly the moment it
        // is detected (see onTick), so the row that matters is never lost.
        if (++_mktRows % 200 == 0) _mktLog.flush();
    }
    void _flushMarketLog() { if (_mktLog.is_open()) _mktLog.flush(); }

    static std::string _wallClock() {
        using namespace std::chrono;
        auto now  = system_clock::now();
        auto ms   = duration_cast<milliseconds>(now.time_since_epoch()).count() % 1000;
        time_t tt = system_clock::to_time_t(now);
        struct tm lt;
        localtime_r(&tt, &lt);
        char buf[20];
        snprintf(buf, sizeof(buf), "%02d:%02d:%02d.%03d",
                 lt.tm_hour, lt.tm_min, lt.tm_sec, (int)ms);
        return buf;
    }

    // ── Selection ────────────────────────────────────────────────────────────
    // Scan ATM +/- STRIKES_RANGE x {CE,PE} and return the single largest edge
    // above MIN_EDGE. An invalid (sym==0) leg means nothing qualified.
    CasArbLeg _scanBest(StrategyContext& ctx) {
        CasArbLeg best;
        int missing = 0;

        for (int i = -CAS::STRIKES_RANGE; i <= CAS::STRIKES_RANGE; ++i) {
            const double K = _atmK + i * CAS::STRIKE_STEP;
            auto it = _chain.find(K);
            if (it == _chain.end() || !it->second.valid()) { ++missing; continue; }

            // CE intrinsic is non-zero only below the close, PE only above it —
            // so each strike contributes at most one candidate in practice.
            _consider(ctx, it->second.ceId, K, true,
                      std::max(_casClose - K, 0.0), best);
            _consider(ctx, it->second.peId, K, false,
                      std::max(K - _casClose, 0.0), best);
        }

        if (missing > 0 && !_atmMissLogged) {
            _atmMissLogged = true;
            ctx.log("[CAS] " + StrategyBase::str(missing) + " of "
                    + StrategyBase::str(2*CAS::STRIKES_RANGE + 1)
                    + " strikes around atmK=" + StrategyBase::str(_atmK)
                    + " are outside the subscribed chain — raise SUBSCRIBE_RANGE");
        }
        return best;
    }

    // Keep `best` if this leg beats it. Buying at the ask is the whole premise,
    // so the ask is what the edge is measured against.
    void _consider(StrategyContext& ctx, SIGNED_LONG sym, double K, bool isCall,
                   double intrinsic, CasArbLeg& best) const {
        if (!sym || intrinsic <= 0.0) return;          // OTM: nothing to beat
        double ask = ctx.ask(sym);
        if (ask <= 0.0) return;                        // no offer to lift
        if (ask > CAS::MAX_OPTION_PRICE) return;       // too expensive per lot
        double edge = intrinsic - ask;
        if (edge <= CAS::MIN_EDGE) return;
        if (best.valid() && edge <= best.edge) return;
        best = {sym, K, isCall, intrinsic, ask, edge};
    }
};
