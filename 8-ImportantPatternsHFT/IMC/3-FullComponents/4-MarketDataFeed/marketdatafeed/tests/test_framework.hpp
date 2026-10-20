// =============================================================================
// tests/test_framework.hpp
//
// PURPOSE
//   A ~100-line test harness so the project has automated tests with ZERO external
//   dependencies: no GoogleTest download, no Catch2 single-header, nothing to
//   install. `cmake && ctest` works on a bare machine.
//
// RESPONSIBILITY BOUNDARY
//   Registration, assertion reporting and an exit code. Nothing else. Test *content*
//   lives in the individual suites.
//
// OWNERSHIP / CONCURRENCY / HOT PATH / ALLOCATION
//   Test-only code: single-threaded, allocates freely, never compiled into the
//   library. Clarity over everything.
//
// KEY INVARIANTS
//   * A failing CHECK does not abort the suite; a failing REQUIRE does abort the
//     current case, because continuing after a broken precondition produces noise.
//   * Exit code 0 only when every case passed, which is what CTest keys on.
//
// DESIGN ALTERNATIVES
//   GoogleTest/Catch2 give parameterised tests, matchers, death tests and better
//   output. In a real repository that is the right call. Here the dependency cost
//   would exceed the benefit, and in an interview you would write exactly this: a
//   few asserts and a main().
// =============================================================================
#pragma once

#include <cstdio>
#include <sstream>
#include <string>
#include <type_traits>
#include <vector>

namespace mdfeed::test {

struct Case {
    const char* name;
    void (*fn)();
};

inline std::vector<Case>& cases() {
    static std::vector<Case> storage;
    return storage;
}

inline int& case_failures() {
    static int value = 0;
    return value;
}

inline const char*& current_case() {
    static const char* value = "";
    return value;
}

struct AbortCase {};

inline void report(const char* file, int line, const std::string& message) {
    ++case_failures();
    std::printf("    FAIL %s:%d  [%s]  %s\n", file, line, current_case(), message.c_str());
}

// Enums (Status, Side, SequenceOutcome, ...) have no operator<<, and adding one for
// each would put test-only code in the library headers. Printing the underlying value
// is enough to identify which enumerator failed.
template <class T>
[[nodiscard]] auto printable(const T& value) {
    if constexpr (std::is_enum_v<T>) {
        return static_cast<long long>(static_cast<std::underlying_type_t<T>>(value));
    } else {
        return value;
    }
}

template <class A, class B>
[[nodiscard]] std::string describe(const char* expr_a, const A& a, const char* expr_b, const B& b) {
    std::ostringstream out;
    out << expr_a << " == " << expr_b << "  (left=" << printable(a) << ", right=" << printable(b)
        << ")";
    return out.str();
}

struct Registrar {
    Registrar(const char* name, void (*fn)()) { cases().push_back(Case{name, fn}); }
};

inline int run_all(const char* suite) {
    std::printf("== suite %s (%zu cases)\n", suite, cases().size());
    int failed_cases = 0;
    for (const Case& c : cases()) {
        current_case() = c.name;
        const int before = case_failures();
        try {
            c.fn();
        } catch (const AbortCase&) {
            // REQUIRE failed: the case is already reported.
        } catch (const std::exception& e) {
            report(__FILE__, __LINE__, std::string("unexpected exception: ") + e.what());
        }
        const bool passed = case_failures() == before;
        std::printf("  %-4s %s\n", passed ? "ok" : "FAIL", c.name);
        if (!passed) {
            ++failed_cases;
        }
    }
    std::printf("== suite %s: %d/%zu cases passed\n", suite, static_cast<int>(cases().size()) - failed_cases,
                cases().size());
    return failed_cases == 0 ? 0 : 1;
}

}  // namespace mdfeed::test

#define MDFEED_TEST(name)                                                        \
    static void name();                                                          \
    static const ::mdfeed::test::Registrar mdfeed_registrar_##name(#name, &name); \
    static void name()

#define CHECK(expr)                                                       \
    do {                                                                  \
        if (!(expr)) {                                                    \
            ::mdfeed::test::report(__FILE__, __LINE__, "CHECK(" #expr ")"); \
        }                                                                 \
    } while (false)

#define CHECK_EQ(a, b)                                                                        \
    do {                                                                                      \
        const auto mdfeed_lhs = (a);                                                          \
        const auto mdfeed_rhs = (b);                                                          \
        if (!(mdfeed_lhs == mdfeed_rhs)) {                                                    \
            ::mdfeed::test::report(__FILE__, __LINE__,                                        \
                                   ::mdfeed::test::describe(#a, mdfeed_lhs, #b, mdfeed_rhs)); \
        }                                                                                     \
    } while (false)

#define REQUIRE(expr)                                                         \
    do {                                                                      \
        if (!(expr)) {                                                        \
            ::mdfeed::test::report(__FILE__, __LINE__, "REQUIRE(" #expr ")");  \
            throw ::mdfeed::test::AbortCase{};                                \
        }                                                                     \
    } while (false)

#define MDFEED_TEST_MAIN(suite) \
    int main() { return ::mdfeed::test::run_all(suite); }
