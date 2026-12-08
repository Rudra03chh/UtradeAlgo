#pragma once
/**
 * includes/SignalQueue.h
 *
 * Per-strategy persistent priority queue.
 * One signal active at a time. Serial execution.
 *
 * Key properties:
 *  - STATIC  signals: orders frozen at signal time; placed in batches
 *  - DYNAMIC signals: onExecute() called each batch from current PM state
 *  - EXCLUSIVE signals: validator(ctx) checked before execution
 *  - Higher priority preempts between batches (not mid-batch)
 *  - Dedup: one signal of each EXIT type at a time
 */
#include "OrderReq.h"
#include "Signals.h"
#include <vector>
#include <deque>
#include <queue>
#include <set>
#include <map>
#include <cstdint>
#include <optional>
#include <functional>
#include <cstdio>

class StrategyContext;

// ── Signal queue item ─────────────────────────────────────────────────────────
struct SignalQueueItem {
    Signal      signal;
    bool        isStatic    = true;
    bool        isExclusive = false;
    int         batchLots   = 0;

    // Validator: called at execution time with current ctx
    std::function<bool(StrategyContext&)> validator;

    // STATIC: order structure frozen at signal time (price NOT frozen)
    std::deque<OrderReq> frozenOrders;

    // Max-heap: higher priority first; older signal wins at same priority
    bool operator<(const SignalQueueItem& o) const {
        if (signal.priority != o.signal.priority)
            return signal.priority < o.signal.priority;
        return signal.tsMs > o.signal.tsMs;
    }
};

// ── Per-strategy queue ────────────────────────────────────────────────────────
class StrategySignalQueue {
public:
    explicit StrategySignalQueue(int sid=0, int lotSize=1)
        : _sid(sid), _lotSize(lotSize) {}

    // ── Enqueue ───────────────────────────────────────────────────────────────
    void push(SignalQueueItem item) {
        SignalType t = item.signal.type;

        // Dedup EXIT signals: only one of each type in queue + active
        if (item.signal.priority == SIG_PRIORITY_EXIT) {
            if (_enqueuedExitTypes.count(t)) {
                fprintf(stderr,"[SQ sid=%d] dup EXIT %s — dropped\n",
                        _sid, signalName(t));
                return;
            }
            _enqueuedExitTypes.insert(t);
        }

        _pq.push(std::move(item));
        fprintf(stderr,"[SQ sid=%d] queued %s pri=%d pqSize=%zu\n",
                _sid, signalName(t), item.signal.priority, _pq.size());
    }

    // ── State ─────────────────────────────────────────────────────────────────
    bool hasActive()        const { return _active.has_value(); }
    bool hasActiveDynamic() const { return _active.has_value() && !_active->isStatic; }
    bool ordersPending()    const { return !_pendingHandles.empty(); }
    bool empty()            const { return _pq.empty() && !_active.has_value(); }

    // Highest signal priority currently in play — the active signal, or the top
    // of the pending heap, whichever is greater; -1 when the queue is idle.
    // Pure query: unlike advance(), this does NOT pop, activate, validate, or
    // mutate anything.
    //
    // Added for StrategyBase's RMS-reject back-off, which must know whether the
    // work this queue is about to do is an EXIT (never paused — a rejected
    // squareoff has to retry immediately) or an entry/hedge (pausable) WITHOUT
    // advancing the queue to find out. Advancing to inspect and then discarding
    // the result would pop a batch off frozenOrders (see _nextStaticBatch) and
    // silently lose those lots.
    int peekTopPriority() const {
        int p = -1;
        if (_active.has_value()) p = _active->signal.priority;
        if (!_pq.empty() && _pq.top().signal.priority > p)
            p = _pq.top().signal.priority;
        return p;
    }

    // ── Advance output ────────────────────────────────────────────────────────
    enum class AdvanceResult { NONE, STATIC_ORDERS, DYNAMIC_EXEC, DISCARD };

    struct AdvanceOutput {
        AdvanceResult         result      = AdvanceResult::NONE;
        std::vector<OrderReq> orders;        // STATIC: next batch
        Signal                activeSignal;  // DYNAMIC: copy (safe)
        int                   batchLots  = 0;
    };

    // ── Advance: called each tick by StrategyBase ─────────────────────────────
    // ctx needed for exclusive validator
    AdvanceOutput advance(StrategyContext& ctx) {
        // Wait for pending fills
        if (ordersPending()) return {AdvanceResult::NONE};

        // Get next signal (or keep active if not done)
        if (!_active.has_value()) {
            if (_pq.empty()) return {AdvanceResult::NONE};
            _popNext();
        } else {
            // Preempt if higher priority arrived (between batches only)
            if (!_pq.empty() &&
                _pq.top().signal.priority > _active->signal.priority) {
                fprintf(stderr,"[SQ sid=%d] preempt %s → %s\n",
                        _sid, signalName(_active->signal.type),
                        signalName(_pq.top().signal.type));
                // Re-queue current if work remains
                if (!_active->frozenOrders.empty() || !_active->isStatic)
                    _pq.push(*_active);
                _popNext();
            }
        }

        if (!_active.has_value()) return {AdvanceResult::NONE};

        // Exclusive: validate before executing
        if (_active->isExclusive && _active->validator) {
            if (!_active->validator(ctx)) {
                fprintf(stderr,"[SQ sid=%d] exclusive %s → discard\n",
                        _sid, signalName(_active->signal.type));
                _discardActive();
                return {AdvanceResult::DISCARD};
            }
        }

        // DYNAMIC: tell StrategyBase to call onExecute
        if (!_active->isStatic) {
            AdvanceOutput out;
            out.result      = AdvanceResult::DYNAMIC_EXEC;
            out.activeSignal= _active->signal;
            out.batchLots   = _active->batchLots;
            return out;
        }

        // STATIC: return next batch
        if (_active->frozenOrders.empty()) {
            _discardActive();
            return {AdvanceResult::NONE};
        }

        return _nextStaticBatch();
    }

