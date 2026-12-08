// // // #pragma once
// // // /**
// // //  * includes/PositionManager.h
// // //  * Tracks fills → maintains net position per (strategyId, symbol).
// // //  * Generates square-off orders on exit. Quant never calls directly.
// // //  */
// // // #include "OrderReq.h"
// // // #include <map>
// // // #include <unordered_map>
// // // #include <vector>
// // // #include <cmath>

// // // class PositionManager {
// // // public:
// // //     // Get pending handles for a specific (strategyId, symbol) pair
// // //     std::vector<OrderHandle> pendingHandlesForSym(int sid, SIGNED_LONG sym) const {
// // //         std::vector<OrderHandle> res;
// // //         for (auto& [h, r] : _orders)
// // //             if (r.strategyId == sid && r.sym == sym)
// // //                 res.push_back(h);
// // //         return res;
// // //     }
// // //     // Called by OrderEngine when an order is placed
// // //     void registerOrder(OrderHandle h, int strategyId, SIGNED_LONG sym,
// // //                        SIGNED_LONG signedQty,  // + buy, - sell
// // //                        int lotSize, const std::string& tag) {
// // //         _orders[h] = { strategyId, sym, signedQty, 0, lotSize, tag };
// // //         _pending[sym] += std::abs(signedQty);
// // //     }

// // //     // Full fill: update position, remove order record
// // //     void onFill(OrderHandle h, SIGNED_LONG px, SIGNED_LONG qty) {
// // //         auto it = _orders.find(h);
// // //         if (it == _orders.end()) return;
// // //         Rec& r = it->second;
// // //         r.filled += qty;
// // //         _applyFill(r, px, qty);
// // //         _reducePending(r.sym, qty);
// // //         _orders.erase(it);
// // //     }

// // //     // Partial fill: update position, keep order record live
// // //     void onPartial(OrderHandle h, SIGNED_LONG px, SIGNED_LONG qty) {
// // //         auto it = _orders.find(h);
// // //         if (it == _orders.end()) return;
// // //         Rec& r = it->second;
// // //         r.filled += qty;
// // //         _applyFill(r, px, qty);
// // //         // DO NOT reduce pending — order still live
// // //     }

// // //     // Cancel / reject: release pending, remove record
// // //     void onCancel(OrderHandle h) {
// // //         auto it = _orders.find(h);
// // //         if (it == _orders.end()) return;
// // //         Rec& r = it->second;
// // //         SIGNED_LONG rem = std::abs(r.signedQty) - r.filled;
// // //         if (rem > 0) _reducePending(r.sym, rem);
// // //         _orders.erase(it);
// // //     }

// // //     // Queries
// // //     SIGNED_LONG netQty(int sid, SIGNED_LONG sym) const {
// // //         auto it  = _pos.find(sid);   if (it  == _pos.end())  return 0;
// // //         auto it2 = it->second.find(sym); if (it2 == it->second.end()) return 0;
// // //         return it2->second.netQty;
// // //     }

// // //     double avgEntryPx(int sid, SIGNED_LONG sym) const {
// // //         auto it  = _pos.find(sid);   if (it  == _pos.end())  return 0.0;
// // //         auto it2 = it->second.find(sym); if (it2 == it->second.end()) return 0.0;
// // //         return it2->second.avgPx;
// // //     }

// // //     bool hasPending(SIGNED_LONG sym) const {
// // //         auto it = _pending.find(sym);
// // //         return it != _pending.end() && it->second > 0;
// // //     }

// // //     std::vector<Position> positions(int sid) const {
// // //         std::vector<Position> res;
// // //         auto it = _pos.find(sid);
// // //         if (it == _pos.end()) return res;
// // //         for (auto& [sym, pe] : it->second) {
// // //             if (pe.netQty == 0) continue;
// // //             res.push_back({sym, pe.netQty, pe.avgPx, _getPending(sym)});
// // //         }
// // //         return res;
// // //     }

// // //     std::vector<OrderHandle> pendingHandles(int sid) const {
// // //         std::vector<OrderHandle> res;
// // //         for (auto& [h, r] : _orders)
// // //             if (r.strategyId == sid) res.push_back(h);
// // //         return res;
// // //     }

