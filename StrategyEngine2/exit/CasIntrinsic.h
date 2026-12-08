#pragma once
/**
 * exit/CasIntrinsic.h
 *
 * TRADE LOGGING ONLY. This block emits no exit signals.
 *
 * ── Why there is no automated exit ───────────────────────────────────────────
 * The new frontend exposes three fields — SYMBOL LEG1, SingleOrderLimit,
 * MaximumTradingQty — and none of them describes an exit. There is no exit
 * time, no stop-loss, and no squareoff checkbox to read, so this block has
 * nothing to act on and deliberately invents nothing.
 *
 * That also matches the trade: the position is opened between 15:28 and 15:30,
 * within minutes of the segment closing, so there is no intraday exit window
 * left. The edge is the gap between what was paid and the leg's intrinsic
 * value, and that gap is realised at SETTLEMENT — holding to expiry is how the
 * strategy gets paid, not a failure to exit.
 *
 * ── What that means operationally ────────────────────────────────────────────
 * Positions are carried until they expire. Nothing here will flatten them on a
 * loss, at end of day, or on command. If the leg has to be closed early it must
 * be done manually, or by adding an exit here.
 *
 * ── Adding an exit later ─────────────────────────────────────────────────────
 * The plumbing is already in place — CasIntrinsicDecision::onExecute handles
 * EXIT_EOD / EXIT_STOP_LOSS / EXIT_SIGNAL and will square off the leg, paced
 * SingleOrderLimit lots at a time. All that is missing is something here to
 * emit one, e.g. from onTimer:
 *
 *     return { ExitHelpers::makeExit(CAS_INTRINSIC_ID, SignalType::EXIT_EOD,
 *                                    pnl, "eod", (int)_sig.sliceLots()) };
 *
 * Any threshold it needs (exit time, max loss) has to come from somewhere —
 * either a new frontend field in params_cas.txt, or a constant alongside the
 * others in strategies/CasIntrinsic/frontend_params.h.
 */
#include "../includes/StrategyBase.h"
#include "../includes/IBlock.h"
#include "../includes/PositionLogger.h"
#include "../includes/ExitHelpers.h"
#include "../strategies/CasIntrinsic/frontend_params.h"
#include "../strategies/CasIntrinsic/id.h"
#include "../signal/CasIntrinsic.h"
#include <vector>
#include <utility>
#include <string>
#include <fstream>
#include <cmath>

class CasIntrinsicExit : public IExitBlock {
public:
    explicit CasIntrinsicExit(const CasIntrinsicSignal& sig)
        : _sig(sig) {}

    int  strategyId() const override { return CAS_INTRINSIC_ID; }
    void readParams(StrategyBase&) override {}

    void onSetup(StrategyContext& ctx) override {
        ctx.log("[CAS Exit] logging only — no automated exit. Positions are "
                "held to expiry settlement; close manually if needed.");
    }

    // No exit signals from any path — see the header.
    std::vector<std::pair<Signal,SignalMeta>>
    onTick(SIGNED_LONG, const std::vector<Position>&, StrategyContext&) override
        { return {}; }

    std::vector<std::pair<Signal,SignalMeta>>
    onTimer(const std::vector<Position>&, StrategyContext&) override
        { return {}; }

    // ── onFill: accumulate cash flow, write the trade row ────────────────────
    std::vector<std::pair<Signal,SignalMeta>>
    onFill(const FillInfo& fi, const std::vector<Position>& pos,
           StrategyContext& ctx) override {
        // fillPx is PAISE (see OrderReq.h); positions carry rupees.
        const double px  = (double)fi.fillPx / 100.0;
        const double qty = (double)fi.fillQty;

        // Cumulative cash-flow accounting, same convention as the GammaShorting
        // exit blocks: a buy pays out, a sell takes in. Side is read from the
        // tag rather than the qty, since fillQty is unsigned.
        const bool isBuy = (fi.tag == "arb_buy_ce" || fi.tag == "arb_buy_pe");
        if (isBuy) { _realizedPnl -= px * qty; _buyValue  += px * qty; }
        else       { _realizedPnl += px * qty; _sellValue += px * qty; }

        _ensureCycleLogs(ctx);
        _writeTrade(fi, pos, ctx, px, qty, isBuy);
        return {};
    }

private:
    const CasIntrinsicSignal& _sig;

