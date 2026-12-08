#pragma once
/**
 * includes/IVCurve.h
 *
 * Reads DTE × ATM-IV-bucket matrices (mean, std, count) from CSV/TSV files.
 *
 * File format — same layout for all 3 files, comma-separated with quoted
 * bucket labels (also accepts tab- or space-separated):
 *
 *   DTE,Overflow,"[10.0,10.499)","[10.5,10.999)","[11.0,11.499)",...
 *   0,-0.55438,-0.51929,-0.4426,-0.52654,...
 *   1,0.04397,-0.19786,-0.10329,-0.16412,...
 *   ...
 *
 * Notes on real-world files:
 *   - Bucket columns are often in STRING-sorted order in the header
 *     (e.g. "[39.5,...)" appears before "[4.0,...)"). This class sorts
 *     buckets numerically by lower bound on load and remaps every row's
 *     values to match, so the weighted-neighbor window below always
 *     scans IV-adjacent buckets regardless of file column order.
 *   - Empty cells (consecutive commas) are common and are treated as NaN.
 *   - A short final row (sparse tail, e.g. DTE=max) is tolerated: missing
 *     trailing columns are padded with NaN rather than skipping the row.
 *
 * Lookup (matches the Python get_weighted_vals reference):
 *   Instead of a single-cell lookup, mean/std are computed as a
 *   count-weighted, inverse-distance-weighted average over a window of
 *   DIST buckets (centered on the ATM-IV bucket) × 3 DTE rows
 *   (dte-1, dte, dte+1):
 *
 *     weight(i, dteRow) = min(1 / (4*(bucketDist² + dteDist²)), 1)
 *     mean = Σ(mean_cell × weight × count) / Σ(weight × count)
 *     std  = sqrt( Σ(std_cell² × weight × count) / Σ(weight × count) )
 *
 *   Guard rails (mirrors the Python reference):
 *     COUNT_THRESHOLD : minimum total sample count in the window
 *     STD_THRESHOLD   : minimum acceptable std (reject overly flat buckets)
 *   If either guard fails, zScore()/bandSignal() return 0 (not actionable).
 *
 * The ATM IV bucket is found by checking the column headers.
 * If atmIV falls outside all defined ranges → "Overflow" column is used.
 *
 * Diagnostics: load() takes a StrategyContext& so every parse step can be
 * logged through ctx.log() (visible in the strategy's own log file) in
 * addition to stderr. Every diagnostic line is prefixed with the exact
 * file path it refers to, so multi-file loads (mean/std/count) never get
 * confused with each other.
 */

#include <string>
#include <vector>
#include <map>
#include <tuple>
#include <fstream>
#include <sstream>
#include <stdexcept>
#include <cmath>
#include <cstdio>
#include <limits>
#include <algorithm>

class StrategyContext;   // fwd decl — only ctx.log(std::string) is used

class IVCurve {
public:
    // Tunables — mirror the Python reference defaults
    static constexpr int    DIST            = 3;     // bucket window width
    static constexpr double COUNT_THRESHOLD = 20.0;
    static constexpr double STD_THRESHOLD   = 0.08;

    // ── Load ─────────────────────────────────────────────────────────────────
    // Call once in onSetup. Returns false if mean or std fails to load.
    // countPath: if it fails to load, every populated mean/std cell is
    // treated as count=1 (window-weighting still works, just without
    // true sample-size weighting).
    bool load(const std::string& meanPath, const std::string& stdPath,
              const std::string& countPath, StrategyContext& ctx) {
        bool meanOk = _parseFile(meanPath, _mean, ctx);
        bool stdOk  = _parseFile(stdPath,  _std,  ctx);
        bool ok     = meanOk && stdOk;

        if (!meanOk) ctx.log("[IVCurve] FATAL: mean file failed (" + meanPath + ")");
        if (!stdOk)  ctx.log("[IVCurve] FATAL: std file failed ("  + stdPath  + ")");

        _hasCount = ok && !countPath.empty() && _parseFile(countPath, _count, ctx);
        if (ok && !countPath.empty() && !_hasCount)
            ctx.log("[IVCurve] count file failed (" + countPath
                    + ") — falling back to count=1 per populated cell");

        _loaded = ok;
        if (ok) {
            ctx.log("[IVCurve] loaded OK: meanRows=" + std::to_string(_mean.size())
                    + " stdRows=" + std::to_string(_std.size())
                    + " buckets=" + std::to_string(_buckets.size())
                    + " hasCount=" + std::to_string(_hasCount));
            _printSummary();
        }
        return ok;
    }

    bool loaded() const { return _loaded; }