// // //     // Generate orders to flatten all open positions for a strategy
// // //     std::vector<OrderReq> squareOff(int sid) const {
// // //         std::vector<OrderReq> res;
// // //         auto it = _pos.find(sid);
// // //         if (it == _pos.end()) return res;
// // //         for (auto& [sym, pe] : it->second) {
// // //             if (pe.netQty == 0) continue;
// // //             OrderReq req;
// // //             req.strategyId  = sid;
// // //             req.symbol      = sym;
// // //             req.lotMultiple = (pe.netQty > 0) ? -1 : +1;
// // //             req.exactQty    = std::abs(pe.netQty);  // exact, not lotMultiple*lotSize
// // //             req.limitPx     = 0;                     // auto price
// // //             req.waitForFill = false;                  // never wait on exit
// // //             req.tag         = "squareoff";
// // //             res.push_back(req);
// // //         }
// // //         return res;
// // //     }

// // // private:
// // //     struct PosEntry { SIGNED_LONG netQty=0; double avgPx=0.0; };

// // //     struct Rec {
// // //         int         strategyId;
// // //         SIGNED_LONG sym;
// // //         SIGNED_LONG signedQty;   // + buy, - sell
// // //         SIGNED_LONG filled = 0;
// // //         int         lotSize;
// // //         std::string tag;
// // //     };

// // //     std::map<int, std::map<SIGNED_LONG, PosEntry>>  _pos;
// // //     std::unordered_map<OrderHandle, Rec>             _orders;
// // //     std::map<SIGNED_LONG, SIGNED_LONG>               _pending; // sym → abs pending qty

// // //     void _applyFill(const Rec& r, SIGNED_LONG px, SIGNED_LONG qty) {
// // //         PosEntry& pe = _pos[r.strategyId][r.sym];
// // //         double pxR   = px / 100.0;
// // //         bool   isBuy = (r.signedQty > 0);

// // //         if (isBuy) {
// // //             if (pe.netQty >= 0)
// // //                 pe.avgPx = (pe.avgPx * pe.netQty + pxR * qty) / (pe.netQty + qty);
// // //             pe.netQty += qty;
// // //         } else {
// // //             if (pe.netQty <= 0) {
// // //                 double absQ = (double)(-pe.netQty);
// // //                 pe.avgPx = (pe.avgPx * absQ + pxR * qty) / (absQ + qty);
// // //             }
// // //             pe.netQty -= qty;
// // //         }
// // //         if (pe.netQty == 0) pe.avgPx = 0.0;
// // //     }

// // //     void _reducePending(SIGNED_LONG sym, SIGNED_LONG qty) {
// // //         _pending[sym] -= qty;
// // //         if (_pending[sym] <= 0) _pending.erase(sym);
// // //     }

// // //     SIGNED_LONG _getPending(SIGNED_LONG sym) const {
// // //         auto it = _pending.find(sym);
// // //         return it != _pending.end() ? it->second : 0;
// // //     }
// // // };

// // #pragma once
// // /**
// //  * includes/PositionManager.h
// //  * Tracks fills → maintains net position per (strategyId, symbol).
// //  * Generates square-off orders on exit. Quant never calls directly.
// //  */
// // #include "OrderReq.h"
// // #include <map>
// // #include <unordered_map>
// // #include <vector>
// // #include <cmath>

// // class PositionManager {
// // public:

// //     // Called by OrderEngine when an order is placed
// //     void registerOrder(OrderHandle h, int strategyId, SIGNED_LONG sym,
// //                        SIGNED_LONG signedQty,  // + buy, - sell
// //                        int lotSize, const std::string& tag) {
// //         _orders[h] = { strategyId, sym, signedQty, 0, lotSize, tag };
// //         _pending[sym] += std::abs(signedQty);
// //     }

// //     // Full fill: update position, remove order record
// //     void onFill(OrderHandle h, SIGNED_LONG px, SIGNED_LONG qty) {
// //         auto it = _orders.find(h);
// //         if (it == _orders.end()) return;
// //         Rec& r = it->second;
// //         r.filled += qty;
// //         _applyFill(r, px, qty);
// //         _reducePending(r.sym, qty);
// //         _orders.erase(it);
// //     }

