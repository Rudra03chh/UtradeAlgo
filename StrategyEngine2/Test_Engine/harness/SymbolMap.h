#pragma once
/**
 * includes_Test/SymbolMap.h
 *
 * The option-string <-> symbolId map (your "map.h"), plus the static data every
 * contract needs. Registers contracts into MockExchange so the REAL
 * StrategyBase::createNewInstrument() resolves them.
 *
 * ── The exchange strings that must match ──────────────────────────────────────
 * StrategyBase builds the lookup key itself and we must reproduce it byte for
 * byte, or subscribeOptionRange() silently finds nothing:
 *
 *   optionStr(ul, exp, K, isCall):
 *       "DEFAULT NSEFO %s %s %lld %s"  ->  ul, exp, (long long)(K*100), "C"/"P"
 *       e.g.  "DEFAULT NSEFO NIFTY 20260630 2350000 C"
 *              (strike in PAISE, right is a single C or P — not CE/PE)
 *
 *   futuresStr(ul, exp):
 *       "DEFAULT NSEFO " + ul + " " + exp
 *       e.g.  "DEFAULT NSEFO NIFTY 20260630"
 *
 * `exp` comes from StrategyBase::expOf(anchorSym), which reads the ANCHOR's
 * static data, so every contract in a chain must carry the same expiry.
 *
 * ── CSV format (symbols.csv) ──────────────────────────────────────────────────
 *   symbolId,underlying,expiry,strike,right,tradingSymbol
 *   500001,NIFTY,20260630,23500,CE,NIFTY26JUN23500CE
 *   500002,NIFTY,20260630,23500,PE,NIFTY26JUN23500PE
 *   900001,NIFTY,20260630,0,FUT,NIFTY26JUNFUT
 *
 *   expiry  : YYYYMMDD
 *   strike  : RUPEES (0 for futures)
 *   right   : CE | PE | FUT
 */
#include "../mock_api/sgContext.h"

#include <cmath>
#include <cstdio>
#include <fstream>
#include <map>
#include <sstream>
#include <string>
#include <vector>

class SymbolMap {
public:
    struct Contract {
        SIGNED_LONG symbolId = 0;
        std::string underlying;
        std::string expiry;       // YYYYMMDD
        double      strike = 0;   // rupees
        std::string right;        // "CE" | "PE" | "FUT"
        std::string tradingSymbol;
    };

    // ── The two strings StrategyBase will ask for ─────────────────────────────
    static std::string optionStr(const std::string& ul, const std::string& exp,
                                 double K, bool isCall) {
        char buf[80];
        snprintf(buf, sizeof(buf), "DEFAULT NSEFO %s %s %lld %s",
                 ul.c_str(), exp.c_str(), (long long)(K * 100), isCall ? "C" : "P");
        return buf;
    }
    static std::string futuresStr(const std::string& ul, const std::string& exp) {
        return "DEFAULT NSEFO " + ul + " " + exp;
    }

    // ── Build a full CE/PE chain around an ATM strike, plus a future ──────────
    // ids are deterministic so tests can predict them:
    //   CE = baseId + 2*i,  PE = baseId + 2*i + 1   (i = strike index, low->high)
    //   FUT = futId
    void buildChain(const std::string& underlying,
                    const std::string& expiryYYYYMMDD,
                    double atmStrike, int nStrikesEachSide, double stepRupees,
                    SIGNED_LONG baseId = 500001, SIGNED_LONG futId = 900001) {
        _underlying = underlying;
        _expiry     = expiryYYYYMMDD;
        _step       = stepRupees;

        int i = 0;
        for (int k = -nStrikesEachSide; k <= nStrikesEachSide; ++k, ++i) {
            double K = atmStrike + k * stepRupees;
            _add({baseId + 2 * i,     underlying, expiryYYYYMMDD, K, "CE",
                  _tradingSym(underlying, expiryYYYYMMDD, K, "CE")});
            _add({baseId + 2 * i + 1, underlying, expiryYYYYMMDD, K, "PE",
                  _tradingSym(underlying, expiryYYYYMMDD, K, "PE")});
        }
        _add({futId, underlying, expiryYYYYMMDD, 0, "FUT",
              underlying + expiryYYYYMMDD.substr(2, 2) + "FUT"});
    }