    // ── Weighted z-score lookup (matches get_weighted_vals) ──────────────────
    double zScore(double observedSkew, int dte, double atmIVPercent) const {
        if (!_loaded) return 0.0;
        auto [count, m, s] = _weightedVals(dte, atmIVPercent);
        if (count < COUNT_THRESHOLD)        return 0.0;
        if (std::isnan(m) || std::isnan(s)) return 0.0;
        if (s < STD_THRESHOLD)              return 0.0;
        if (std::abs(s) < 1e-9)             return 0.0;
        return (observedSkew - m) / s;
    }

    // ── Band signal (mean ± std) ───────────────────────────────────────────────
    // Returns +1 if observedSkew >= mean+std (rich — sell signal)
    //         -1 if observedSkew <= mean-std (cheap — buy signal)
    //          0 otherwise, or if the window fails the count/std guard
    int bandSignal(double observedSkew, int dte, double atmIVPercent,
                  double bandWidthMult = 1.0) const {
        if (!_loaded) return 0;
        auto [count, m, s] = _weightedVals(dte, atmIVPercent);
        if (count < COUNT_THRESHOLD)        return 0;
        if (std::isnan(m) || std::isnan(s)) return 0;
        if (s < STD_THRESHOLD)              return 0;

        double upper = m + bandWidthMult * s;
        double lower = m - bandWidthMult * s;
        if (observedSkew >= upper) return +1;
        if (observedSkew <= lower) return -1;
        return 0;
    }

    // Direct mean/std/count access for diagnostics or custom threshold logic
    double meanAt(int dte, double atmIVPercent) const {
        auto [count, m, s] = _weightedVals(dte, atmIVPercent);
        return m;
    }
    double stdAt(int dte, double atmIVPercent) const {
        auto [count, m, s] = _weightedVals(dte, atmIVPercent);
        return s;
    }
    double countAt(int dte, double atmIVPercent) const {
        auto [count, m, s] = _weightedVals(dte, atmIVPercent);
        return count;
    }

    // Aliases kept for backward compatibility with earlier call sites
    double mean(int dte, double atmIVPercent)   const { return meanAt(dte, atmIVPercent); }
    double stddev(int dte, double atmIVPercent) const { return stdAt(dte, atmIVPercent);  }
    double count(int dte, double atmIVPercent)  const { return countAt(dte, atmIVPercent);}

    int maxDTE() const { return _maxDTE; }

private:
    // ── Data stores: [dte][bucket_index] = value, bucket_index in SORTED order
    std::map<int, std::vector<double>> _mean;
    std::map<int, std::vector<double>> _std;
    std::map<int, std::vector<double>> _count;
    bool _hasCount = false;

    struct Bucket { double lo; double hi; };    // lo=-inf for Overflow
    std::vector<Bucket> _buckets;                // sorted by lo ascending
    std::vector<size_t> _colRemap;                // sortedIdx -> original file column
    double _bucketSize = 0.5;                     // inferred from first finite bucket
    bool   _loaded     = false;
    int    _maxDTE     = 0;

    // ── Weighted lookup core (mirrors get_weighted_vals) ──────────────────────
    std::tuple<double,double,double> _weightedVals(int dte, double atmIVPercent) const {
        if (_buckets.empty()) return {0.0, std::nan(""), std::nan("")};

        int centerBucket = _findBucket(atmIVPercent);
        int half = DIST / 2;

        double countElements = 0, countSum = 0, meanSum = 0, stdevSum = 0;

        std::vector<int> dteRows;
        if (dte > 0) dteRows = { dte - 1, dte, dte + 1 };
        else         dteRows = { dte };

        for (int i = 0; i < DIST; ++i) {
            int bIdx = centerBucket + (-half + i);
            if (bIdx < 0 || bIdx >= (int)_buckets.size()) continue;

            for (int dteRow : dteRows) {
                int clampedDte = std::max(0, std::min(dteRow, _maxDTE));

                double c = _cellCount(clampedDte, bIdx);
                if (c <= 0) continue;

                double m = _cellValue(_mean, clampedDte, bIdx);
                double s = _cellValue(_std,  clampedDte, bIdx);
                if (std::isnan(m) || std::isnan(s)) continue;

                double bucketDist = std::abs(i - half);
                double dteDist    = std::abs(dteRow - dte);
                double denom      = 4.0 * (bucketDist*bucketDist + dteDist*dteDist);
                double w = (denom > 0) ? std::min(1.0 / denom, 1.0) : 1.0;

                countElements += c;
                countSum      += c * w;
                meanSum       += m * w * c;
                stdevSum      += s * s * w * c;
            }
        }

        if (countSum == 0.0) return { countElements, std::nan(""), std::nan("") };

        double meanVal = meanSum / countSum;
        double stdVal  = std::sqrt(stdevSum / countSum);
        return { countElements, meanVal, stdVal };
    }

