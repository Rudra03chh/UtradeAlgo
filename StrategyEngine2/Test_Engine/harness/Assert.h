#pragma once
/**
 * includes_Test/Assert.h
 *
 * Minimal test framework — no gtest dependency, so the suite builds with a bare
 * `g++ -std=c++17` on the trading box.
 *
 *   TEST(name) { ... }        registers a test
 *   CHECK(cond)               / CHECK_EQ(a,b) / CHECK_NE / CHECK_GT / CHECK_GE
 *   CHECK_NEAR(a,b,eps)       for doubles
 *   CHECK_STREQ(a,b)
 *   RUN_ALL_TESTS()           in main(); returns a process exit code
 *
 * A failed CHECK records the failure and ABORTS THE CURRENT TEST (so later
 * assertions can't cascade off corrupt state) but lets the remaining tests run.
 */
#include <cmath>
#include <cstdio>
#include <exception>
#include <functional>
#include <string>
#include <vector>

namespace testing {

struct TestCase {
    std::string           name;
    std::function<void()> fn;
};

inline std::vector<TestCase>& registry() {
    static std::vector<TestCase> r;
    return r;
}

// Thrown by a failing CHECK to unwind the current test only.
struct Failure {
    std::string what;
};

inline int& failureCount() { static int n = 0; return n; }

inline void fail(const char* file, int line, const std::string& msg) {
    ++failureCount();
    fprintf(stderr, "\n  FAIL %s:%d\n    %s\n", file, line, msg.c_str());
    throw Failure{msg};
}

struct Registrar {
    Registrar(const std::string& name, std::function<void()> fn) {
        registry().push_back({name, std::move(fn)});
    }
};

inline std::string sv(long long v)         { return std::to_string(v); }
inline std::string sv(unsigned long long v){ return std::to_string(v); }
inline std::string sv(int v)               { return std::to_string(v); }
inline std::string sv(unsigned v)          { return std::to_string(v); }
inline std::string sv(long v)              { return std::to_string(v); }
inline std::string sv(unsigned long v)     { return std::to_string(v); }
inline std::string sv(double v)            { return std::to_string(v); }
inline std::string sv(bool v)              { return v ? "true" : "false"; }
inline std::string sv(const std::string& v){ return "\"" + v + "\""; }
inline std::string sv(const char* v)       { return std::string("\"") + v + "\""; }

inline int runAll() {
    int passed = 0, failed = 0;
    fprintf(stderr, "\n=== running %zu tests ===\n", registry().size());
    for (auto& t : registry()) {
        fprintf(stderr, "\n--- %s\n", t.name.c_str());
        int before = failureCount();
        try {
            t.fn();
        } catch (const Failure&) {
            // already reported
        } catch (const std::exception& e) {
            ++failureCount();
            fprintf(stderr, "\n  FAIL (exception): %s\n", e.what());
        } catch (...) {
            ++failureCount();
            fprintf(stderr, "\n  FAIL (unknown exception)\n");
        }
        if (failureCount() == before) { ++passed; fprintf(stderr, "  ok\n"); }
        else                          { ++failed; }
    }
    fprintf(stderr, "\n=== %d passed, %d failed ===\n\n", passed, failed);
    return failed == 0 ? 0 : 1;
}

} // namespace testing

// ── Registration ──────────────────────────────────────────────────────────────
#define TEST(name)                                                             \
    static void name();                                                        \
    static ::testing::Registrar _reg_##name(#name, name);                      \
    static void name()

#define RUN_ALL_TESTS() ::testing::runAll()

// ── Assertions ────────────────────────────────────────────────────────────────
#define CHECK(cond)                                                            \
    do { if (!(cond))                                                          \
        ::testing::fail(__FILE__, __LINE__, "CHECK(" #cond ") is false");      \
    } while (0)

#define CHECK_MSG(cond, msg)                                                   \
    do { if (!(cond))                                                          \
        ::testing::fail(__FILE__, __LINE__,                                    \
            std::string("CHECK(" #cond ") is false: ") + (msg));               \
    } while (0)

#define _CHECK_OP(a, b, op, opname)                                            \
    do {                                                                       \
        auto _a = (a); auto _b = (b);                                          \
        if (!(_a op _b))                                                       \
            ::testing::fail(__FILE__, __LINE__,                                \
                std::string(#a " " opname " " #b)                              \
                + "\n      actual:   " + ::testing::sv(_a)                     \
                + "\n      expected: " + ::testing::sv(_b));                   \
    } while (0)

#define CHECK_EQ(a, b) _CHECK_OP(a, b, ==, "==")
#define CHECK_NE(a, b) _CHECK_OP(a, b, !=, "!=")
#define CHECK_GT(a, b) _CHECK_OP(a, b, >,  ">")
#define CHECK_GE(a, b) _CHECK_OP(a, b, >=, ">=")
#define CHECK_LT(a, b) _CHECK_OP(a, b, <,  "<")
#define CHECK_LE(a, b) _CHECK_OP(a, b, <=, "<=")

#define CHECK_NEAR(a, b, eps)                                                  \
    do {                                                                       \
        double _a = (double)(a), _b = (double)(b), _e = (double)(eps);         \
        if (std::fabs(_a - _b) > _e)                                           \
            ::testing::fail(__FILE__, __LINE__,                                \
                std::string(#a " ~= " #b)                                      \
                + "\n      actual:   " + ::testing::sv(_a)                     \
                + "\n      expected: " + ::testing::sv(_b)                     \
                + " (+/- " + ::testing::sv(_e) + ")");                         \
    } while (0)

#define CHECK_STREQ(a, b)                                                      \
    do {                                                                       \
        std::string _a = (a), _b = (b);                                        \
        if (_a != _b)                                                          \
            ::testing::fail(__FILE__, __LINE__,                                \
                std::string(#a " == " #b)                                      \
                + "\n      actual:   " + ::testing::sv(_a)                     \
                + "\n      expected: " + ::testing::sv(_b));                   \
    } while (0)
