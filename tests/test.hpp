// test.hpp -- the entire test framework, by design under ~40 lines of code.
// Hand-rolled instead of GoogleTest to keep the zero-third-party-dependency
// claim true for the tests as well as the engine. Each tests/*.cpp is its own
// executable: TEST(name) registers a case, the main() below runs them all and
// returns the number of failed checks as the process exit code (CTest-friendly).
#pragma once
#include <cstdio>
#include <vector>

namespace lobtest {
struct Case { const char* name; void (*fn)(); };
inline std::vector<Case>& cases() { static std::vector<Case> c; return c; }
inline int failures = 0;
struct Registrar { Registrar(const char* n, void (*f)()) { cases().push_back({n, f}); } };
} // namespace lobtest

#define TEST(name)                                                          \
    static void lobtest_##name();                                           \
    static const ::lobtest::Registrar lobtest_reg_##name(#name, &lobtest_##name); \
    static void lobtest_##name()

#define CHECK(cond)                                                         \
    do { if (!(cond)) { std::printf("    FAIL %s:%d  CHECK(%s)\n",          \
        __FILE__, __LINE__, #cond); ++::lobtest::failures; } } while (0)

// REQUIRE aborts the current test case: later checks would dereference the
// thing whose existence just failed.
#define REQUIRE(cond)                                                       \
    do { if (!(cond)) { std::printf("    FAIL %s:%d  REQUIRE(%s) -- case aborted\n", \
        __FILE__, __LINE__, #cond); ++::lobtest::failures; return; } } while (0)

int main() {
    for (const auto& c : ::lobtest::cases()) {
        const int before = ::lobtest::failures;
        std::printf("[ RUN  ] %s\n", c.name);
        c.fn();
        std::printf("[ %s ] %s\n", ::lobtest::failures == before ? " OK " : "FAIL", c.name);
    }
    std::printf("%zu case(s), %d failed check(s)\n", ::lobtest::cases().size(), ::lobtest::failures);
    return ::lobtest::failures == 0 ? 0 : 1;
}