    // ── Cell accessors ────────────────────────────────────────────────────────
    double _cellValue(const std::map<int,std::vector<double>>& table,
                      int dte, int bucketIdx) const {
        auto it = table.find(dte);
        if (it == table.end()) return std::nan("");
        if (bucketIdx < 0 || bucketIdx >= (int)it->second.size()) return std::nan("");
        return it->second[bucketIdx];
    }

    double _cellCount(int dte, int bucketIdx) const {
        if (_hasCount) {
            auto it = _count.find(dte);
            if (it == _count.end()) return 0.0;
            if (bucketIdx < 0 || bucketIdx >= (int)it->second.size()) return 0.0;
            double c = it->second[bucketIdx];
            return std::isnan(c) ? 0.0 : c;
        }
        double m = _cellValue(_mean, dte, bucketIdx);
        return std::isnan(m) ? 0.0 : 1.0;
    }

    // ── Column header parsing ─────────────────────────────────────────────────
    static Bucket _parseBucket(const std::string& s) {
        Bucket b;
        if (s == "Overflow") {
            b.lo = -std::numeric_limits<double>::infinity();
            b.hi =  std::numeric_limits<double>::infinity();
            return b;
        }
        auto bracket = s.find('[');
        auto comma   = s.find(',');
        auto paren   = s.find(')');
        if (bracket==std::string::npos || comma==std::string::npos ||
            paren==std::string::npos) {
            b.lo = b.hi = 0;
            return b;
        }
        try {
            b.lo = std::stod(s.substr(bracket+1, comma-bracket-1));
            b.hi = std::stod(s.substr(comma+1,   paren-comma-1));
        } catch (...) {
            b.lo = b.hi = 0;
        }
        return b;
    }

    // ── File parser ───────────────────────────────────────────────────────────
    // A "short" row (fewer tokens than the header, e.g. a sparse final
    // DTE row whose trailing buckets are entirely empty so the file's
    // line-writer dropped the trailing commas) is NOT discarded — it is
    // padded with NaN for the missing trailing columns and accepted.
    // Only a row with MORE columns missing than that (i.e. corrupt/
    // truncated mid-row) would still be a real problem, but padding
    // handles every case we've seen in practice.
    bool _parseFile(const std::string& path,
                    std::map<int, std::vector<double>>& out, StrategyContext& ctx) {
        std::ifstream f(path);
        if (!f.is_open()) {
            ctx.log("[IVCurve] cannot open (" + path + ")");
            return false;
        }

        std::string line;
        bool headerParsed = false;
        int  nCols        = 0;
        int  lineNo       = 0;
        int  shortRows    = 0;

        while (std::getline(f, line)) {
            ++lineNo;
            if (line.empty() || line[0]=='#') continue;

            std::vector<std::string> tokens = _tokenise(line);
            if (tokens.empty()) continue;

            if (!headerParsed) {
                if (tokens[0] != "DTE") {
                    ctx.log("[IVCurve] bad header (" + path + ") line="
                            + std::to_string(lineNo) + " first=[" + tokens[0] + "]");
                    return false;
                }

                if (_buckets.empty()) {
                    std::vector<Bucket> rawBuckets;
                    for (size_t i=1; i<tokens.size(); ++i)
                        rawBuckets.push_back(_parseBucket(tokens[i]));

                    // Column headers are often STRING-sorted (e.g.
                    // "[39.5,...)" appears before "[4.0,...)"), not
                    // numeric. Sort by lower bound so the weighted-
                    // neighbor window scans IV-adjacent buckets.
                    std::vector<size_t> order(rawBuckets.size());
                    for (size_t i=0;i<order.size();++i) order[i]=i;
                    std::sort(order.begin(), order.end(),
                        [&](size_t a, size_t b){
                            return rawBuckets[a].lo < rawBuckets[b].lo;
                        });

                    _colRemap.resize(order.size());
                    for (size_t newIdx=0; newIdx<order.size(); ++newIdx) {
                        _buckets.push_back(rawBuckets[order[newIdx]]);
                        _colRemap[newIdx] = order[newIdx];
                    }
                    _inferBucketSize();
                }
                nCols = (int)_buckets.size();
                headerParsed = true;
                continue;
            }

            int dte;
            try { dte = std::stoi(tokens[0]); }
            catch (...) {
                ctx.log("[IVCurve] bad DTE (" + path + ") line="
                        + std::to_string(lineNo) + " val=[" + tokens[0] + "]");
                continue;
            }

            // tokens.size()-1 = number of data columns actually present
            // (excluding the DTE column). If fewer than nCols, pad the
            // rest with NaN instead of discarding the row.
            int presentCols = (int)tokens.size() - 1;
            if (presentCols < nCols) {
                ++shortRows;
                ctx.log("[IVCurve] padding short row (" + path + ") line="
                        + std::to_string(lineNo) + " dte=" + std::to_string(dte)
                        + " got=" + std::to_string(presentCols)
                        + " want=" + std::to_string(nCols) + " -> NaN-padded");
            }

            std::vector<double> vals(nCols, std::nan(""));
            for (int newIdx=0; newIdx<nCols; ++newIdx) {
                int origCol = (newIdx < (int)_colRemap.size())
                    ? (int)_colRemap[newIdx] : newIdx;
                int tokIdx  = origCol + 1;
                if (tokIdx >= (int)tokens.size()) continue;   // beyond what this row has -> NaN
                const std::string& t = tokens[tokIdx];
                if (t.empty() || t=="nan" || t=="NaN" || t=="NA") continue;
                try { vals[newIdx] = std::stod(t); }
                catch (...) { /* leave as NaN */ }
            }
            out[dte] = std::move(vals);
            _maxDTE  = std::max(_maxDTE, dte);
        }

        if (out.empty()) {
            ctx.log("[IVCurve] no data rows (" + path + ") totalLines="
                    + std::to_string(lineNo));
            return false;
        }
        ctx.log("[IVCurve] parsed (" + path + ") rows=" + std::to_string(out.size())
                + " cols=" + std::to_string(nCols)
                + " shortRowsPadded=" + std::to_string(shortRows));
        return true;
    }