    // ── Handle tracking ───────────────────────────────────────────────────────
    // nowMs/isResting are stamped so a lost/never-confirmed order can be
    // detected later (see staleHandles) without ever mistaking a
    // legitimately-still-resting order (which can sit pending for minutes
    // waiting for the market to cross — e.g. V5's ask-rest entry) for a stuck
    // one.
    void registerPending(OrderHandle h, int64_t nowMs, bool isResting = false) {
        _pendingHandles[h] = {nowMs, isResting};
    }

    // Non-resting (IOC/market) handles still pending after `staleMs` are
    // almost certainly a LOST or dropped confirmation, not a legitimately
    // in-flight order — IOC/market orders resolve (fill or cancel) near-
    // instantly by definition. advance()'s ordersPending() gate freezes the
    // ENTIRE strategy's dynamic-signal execution while ANY handle is pending
    // (by design — batches must not overlap), so one lost confirmation
    // otherwise stalls forever with no self-healing path (observed: a 3-leg
    // IOC entry burst that stalled 3+ minutes until manual squareoff).
    // Pure query — caller (StrategyBase) does the actual cleanup across
    // PositionManager/OrderEngine/this queue together, since this class alone
    // doesn't own those. Resting (DAY) handles are NEVER returned here.
    std::vector<OrderHandle> staleHandles(int64_t nowMs, int64_t staleMs) const {
        std::vector<OrderHandle> stale;
        for (auto& [h, info] : _pendingHandles)
            if (!info.isResting && (nowMs - info.registeredMs) > staleMs)
                stale.push_back(h);
        return stale;
    }

    // Returns true when ALL pending fills received → ready for next batch
    bool onFill(OrderHandle h) {
        _pendingHandles.erase(h);
        bool allDone = _pendingHandles.empty();

        if (allDone && _active.has_value() && _active->isStatic &&
            _active->frozenOrders.empty()) {
            fprintf(stderr,"[SQ sid=%d] static signal %s complete\n",
                    _sid, signalName(_active->signal.type));
            _discardActive();
        }
        return allDone;
    }

    void onCancel(OrderHandle h) {
        _pendingHandles.erase(h);
    }

    // Called after a cancel/reject when ALL pending handles for the active
    // signal have cleared (no fills came back for any of them, or the
    // signal is otherwise abandoned). Unlike onFill(), this does NOT
    // require frozenOrders to be empty — a partially-rejected entry burst
    // must still release the queue, even though some legs never placed.
    // Returns true if the queue is now fully idle (no active, no pending).
    bool discardIfAbandoned() {
        if (!_pendingHandles.empty()) return false;   // still has live orders
        if (_active.has_value()) {
            fprintf(stderr,"[SQ sid=%d] abandoning %s — no pending orders left\n",
                    _sid, signalName(_active->signal.type));
            _discardActive();
        }
        return empty();
    }

    // Called by StrategyBase when DYNAMIC onExecute returns empty (all flat)
    void signalDone() {
        if (_active.has_value()) {
            fprintf(stderr,"[SQ sid=%d] dynamic signal %s done\n",
                    _sid, signalName(_active->signal.type));
            _discardActive();
        }
    }

private:
    struct PendingInfo { int64_t registeredMs = 0; bool isResting = false; };

    int  _sid;
    int  _lotSize;
    std::priority_queue<SignalQueueItem>  _pq;
    std::optional<SignalQueueItem>        _active;
    std::map<OrderHandle, PendingInfo>    _pendingHandles;
    std::set<SignalType>                  _enqueuedExitTypes;

    void _popNext() {
        _active = _pq.top(); _pq.pop();
        fprintf(stderr,"[SQ sid=%d] activated %s pri=%d\n",
                _sid, signalName(_active->signal.type),
                _active->signal.priority);
    }

    void _discardActive() {
        if (!_active.has_value()) return;
        // Remove from exit type set
        if (_active->signal.priority == SIG_PRIORITY_EXIT)
            _enqueuedExitTypes.erase(_active->signal.type);
        _active.reset();
    }

    AdvanceOutput _nextStaticBatch() {
        std::vector<OrderReq> batch;
        int placed  = 0;
        int cap     = _active->batchLots;

        while (!_active->frozenOrders.empty()) {
            auto& req = _active->frozenOrders.front();
            int lots  = (int)(req.exactQty > 0
                ? req.exactQty / _lotSize
                : (SIGNED_LONG)std::abs(req.lotMultiple));
            if (cap > 0 && placed + lots > cap) break;
            batch.push_back(req);
            placed += lots;
            _active->frozenOrders.pop_front();
        }

        if (batch.empty()) {
            _discardActive();
            return {AdvanceResult::NONE};
        }

        AdvanceOutput out;
        out.result = AdvanceResult::STATIC_ORDERS;
        out.orders = std::move(batch);
        return out;
    }
};