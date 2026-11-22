#pragma once

#include <cmath>
#include <iostream>
#include <string>
#include <vector>

namespace tiny {

struct TestCase {
    std::string name;
    void (*fn)();
};

inline std::vector<TestCase>& registry() {
    static std::vector<TestCase> cases;
    return cases;
}

inline int& current_failures() {
    static int failures = 0;
    return failures;
}

inline int& total_checks() {
    static int checks = 0;
    return checks;
}

struct Registrar {
    Registrar(const char* name, void (*fn)()) { registry().push_back(TestCase{name, fn}); }
};

inline void record_failure(const char* file, int line, const std::string& message) {
    ++current_failures();
    std::cout << "    " << file << ":" << line << ": " << message << "\n";
}

inline int run_all_tests() {
    int failed_cases = 0;
    for (const auto& item : registry()) {
        current_failures() = 0;
        try {
            item.fn();
        } catch (const std::exception& ex) {
            record_failure("<exception>", 0, std::string("uncaught exception: ") + ex.what());
        } catch (...) {
            record_failure("<exception>", 0, "uncaught unknown exception");
        }
        if (current_failures() == 0) {
            std::cout << "[PASS] " << item.name << "\n";
        } else {
            std::cout << "[FAIL] " << item.name << " (" << current_failures()
                      << " failed check(s))\n";
            ++failed_cases;
        }
    }
    std::cout << "\n"
              << registry().size() << " test(s), " << failed_cases << " failed, " << total_checks()
              << " checks\n";
    return failed_cases == 0 ? 0 : 1;
}

inline bool check_near(double a, double b, double eps) { return std::fabs(a - b) <= eps; }

} // namespace tiny

#define TINY_DETAIL_CONCAT_INNER(a, b) a##b
#define TINY_DETAIL_CONCAT(a, b) TINY_DETAIL_CONCAT_INNER(a, b)

#define TEST_CASE(name)                                                                            \
    static void TINY_DETAIL_CONCAT(tiny_test_fn_, __LINE__)();                                     \
    static ::tiny::Registrar TINY_DETAIL_CONCAT(tiny_test_reg_, __LINE__)(                         \
        name, &TINY_DETAIL_CONCAT(tiny_test_fn_, __LINE__));                                       \
    static void TINY_DETAIL_CONCAT(tiny_test_fn_, __LINE__)()

#define CHECK(expr)                                                                                \
    do {                                                                                           \
        ++::tiny::total_checks();                                                                  \
        if (!(expr)) {                                                                             \
            ::tiny::record_failure(__FILE__, __LINE__, "CHECK failed: " #expr);                    \
        }                                                                                          \
    } while (false)

#define CHECK_EQ(a, b)                                                                             \
    do {                                                                                           \
        ++::tiny::total_checks();                                                                  \
        const auto& tiny_a = (a);                                                                  \
        const auto& tiny_b = (b);                                                                  \
        if (!(tiny_a == tiny_b)) {                                                                 \
            ::tiny::record_failure(__FILE__, __LINE__, "CHECK_EQ failed: " #a " == " #b);          \
        }                                                                                          \
    } while (false)

#define CHECK_NE(a, b)                                                                             \
    do {                                                                                           \
        ++::tiny::total_checks();                                                                  \
        const auto& tiny_a = (a);                                                                  \
        const auto& tiny_b = (b);                                                                  \
        if (tiny_a == tiny_b) {                                                                    \
            ::tiny::record_failure(__FILE__, __LINE__, "CHECK_NE failed: " #a " != " #b);          \
        }                                                                                          \
    } while (false)

#define CHECK_NEAR(a, b, eps)                                                                      \
    do {                                                                                           \
        ++::tiny::total_checks();                                                                  \
        if (!::tiny::check_near((a), (b), (eps))) {                                                \
            ::tiny::record_failure(__FILE__, __LINE__, "CHECK_NEAR failed: " #a " ~= " #b);        \
        }                                                                                          \
    } while (false)

#define TINY_TEST_MAIN()                                                                           \
    int main() { return ::tiny::run_all_tests(); }