    void _inferBucketSize() {
        for (auto& b : _buckets) {
            if (std::isinf(b.lo)) continue;
            _bucketSize = b.hi - b.lo;
            break;
        }
    }

    int _findBucket(double atmIVPercent) const {
        for (int i=0; i<(int)_buckets.size(); ++i) {
            const auto& b = _buckets[i];
            if (std::isinf(b.lo)) continue;
            if (atmIVPercent >= b.lo && atmIVPercent < b.hi) return i;
        }
        for (int i=0; i<(int)_buckets.size(); ++i)
            if (std::isinf(_buckets[i].lo)) return i;
        return 0;
    }

    // ── Tokeniser ─────────────────────────────────────────────────────────────
    static std::vector<std::string> _tokenise(const std::string& line) {
        std::vector<std::string> out;

        if (line.find('"') != std::string::npos) {
            bool inQuotes = false;
            std::string cur;
            for (size_t i = 0; i < line.size(); ++i) {
                char c = line[i];
                if (c == '"') { inQuotes = !inQuotes; continue; }
                if (c == ',' && !inQuotes) { out.push_back(_trim(cur)); cur.clear(); }
                else cur += c;
            }
            out.push_back(_trim(cur));
            return out;
        }

        if (line.find('\t') != std::string::npos) {
            std::string cur;
            for (size_t i = 0; i < line.size(); ++i) {
                char c = line[i];
                if (c == '\t') { out.push_back(_trim(cur)); cur.clear(); }
                else cur += c;
            }
            out.push_back(_trim(cur));
            return out;
        }

        if (line.find(',') != std::string::npos) {
            // Manual split (not std::getline-on-delimiter) so a trailing
            // comma correctly yields a final empty token instead of being
            // silently dropped.
            std::string cur;
            for (size_t i = 0; i < line.size(); ++i) {
                char c = line[i];
                if (c == ',') { out.push_back(_trim(cur)); cur.clear(); }
                else cur += c;
            }
            out.push_back(_trim(cur));
            return out;
        }

        std::istringstream ss(line);
        std::string tok;
        while (ss >> tok) out.push_back(tok);
        return out;
    }

    static std::string _trim(const std::string& s) {
        size_t a=s.find_first_not_of(" \t\r\n");
        size_t b=s.find_last_not_of(" \t\r\n");
        return (a==std::string::npos) ? "" : s.substr(a,b-a+1);
    }

    void _printSummary() const {
        fprintf(stderr, "[IVCurve] loaded %zu DTE rows, %zu IV buckets, hasCount=%d, bucketSize=%.3f\n",
                _mean.size(), _buckets.size(), _hasCount, _bucketSize);
        fprintf(stderr, "[IVCurve] DTE range [0,%d], IV buckets (sorted): ", _maxDTE);
        for (auto& b : _buckets) {
            if (std::isinf(b.lo)) fprintf(stderr, "Overflow ");
            else fprintf(stderr, "[%.1f,%.1f) ", b.lo, b.hi);
        }
        fprintf(stderr, "\n");
        fflush(stderr);
    }
};