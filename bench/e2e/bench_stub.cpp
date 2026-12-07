// SPDX-License-Identifier: MIT
//
// Placeholder so the bench build target exists from M0. Real benchmarks land
// in M5; see docs/BENCHMARK_PLAN.md for the scenario matrix and budgets.

#include <cstdio>

#include "sbp/api.hpp"

int main() {
    std::printf("{\"bench\":\"placeholder\",\"version\":\"%s\",\"note\":"
                "\"real benchmarks land in M5\"}\n",
                sbp::kVersion);
    return 0;
}