// //     // Partial fill: update position, keep order record live
// //     void onPartial(OrderHandle h, SIGNED_LONG px, SIGNED_LONG qty) {
// //         auto it = _orders.find(h);
// //         if (it == _orders.end()) return;
// //         Rec& r = it->second;
// //         r.filled += qty;
// //         _applyFill(r, px, qty);
// //         // DO NOT reduce pending — order still live
// //     }

// //     // Cancel / reject: release pending, remove record
// //     void onCancel(OrderHandle h) {
// //         auto it = _orders.find(h);
// //         if (it == _orders.end()) return;
// //         Rec& r = it->second;
// //         SIGNED_LONG rem = std::abs(r.signedQty) - r.filled;
// //         if (rem > 0) _reducePending(r.sym, rem);
// //         _orders.erase(it);
// //     }

// //     // Queries
// //     SIGNED_LONG netQty(int sid, SIGNED_LONG sym) const {
// //         auto it  = _pos.find(sid);   if (it  == _pos.end())  return 0;
// //         auto it2 = it->second.find(sym); if (it2 == it->second.end()) return 0;
// //         return it2->second.netQty;
// //     }

// //     double avgEntryPx(int sid, SIGNED_LONG sym) const {
// //         auto it  = _pos.find(sid);   if (it  == _pos.end())  return 0.0;
// //         auto it2 = it->second.find(sym); if (it2 == it->second.end()) return 0.0;
// //         return it2->second.avgPx;
// //     }

// //     bool hasPending(SIGNED_LONG sym) const {
// //         auto it = _pending.find(sym);
// //         return it != _pending.end() && it->second > 0;
// //     }

// //     std::vector<Position> positions(int sid) const {
// //         std::vector<Position> res;
// //         auto it = _pos.find(sid);
// //         if (it == _pos.end()) return res;
// //         for (auto& [sym, pe] : it->second) {
// //             if (pe.netQty == 0) continue;
// //             res.push_back({sym, pe.netQty, pe.avgPx, _getPending(sym)});
// //         }
// //         return res;
// //     }

// //     std::vector<OrderHandle> pendingHandles(int sid) const {
// //         std::vector<OrderHandle> res;
// //         for (auto& [h, r] : _orders)
// //             if (r.strategyId == sid) res.push_back(h);
// //         return res;
// //     }

// //     // Pending handles for a specific (strategyId, symbol) pair
// //     // Used by OrderEngine for net position adjustment
// //     std::vector<OrderHandle> pendingHandlesForSym(int sid, SIGNED_LONG sym) const {
// //         std::vector<OrderHandle> res;
// //         for (auto& [h, r] : _orders)
// //             if (r.strategyId == sid && r.sym == sym) res.push_back(h);
// //         return res;
// //     }

// //     // Generate orders to flatten all open positions for a strategy
// //     std::vector<OrderReq> squareOff(int sid) const {
// //         std::vector<OrderReq> res;
// //         auto it = _pos.find(sid);
// //         if (it == _pos.end()) return res;
// //         for (auto& [sym, pe] : it->second) {
// //             if (pe.netQty == 0) continue;
// //             OrderReq req;
// //             req.strategyId  = sid;
// //             req.symbol      = sym;
// //             req.lotMultiple = (pe.netQty > 0) ? -1 : +1;
// //             req.exactQty    = std::abs(pe.netQty);  // exact, not lotMultiple*lotSize
// //             req.limitPx     = 0;                     // auto price
// //             req.waitForFill = false;                  // never wait on exit
// //             req.tag         = "squareoff";
// //             req.priority    = PRIORITY_EXIT;             // exit orders have highest priority
// //             res.push_back(req);
// //         }
// //         return res;
// //     }

// // private:
// //     struct PosEntry { SIGNED_LONG netQty=0; double avgPx=0.0; };

// //     struct Rec { //rec per strategy
// //         int         strategyId;
// //         SIGNED_LONG sym;
// //         SIGNED_LONG signedQty;   // + buy, - sell
// //         SIGNED_LONG filled = 0;
// //         int         lotSize;
// //         std::string tag;
// //     };

// //     std::map<int, std::map<SIGNED_LONG, PosEntry>>  _pos;
// //     std::unordered_map<OrderHandle, Rec>             _orders;
// //     std::map<SIGNED_LONG, SIGNED_LONG>               _pending; // sym → abs pending qty

