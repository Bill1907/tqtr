#pragma once

// Minimal test harness: TEST_CASE / CHECK macros, one executable per suite, registered with ctest.

#include <cmath>
#include <exception>
#include <functional>
#include <iostream>
#include <string>
#include <utility>
#include <vector>

#include "api_error.h"

namespace tq_test {

struct Case {
    const char* name;
    std::function<void()> fn;
};

inline std::vector<Case>& cases() {
    static std::vector<Case> c;
    return c;
}

inline int& failures() {
    static int f = 0;
    return f;
}

struct Register {
    Register(const char* name, std::function<void()> fn) { cases().push_back({name, std::move(fn)}); }
};

inline int run_all() {
    for (const Case& c : cases()) {
        const int before = failures();
        try {
            c.fn();
        } catch (const std::exception& e) {
            ++failures();
            std::cerr << "  unexpected exception: " << e.what() << '\n';
        } catch (...) {
            ++failures();
            std::cerr << "  unexpected non-standard exception\n";
        }
        std::cerr << (failures() == before ? "[PASS] " : "[FAIL] ") << c.name << '\n';
    }
    std::cerr << cases().size() << " cases, " << failures() << " failed checks\n";
    return failures() == 0 ? 0 : 1;
}

}  // namespace tq_test

#define TQ_CONCAT2(a, b) a##b
#define TQ_CONCAT(a, b) TQ_CONCAT2(a, b)

#define TEST_CASE(name)                                                                                 \
    static void TQ_CONCAT(tq_test_fn_, __LINE__)();                                                     \
    static const tq_test::Register TQ_CONCAT(tq_test_reg_, __LINE__)(name, &TQ_CONCAT(tq_test_fn_, __LINE__)); \
    static void TQ_CONCAT(tq_test_fn_, __LINE__)()

#define TQ_FAIL(msg)                                                                 \
    do {                                                                             \
        ++tq_test::failures();                                                       \
        std::cerr << "  " << __FILE__ << ":" << __LINE__ << ": " << msg << '\n';     \
    } while (0)

#define CHECK(cond)                                    \
    do {                                               \
        if (!(cond)) TQ_FAIL("CHECK(" #cond ") failed"); \
    } while (0)

#define CHECK_NEAR(a, b, eps)                                                                          \
    do {                                                                                               \
        const double tq_a = (a);                                                                       \
        const double tq_b = (b);                                                                       \
        if (!(std::fabs(tq_a - tq_b) <= (eps))) TQ_FAIL("CHECK_NEAR(" #a ", " #b ") " << tq_a << " vs " << tq_b); \
    } while (0)

#define CHECK_THROWS_AS(expr, Type)                                \
    do {                                                           \
        bool tq_thrown = false;                                    \
        try {                                                      \
            (void)(expr);                                          \
        } catch (const Type&) {                                    \
            tq_thrown = true;                                      \
        } catch (...) {                                            \
        }                                                          \
        if (!tq_thrown) TQ_FAIL(#expr " did not throw " #Type);    \
    } while (0)

#define CHECK_API_ERROR(expr, expected_status, expected_code)                                          \
    do {                                                                                               \
        bool tq_ok = false;                                                                            \
        std::string tq_seen = "no exception";                                                          \
        try {                                                                                          \
            (void)(expr);                                                                              \
        } catch (const tqtr::ApiError& tq_e) {                                                         \
            tq_ok = tq_e.status() == (expected_status) && tq_e.code() == (expected_code);              \
            tq_seen = std::to_string(tq_e.status()) + " " + tq_e.code();                               \
        } catch (const std::exception& tq_e) {                                                         \
            tq_seen = std::string("std::exception: ") + tq_e.what();                                   \
        }                                                                                              \
        if (!tq_ok) TQ_FAIL(#expr " expected ApiError " << (expected_status) << " " << (expected_code) \
                                                       << ", got " << tq_seen);                        \
    } while (0)

#define TEST_MAIN \
    int main() { return tq_test::run_all(); }