    double _realizedPnl = 0.0;
    double _buyValue    = 0.0;
    double _sellValue   = 0.0;
    std::ofstream _tradeCsv;

    void _ensureCycleLogs(StrategyContext& ctx) {
        if (_tradeCsv.is_open()) return;
        std::string dir = LogTree::entryDir("CAS");
        if (dir.empty()) {
            ctx.log("[CAS Exit] WARNING: cannot create CAS log dir");
            return;
        }
        _tradeCsv.open(dir + "/trades.csv", std::ios::out | std::ios::trunc);
        if (!_tradeCsv.is_open()) {
            ctx.log("[CAS Exit] WARNING: cannot open " + dir + "/trades.csv");
            return;
        }
        _tradeCsv << "timestamp,strategy,sym,instrument,right,strike,casClose,"
                     "side,qty,price,tag,signal,intrinsicAtEntry,edgeAtEntry,"
                     "realized,unrealized,cost,total,markStale,legs\n";
        _tradeCsv.flush();
        ctx.log("[CAS Exit] trade log -> " + dir + "/trades.csv");
    }

    void _writeTrade(const FillInfo& fi, const std::vector<Position>& pos,
                     StrategyContext& ctx, double px, double qty, bool isBuy) {
        if (!_tradeCsv.is_open()) return;

        // markToLtpFallback=true: this strategy deliberately buys ITM legs,
        // which are the least liquid part of the chain and routinely have no
        // two-sided quote. Dropping an unquoted leg's contribution would badly
        // misstate the total on exactly the leg that carries the position.
        bool markStale = false;
        double total = ExitHelpers::totalPnl(_realizedPnl, _buyValue, _sellValue,
                                             pos, ctx, true, &markStale);

        double unrealized = 0.0;
        for (const auto& p : pos) {
            if (p.netQty == 0) continue;
            double mark = ctx.mid(p.sym);
            if (mark <= 0) mark = ctx.ltp(p.sym);
            if (mark <= 0) continue;
            unrealized += mark * (double)p.netQty;
        }
        // Recovered from the same call rather than recomputed with a second,
        // possibly inconsistent, pass over the book.
        double cost = (_realizedPnl + unrealized) - total;

        // Selection-time intrinsic/edge, if this fill is on the leg the
        // strategy actually chose. Blank otherwise.
        std::string intrinsic, edge;
        if (_sig.chosen().valid() && _sig.chosen().sym == fi.sym) {
            intrinsic = std::to_string(_sig.chosen().intrinsic);
            edge      = std::to_string(_sig.chosen().edge);
        }

        std::string legs;
        for (const auto& p : pos) {
            if (p.netQty == 0) continue;
            if (!legs.empty()) legs += "|";
            legs += StrategyBase::str(p.sym) + ":" + ctx.optionRightOf(p.sym)
                  + "@" + StrategyBase::str(ctx.strikeOf(p.sym))
                  + ":" + StrategyBase::str(p.netQty);
        }

        const OrderSnapshot& snap = ctx.lastOrderSnapshot(CAS_INTRINSIC_ID);

        _tradeCsv << ExitHelpers::wallClockNow() << ",CAS,"
                  << fi.sym << ','
                  << ctx.instrumentNameOf(fi.sym) << ','
                  << ctx.optionRightOf(fi.sym) << ','
                  << ctx.strikeOf(fi.sym) << ','
                  << _sig.casClose() << ','
                  << (isBuy ? "BUY" : "SELL") << ','
                  << qty << ',' << px << ','
                  << fi.tag << ',' << snap.signal << ','
                  << intrinsic << ',' << edge << ','
                  << _realizedPnl << ',' << unrealized << ','
                  << cost << ',' << total << ','
                  << (markStale ? 1 : 0) << ','
                  << legs << '\n';
        _tradeCsv.flush();
    }
};