// //     void _applyFill(const Rec& r, SIGNED_LONG px, SIGNED_LONG qty) {
// //         PosEntry& pe = _pos[r.strategyId][r.sym];
// //         double pxR   = px / 100.0;
// //         bool   isBuy = (r.signedQty > 0);

// //         if (isBuy) {
// //             if (pe.netQty >= 0)
// //                 pe.avgPx = (pe.avgPx * pe.netQty + pxR * qty) / (pe.netQty + qty);
// //             pe.netQty += qty;
// //         } else {
// //             if (pe.netQty <= 0) {
// //                 double absQ = (double)(-pe.netQty);
// //                 pe.avgPx = (pe.avgPx * absQ + pxR * qty) / (absQ + qty);
// //             }
// //             pe.netQty -= qty;
// //         }
// //         if (pe.netQty == 0) pe.avgPx = 0.0;
// //     }

// //     void _reducePending(SIGNED_LONG sym, SIGNED_LONG qty) {
// //         _pending[sym] -= qty;
// //         if (_pending[sym] <= 0) _pending.erase(sym);
// //     }

// //     SIGNED_LONG _getPending(SIGNED_LONG sym) const {
// //         auto it = _pending.find(sym);
// //         return it != _pending.end() ? it->second : 0;
// //     }
// // };


// #pragma once
// #include <chrono>
// #include <sstream>
// #include <fstream>
// #include <iomanip>
// /**
//  * includes/PositionManager.h
//  * Tracks fills → maintains net position per (strategyId, symbol).
//  * Generates square-off orders on exit. Quant never calls directly.
//  */
// #include "OrderReq.h"
// #include <map>
// #include <unordered_map>
// #include <vector>
// #include <cmath>

// class PositionManager {
// public:

//     // Called by OrderEngine when an order is placed
//     void registerOrder(OrderHandle h, int strategyId, SIGNED_LONG sym,
//                        SIGNED_LONG signedQty,  // + buy, - sell
//                        int lotSize, const std::string& tag) {
//         _orders[h] = { strategyId, sym, signedQty, 0, lotSize, tag };
//         _pending[sym] += std::abs(signedQty);
//     }

//     // Full fill: update position, remove order record
//     void onFill(OrderHandle h, SIGNED_LONG px, SIGNED_LONG qty) {
//         auto it = _orders.find(h);
//         if (it == _orders.end()) return;
//         Rec& r = it->second;
//         r.filled += qty;
//         _applyFill(r, px, qty);
//         _reducePending(r.sym, qty);
//         _orders.erase(it);
//     }

//     // Partial fill: update position, keep order record live
//     void onPartial(OrderHandle h, SIGNED_LONG px, SIGNED_LONG qty) {
//         auto it = _orders.find(h);
//         if (it == _orders.end()) return;
//         Rec& r = it->second;
//         r.filled += qty;
//         _applyFill(r, px, qty);
//         // DO NOT reduce pending — order still live
//     }

//     // Cancel / reject: release pending, remove record
//     void onCancel(OrderHandle h) {
//         auto it = _orders.find(h);
//         if (it == _orders.end()) return;
//         Rec& r = it->second;
//         SIGNED_LONG rem = std::abs(r.signedQty) - r.filled;
//         if (rem > 0) _reducePending(r.sym, rem);
//         _orders.erase(it);
//     }

//     // Queries
//     SIGNED_LONG netQty(int sid, SIGNED_LONG sym) const {
//         auto it  = _pos.find(sid);   if (it  == _pos.end())  return 0;
//         auto it2 = it->second.find(sym); if (it2 == it->second.end()) return 0;
//         return it2->second.netQty;
//     }

//     double avgEntryPx(int sid, SIGNED_LONG sym) const {
//         auto it  = _pos.find(sid);   if (it  == _pos.end())  return 0.0;
//         auto it2 = it->second.find(sym); if (it2 == it->second.end()) return 0.0;
//         return it2->second.avgPx;
//     }

//     // Global: any pending order on this symbol (any strategy)
//     bool hasPending(SIGNED_LONG sym) const {
//         auto it = _pending.find(sym);
//         return it != _pending.end() && it->second > 0;
//     }