    // ── Load from a symbols/hash CSV ──────────────────────────────────────────
    bool loadCsv(const std::string& path) {
        std::ifstream f(path);
        if (!f) { fprintf(stderr, "[SymbolMap] cannot open %s\n", path.c_str()); return false; }

        std::string line;
        bool header = true;
        int  n = 0;
        while (std::getline(f, line)) {
            if (line.empty() || line[0] == '#') continue;
            if (header) { header = false; continue; }   // skip column names

            std::stringstream ss(line);
            std::string id, ul, exp, strike, right, tsym;
            if (!std::getline(ss, id,     ',')) continue;
            if (!std::getline(ss, ul,     ',')) continue;
            if (!std::getline(ss, exp,    ',')) continue;
            if (!std::getline(ss, strike, ',')) continue;
            if (!std::getline(ss, right,  ',')) continue;
            std::getline(ss, tsym, ',');   // optional

            Contract c;
            c.symbolId      = (SIGNED_LONG)std::stoll(id);
            c.underlying    = ul;
            c.expiry        = exp;
            c.strike        = std::stod(strike);
            c.right         = right;
            c.tradingSymbol = tsym.empty()
                            ? _tradingSym(ul, exp, c.strike, right) : tsym;
            _add(c);

            if (_underlying.empty()) { _underlying = ul; _expiry = exp; }
            ++n;
        }
        fprintf(stderr, "[SymbolMap] loaded %d contracts from %s\n", n, path.c_str());
        return n > 0;
    }

    // ── Lookups (tests use these to talk about symbols by strike) ─────────────
    SIGNED_LONG ceId(double strike) const { return _byStrike(strike, "CE"); }
    SIGNED_LONG peId(double strike) const { return _byStrike(strike, "PE"); }
    SIGNED_LONG futId() const {
        for (auto& [id, c] : _byId) if (c.right == "FUT") return id;
        return 0;
    }
    SIGNED_LONG idOf(const std::string& exchStr) const {
        auto it = _byExchStr.find(exchStr);
        return it == _byExchStr.end() ? 0 : it->second;
    }
    const Contract* byId(SIGNED_LONG id) const {
        auto it = _byId.find(id);
        return it == _byId.end() ? nullptr : &it->second;
    }
    std::vector<SIGNED_LONG> allIds() const {
        std::vector<SIGNED_LONG> v;
        for (auto& [id, c] : _byId) v.push_back(id);
        return v;
    }
    std::vector<double> strikes() const {
        std::vector<double> v;
        for (auto& [K, ids] : _strikeIndex) v.push_back(K);
        return v;
    }
    const std::string& underlying() const { return _underlying; }
    const std::string& expiry()     const { return _expiry; }
    size_t size() const { return _byId.size(); }

private:
    // Registers the contract with MockExchange under BOTH its numeric id and the
    // exact exchange string StrategyBase will construct.
    void _add(const Contract& c) {
        API2::SymbolStaticData sd;
        sd.strikePrice     = (SIGNED_LONG)std::llround(c.strike * 100.0);   // PAISE
        sd.maturityYearmon = std::stoi(c.expiry.substr(0, 6));              // YYYYMM
        sd.maturityDay     = std::stoi(c.expiry.substr(6, 2));              // DD
        sd.symbol          = c.tradingSymbol;    // must end CE/PE -> optionRightOf
        sd.scripName       = c.underlying;       // -> instrumentNameOf
        sd.instrumentName  = (c.right == "FUT") ? "FUTIDX" : "OPTIDX";

        std::string exchStr = (c.right == "FUT")
            ? futuresStr(c.underlying, c.expiry)
            : optionStr(c.underlying, c.expiry, c.strike, c.right == "CE");

        API2::MockExchange::instance().addInstrument(c.symbolId, exchStr, sd);

        _byId[c.symbolId]     = c;
        _byExchStr[exchStr]   = c.symbolId;
        if (c.right == "CE") _strikeIndex[c.strike].ce = c.symbolId;
        if (c.right == "PE") _strikeIndex[c.strike].pe = c.symbolId;
    }

    static std::string _tradingSym(const std::string& ul, const std::string& exp,
                                   double K, const std::string& right) {
        static const char* MON[] = {"JAN","FEB","MAR","APR","MAY","JUN",
                                    "JUL","AUG","SEP","OCT","NOV","DEC"};
        int mon = std::stoi(exp.substr(4, 2));
        std::string m = (mon >= 1 && mon <= 12) ? MON[mon - 1] : "XXX";
        if (right == "FUT") return ul + exp.substr(2, 2) + m + "FUT";
        char buf[64];
        snprintf(buf, sizeof(buf), "%s%s%s%lld%s", ul.c_str(), exp.substr(2, 2).c_str(),
                 m.c_str(), (long long)K, right.c_str());
        return buf;
    }

    struct StrikeIds { SIGNED_LONG ce = 0, pe = 0; };

    SIGNED_LONG _byStrike(double K, const std::string& right) const {
        auto it = _strikeIndex.find(K);
        if (it == _strikeIndex.end()) return 0;
        return right == "CE" ? it->second.ce : it->second.pe;
    }

    std::map<SIGNED_LONG, Contract>   _byId;
    std::map<std::string, SIGNED_LONG> _byExchStr;
    std::map<double, StrikeIds>        _strikeIndex;
    std::string _underlying, _expiry;
    double      _step = 0;
};
