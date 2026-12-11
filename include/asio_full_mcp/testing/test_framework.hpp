// Copyright 2026 Ocenasek Labs, s.r.o.
// SPDX-License-Identifier: Apache-2.0

#pragma once

// ============================================================================
// Minimal header-only test framework.
//
// No external dependencies (no Catch2/GoogleTest fetch needed) - just a
// REQUIRE()/CHECK() macro pair and a self-registering TEST_CASE macro,
// similar in spirit to Catch2 but intentionally tiny. Each TEST_CASE
// registers itself with a global TestRegistry at static-init time; the
// test binary's main() (see test_main.cpp) runs every registered case and
// reports a pass/fail summary, exiting non-zero if anything failed.
// ============================================================================

#include <chrono>
#include <cstdlib>
#include <exception>
#include <functional>
#include <iostream>
#include <sstream>
#include <string>
#include <vector>

namespace asio_full_mcp::testing {

struct AssertionFailure {
    std::string message;
};

class TestRegistry {
public:
    using TestFn = std::function<void()>;

    static TestRegistry& instance() {
        static TestRegistry registry;
        return registry;
    }

    void add(std::string name, TestFn fn) {
        tests_.emplace_back(std::move(name), std::move(fn));
    }

    // Runs every registered test case, printing a PASS/FAIL line for each.
    // Returns the number of failed test cases.
    int run_all() const {
        int failures = 0;
        const char* filter = std::getenv("MCP_TEST_FILTER");
        // MCP_TEST_TRACE: each name on unbuffered stderr before the case
        // runs, so a crash (which loses buffered stdout) names its case.
        const bool trace = std::getenv("MCP_TEST_TRACE") != nullptr;
        std::size_t run = 0;
        for (const auto& [name, fn] : tests_) {
            if (filter && *filter && name.find(filter) == std::string::npos) continue;
            ++run;
            if (trace) std::cerr << "[RUN ] " << name << std::endl;
            const auto started = std::chrono::steady_clock::now();
            try {
                fn();
                std::cout << "[PASS] " << name << "\n";
                if (trace) {
                    std::cerr << "[ OK ] " << std::chrono::duration_cast<std::chrono::milliseconds>(
                                                  std::chrono::steady_clock::now() - started).count()
                              << " ms" << std::endl;
                }
            } catch (const AssertionFailure& af) {
                std::cout << "[FAIL] " << name << " - " << af.message << "\n";
                ++failures;
            } catch (const std::exception& e) {
                std::cout << "[FAIL] " << name << " - unexpected exception: " << e.what() << "\n";
                ++failures;
            } catch (...) {
                std::cout << "[FAIL] " << name << " - unknown exception\n";
                ++failures;
            }
        }
        std::cout << "\n" << (run - failures) << "/" << run
                  << " test case(s) passed.\n";
        return failures;
    }

private:
    std::vector<std::pair<std::string, TestFn>> tests_;
};

struct Registrar {
    Registrar(const char* name, TestRegistry::TestFn fn) {
        TestRegistry::instance().add(name, std::move(fn));
    }
};

} // namespace asio_full_mcp::testing

#define ASIO_FULL_MCP_TEST_CONCAT_INNER(a, b) a##b
#define ASIO_FULL_MCP_TEST_CONCAT(a, b) ASIO_FULL_MCP_TEST_CONCAT_INNER(a, b)

#define TEST_CASE(name) \
    static void ASIO_FULL_MCP_TEST_CONCAT(asio_full_mcp_test_case_, __LINE__)(); \
    static ::asio_full_mcp::testing::Registrar ASIO_FULL_MCP_TEST_CONCAT(asio_full_mcp_test_registrar_, __LINE__)( \
        name, ASIO_FULL_MCP_TEST_CONCAT(asio_full_mcp_test_case_, __LINE__)); \
    static void ASIO_FULL_MCP_TEST_CONCAT(asio_full_mcp_test_case_, __LINE__)()

#define REQUIRE(cond) \
    do { \
        if (!(cond)) { \
            std::ostringstream asio_full_mcp_test_oss; \
            asio_full_mcp_test_oss << "REQUIRE(" #cond ") failed at " << __FILE__ << ":" << __LINE__; \
            throw ::asio_full_mcp::testing::AssertionFailure{asio_full_mcp_test_oss.str()}; \
        } \
    } while (0)

#define REQUIRE_FALSE(cond) REQUIRE(!(cond))

#define REQUIRE_EQ(a, b) \
    do { \
        if (!((a) == (b))) { \
            std::ostringstream asio_full_mcp_test_oss; \
            asio_full_mcp_test_oss << "REQUIRE_EQ(" #a ", " #b ") failed at " << __FILE__ << ":" << __LINE__; \
            throw ::asio_full_mcp::testing::AssertionFailure{asio_full_mcp_test_oss.str()}; \
        } \
    } while (0)