//     // Per-strategy per-symbol: avoids cross-strategy blocking
//     bool hasPending(int strategyId, SIGNED_LONG sym) const {
//         for (auto& [h, r] : _orders)
//             if (r.strategyId == strategyId && r.sym == sym) return true;
//         return false;
//     }

//     std::vector<Position> positions(int sid) const {
//         std::vector<Position> res;
//         auto it = _pos.find(sid);
//         if (it == _pos.end()) return res;
//         for (auto& [sym, pe] : it->second) {
//             if (pe.netQty == 0) continue;
//             res.push_back({sym, pe.netQty, pe.avgPx, _getPending(sym)});
//         }
//         return res;
//     }

//     std::vector<OrderHandle> pendingHandles(int sid) const {
//         std::vector<OrderHandle> res;
//         for (auto& [h, r] : _orders)
//             if (r.strategyId == sid) res.push_back(h);
//         return res;
//     }

//     // Pending handles for a specific (strategyId, symbol) pair
//     // Used by OrderEngine for net position adjustment
//     std::vector<OrderHandle> pendingHandlesForSym(int sid, SIGNED_LONG sym) const {
//         std::vector<OrderHandle> res;
//         for (auto& [h, r] : _orders)
//             if (r.strategyId == sid && r.sym == sym) res.push_back(h);
//         return res;
//     }

//     // Generate orders to flatten all open positions for a strategy
//     std::vector<OrderReq> squareOff(int sid) const {
//         std::vector<OrderReq> res;
//         auto it = _pos.find(sid);
//         if (it == _pos.end()) return res;
//         for (auto& [sym, pe] : it->second) {
//             if (pe.netQty == 0) continue;
//             OrderReq req;
//             req.strategyId  = sid;
//             req.symbol      = sym;
//             req.lotMultiple = (pe.netQty > 0) ? -1 : +1;
//             req.exactQty    = std::abs(pe.netQty);  // exact, not lotMultiple*lotSize
//             req.limitPx     = 0;                     // auto price
//             req.waitForFill = false;                  // never wait on exit
//             req.tag         = "squareoff";
//             res.push_back(req);
//         }
//         return res;
//     }

// private:
//     struct PosEntry { SIGNED_LONG netQty=0; double avgPx=0.0; };

//     struct Rec {
//         int         strategyId;
//         SIGNED_LONG sym;
//         SIGNED_LONG signedQty;   // + buy, - sell
//         SIGNED_LONG filled = 0;
//         int         lotSize;
//         std::string tag;
//     };

//     std::map<int, std::map<SIGNED_LONG, PosEntry>>  _pos;
//     std::unordered_map<OrderHandle, Rec>             _orders;
//     std::map<SIGNED_LONG, SIGNED_LONG>               _pending; // sym → abs pending qty

//     void _applyFill(const Rec& r, SIGNED_LONG px, SIGNED_LONG qty) {
//         PosEntry& pe = _pos[r.strategyId][r.sym];
//         double pxR   = px / 100.0;
//         bool   isBuy = (r.signedQty > 0);

//         if (isBuy) {
//             if (pe.netQty >= 0)
//                 pe.avgPx = (pe.avgPx * pe.netQty + pxR * qty) / (pe.netQty + qty);
//             pe.netQty += qty;
//         } else {
//             if (pe.netQty <= 0) {
//                 double absQ = (double)(-pe.netQty);
//                 pe.avgPx = (pe.avgPx * absQ + pxR * qty) / (absQ + qty);
//             }
//             pe.netQty -= qty;
//         }
//         if (pe.netQty == 0) pe.avgPx = 0.0;
//     }

//     void _reducePending(SIGNED_LONG sym, SIGNED_LONG qty) {
//         _pending[sym] -= qty;
//         if (_pending[sym] <= 0) _pending.erase(sym);
//     }

//     SIGNED_LONG _getPending(SIGNED_LONG sym) const {
//         auto it = _pending.find(sym);
//         return it != _pending.end() ? it->second : 0;
//     }
// };

//     // =========================================================================
//     //  PERSISTENCE
//     //
//     //  Single file, one row per (strategyId, sym).
//     //  File: positions.csv  (path set by caller)
//     //
//     //  Format:
//     //    strategyId,sym,netQty,avgPxRupees,lastFillTs
//     //    1,168557,-65,296.000000,1749711380000
//     //    1,168558,-65,278.750000,1749711381000
//     //    3,168779,50,450.000000,1749711390000
//     //
//     //  Written: after every fill (all strategies in one write)
//     //  Read:    on startup in _runSetup()
//     //  Deleted: on clean exit (setDone)
//     // =========================================================================

