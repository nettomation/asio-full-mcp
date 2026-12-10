// Copyright 2026 Ocenasek Labs, s.r.o.
// SPDX-License-Identifier: Apache-2.0

#include "asio_full_mcp/testing/test_framework.hpp"

// Drives every TEST_CASE registered (across all linked test_*.cpp files)
// and exits with a non-zero status if any assertion failed, so this binary
// integrates cleanly with CI / `ctest` / `make test`-style invocations.
int main() {
    int failures = asio_full_mcp::testing::TestRegistry::instance().run_all();
    return failures == 0 ? 0 : 1;
}