//     // Entry returned from loadAll()
//     struct PersistedPos {
//         int         strategyId;
//         SIGNED_LONG sym;
//         SIGNED_LONG netQty;
//         double      avgPxRupees;
//         int64_t     lastFillTs;
//     };

//     // Direct inject — write straight into _pos map, bypassing fill tracking.
//     // Called on startup to restore a crashed position.
//     void injectPosition(int sid, SIGNED_LONG sym,
//                         SIGNED_LONG netQty, double avgPxRupees) {
//         _pos[sid][sym].netQty = netQty;
//         _pos[sid][sym].avgPx  = avgPxRupees;
//     }

//     // Persist ALL strategies, ALL symbols to one file.
//     // Overwrites completely on each call.
//     void persistAll(const std::string& path) {
//         std::ofstream f(path, std::ios::trunc);
//         if (!f.is_open()) {
//             fprintf(stderr, "[PM] cannot write %s\n", path.c_str());
//             return;
//         }
//         f << "strategyId,sym,netQty,avgPxRupees,lastFillTs\n";

//         int64_t nowMs = std::chrono::duration_cast<std::chrono::milliseconds>(
//             std::chrono::steady_clock::now().time_since_epoch()).count();

//         for (auto& [sid, syms] : _pos) {
//             for (auto& [sym, pe] : syms) {
//                 if (pe.netQty == 0) continue;
//                 f << sid << ","
//                   << sym << ","
//                   << pe.netQty << ","
//                   << std::fixed << std::setprecision(6) << pe.avgPx << ","
//                   << nowMs << "\n";
//             }
//         }
//         f.flush();
//     }

//     // Load all (strategyId, sym) positions from the file.
//     // Returns empty vector if file does not exist (clean start).
//     static std::vector<PersistedPos> loadAll(const std::string& path) {
//         std::vector<PersistedPos> out;
//         std::ifstream f(path);
//         if (!f.is_open()) return out;

//         std::string line;
//         std::getline(f, line);   // skip header

//         while (std::getline(f, line)) {
//             if (line.empty() || line[0]=='#') continue;
//             std::istringstream ss(line);
//             std::string sid, sym, qty, px, ts;
//             std::getline(ss, sid, ',');
//             std::getline(ss, sym, ',');
//             std::getline(ss, qty, ',');
//             std::getline(ss, px,  ',');
//             std::getline(ss, ts,  ',');
//             if (sid.empty()||sym.empty()||qty.empty()||px.empty()) continue;
//             PersistedPos p;
//             p.strategyId  = std::stoi(sid);
//             p.sym         = std::stoll(sym);
//             p.netQty      = std::stoll(qty);
//             p.avgPxRupees = std::stod(px);
//             p.lastFillTs  = ts.empty() ? 0 : std::stoll(ts);
//             if (p.netQty != 0) out.push_back(p);
//         }

//         if (!out.empty())
//             fprintf(stderr, "[PM] loaded %zu positions from %s\n",
//                     out.size(), path.c_str());
//         return out;
//     }



#pragma once
/**
 * includes/PositionManager.h
 *
 * Tracks fills → net position per (strategyId, symbol).
 * Persistence: per-strategy CSV, written after every fill.
 */
#include "OrderReq.h"
#include <map>
#include <unordered_map>
#include <vector>
#include <fstream>
#include <sstream>
#include <iomanip>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>

class PositionManager {
public:

    // ── Order lifecycle ───────────────────────────────────────────────────────

    void registerOrder(OrderHandle h, int strategyId, SIGNED_LONG sym,
                       SIGNED_LONG signedQty,   // + buy, - sell
                       int lotSize, const std::string& tag) {
        _orders[h] = { strategyId, sym, signedQty, 0, lotSize, tag };
        _pending[sym] += std::abs(signedQty);
    }

    void onFill(OrderHandle h, SIGNED_LONG px, SIGNED_LONG qty) {
        auto it = _orders.find(h);
        if (it == _orders.end()) return;
        Rec& r = it->second;
        r.filled += qty;
        _applyFill(r, px, qty);
        _reducePending(r.sym, qty);
        _orders.erase(it);
    }

    void onPartial(OrderHandle h, SIGNED_LONG px, SIGNED_LONG qty) {
        auto it = _orders.find(h);
        if (it == _orders.end()) return;
        Rec& r = it->second;
        r.filled += qty;
        _applyFill(r, px, qty);
        // order stays live — pending NOT reduced
    }

    void onCancel(OrderHandle h) {
        auto it = _orders.find(h);
        if (it == _orders.end()) return;
        Rec& r = it->second;
        SIGNED_LONG rem = std::abs(r.signedQty) - r.filled;
        if (rem > 0) _reducePending(r.sym, rem);
        _orders.erase(it);
    }

    // ── Queries ───────────────────────────────────────────────────────────────
    bool hasAnyPending(int strategyId) const {
        for (auto& [h, r] : _orders)
            if (r.strategyId == strategyId) return true;
        return false;
    }
    SIGNED_LONG netQty(int sid, SIGNED_LONG sym) const {
        auto it = _pos.find(sid);
        if (it == _pos.end()) return 0;
        auto it2 = it->second.find(sym);
        return it2 != it->second.end() ? it2->second.netQty : 0;
    }

    double avgEntryPx(int sid, SIGNED_LONG sym) const {
        auto it = _pos.find(sid);
        if (it == _pos.end()) return 0.0;
        auto it2 = it->second.find(sym);
        return it2 != it->second.end() ? it2->second.avgPx : 0.0;
    }

    // Global: any pending order on this symbol (any strategy)
    bool hasPending(SIGNED_LONG sym) const {
        auto it = _pending.find(sym);
        return it != _pending.end() && it->second > 0;
    }

    // Per-strategy, per-symbol: avoids cross-strategy blocking
    bool hasPending(int strategyId, SIGNED_LONG sym) const {
        for (auto& [h, r] : _orders)
            if (r.strategyId == strategyId && r.sym == sym) return true;
        return false;
    }

    std::vector<Position> positions(int sid) const {
        std::vector<Position> res;
        auto it = _pos.find(sid);
        if (it == _pos.end()) return res;
        for (auto& [sym, pe] : it->second) {
            if (pe.netQty == 0) continue;
            res.push_back({sym, pe.netQty, pe.avgPx, _getPending(sym)});
        }
        return res;
    }

    std::vector<OrderHandle> pendingHandles(int sid) const {
        std::vector<OrderHandle> res;
        for (auto& [h, r] : _orders)
            if (r.strategyId == sid) res.push_back(h);
        return res;
    }

    std::vector<OrderHandle> pendingHandlesForSym(int sid, SIGNED_LONG sym) const {
        std::vector<OrderHandle> res;
        for (auto& [h, r] : _orders)
            if (r.strategyId == sid && r.sym == sym) res.push_back(h);
        return res;
    }

    std::vector<OrderReq> squareOff(int sid) const {
        std::vector<OrderReq> res;
        auto it = _pos.find(sid);
        if (it == _pos.end()) return res;
        for (auto& [sym, pe] : it->second) {
            if (pe.netQty == 0) continue;
            OrderReq req;
            req.strategyId  = sid;
            req.symbol      = sym;
            req.lotMultiple = (pe.netQty > 0) ? -1 : +1;
            req.exactQty    = std::abs(pe.netQty);
            req.limitPx     = 0;
            req.waitForFill = false;
            req.tag         = "squareoff";
            res.push_back(req);
        }
        return res;
    }

    // ── Persistence ───────────────────────────────────────────────────────────

    struct PersistedPos {
        int         strategyId;
        SIGNED_LONG sym;
        SIGNED_LONG netQty;
        double      avgPxRupees;
        int64_t     lastFillTs;
    };

    // Inject position directly (crash recovery, bypasses fill tracking)
    void injectPosition(int sid, SIGNED_LONG sym,
                        SIGNED_LONG qty, double avgPxRupees) {
        _pos[sid][sym].netQty = qty;
        _pos[sid][sym].avgPx  = avgPxRupees;
    }

    // Write all non-zero positions to CSV
    void persistAll(const std::string& path) const {
        std::ofstream f(path, std::ios::trunc);
        if (!f.is_open()) {
            fprintf(stderr, "[PM] cannot write %s\n", path.c_str());
            return;
        }
        f << "strategyId,sym,netQty,avgPxRupees,lastFillTs\n";
        int64_t ts = std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::steady_clock::now().time_since_epoch()).count();
        for (auto& [sid, syms] : _pos)
            for (auto& [sym, pe] : syms) {
                if (pe.netQty == 0) continue;
                f << sid << "," << sym << "," << pe.netQty << ","
                  << std::fixed << std::setprecision(6) << pe.avgPx
                  << "," << ts << "\n";
            }
        f.flush();
    }

    // Read positions from CSV. Returns empty on missing file (clean start).
    static std::vector<PersistedPos> loadFromFile(const std::string& path) {
        std::vector<PersistedPos> out;
        std::ifstream f(path);
        if (!f.is_open()) return out;
        std::string line;
        std::getline(f, line);          // skip header
        while (std::getline(f, line)) {
            if (line.empty() || line[0] == '#') continue;
            std::istringstream ss(line);
            std::string sid, sym, qty, px, ts;
            std::getline(ss, sid, ',');
            std::getline(ss, sym, ',');
            std::getline(ss, qty, ',');
            std::getline(ss, px,  ',');
            std::getline(ss, ts,  ',');
            if (sid.empty()||sym.empty()||qty.empty()||px.empty()) continue;
            PersistedPos p;
            p.strategyId  = std::stoi(sid);
            p.sym         = std::stoll(sym);
            p.netQty      = std::stoll(qty);
            p.avgPxRupees = std::stod(px);
            p.lastFillTs  = ts.empty() ? 0 : std::stoll(ts);
            if (p.netQty != 0) out.push_back(p);
        }
        if (!out.empty())
            fprintf(stderr, "[PM] loaded %zu positions from %s\n",
                    out.size(), path.c_str());
        return out;
    }

private:
    struct PosEntry { SIGNED_LONG netQty=0; double avgPx=0.0; };

    struct Rec {
        int         strategyId;
        SIGNED_LONG sym;
        SIGNED_LONG signedQty;
        SIGNED_LONG filled = 0;
        int         lotSize;
        std::string tag;
    };

    // Key data structures
    std::map<int, std::map<SIGNED_LONG, PosEntry>>  _pos;      // sid → sym → position
    std::unordered_map<OrderHandle, Rec>             _orders;   // handle → order record
    std::map<SIGNED_LONG, SIGNED_LONG>               _pending;  // sym → abs pending qty

    void _applyFill(const Rec& r, SIGNED_LONG px, SIGNED_LONG qty) {
        PosEntry& pe = _pos[r.strategyId][r.sym];
        double pxR   = px / 100.0;
        bool   isBuy = (r.signedQty > 0);
        SIGNED_LONG signedQty = isBuy ? qty : -qty;

        bool sameSideOrFlat = (pe.netQty == 0) || ((pe.netQty > 0) == isBuy);
        if (sameSideOrFlat) {
            // Adding to (or opening) a position on the same side — blend avg price.
            double absExisting = (double)std::abs(pe.netQty);
            pe.avgPx = (pe.avgPx * absExisting + pxR * qty) / (absExisting + qty);
            pe.netQty += signedQty;
        } else {
            // Opposing fill: closes the existing side first (avg price of the
            // remaining position is unchanged by a partial close). If qty
            // exceeds the existing position, the fill flips sides — the
            // flipped remainder gets a FRESH avg price at this fill's price,
            // not the stale avg price of the side that just closed.
            SIGNED_LONG closeQty = std::min((SIGNED_LONG)qty, (SIGNED_LONG)std::abs(pe.netQty));
            pe.netQty += signedQty;
            if (qty > closeQty) pe.avgPx = pxR;
        }
        if (pe.netQty == 0) pe.avgPx = 0.0;
    }

    void _reducePending(SIGNED_LONG sym, SIGNED_LONG qty) {
        _pending[sym] -= qty;
        if (_pending[sym] <= 0) _pending.erase(sym);
    }

    SIGNED_LONG _getPending(SIGNED_LONG sym) const {
        auto it = _pending.find(sym);
        return it != _pending.end() ? it->second : 0;
    }
};