// SPDX-License-Identifier: MIT
//
// M0 smoke test: verifies the toolchain, the Result<T> contract and the
// backend registry contract. Replaced by Catch2 suites in M1.

#include <algorithm>
#include <cstdio>
#include <string>

#include "sbp/api.hpp"

namespace {

int g_failures = 0;

void check(bool condition, const char* what) {
    if (!condition) {
        std::fprintf(stderr, "FAIL: %s\n", what);
        ++g_failures;
    } else {
        std::printf("ok   : %s\n", what);
    }
}

}  // namespace

int main() {
    const auto info = sbp::version_info();
    check(info.version == SBP_EXPECTED_VERSION, "version matches the CMake project version");
    check(info.version == sbp::kVersion, "version matches compile-time constant");

    const sbp::Result<int> good{42};
    check(good.ok() && good.value() == 42, "Result<int> holds a value");

    const sbp::Result<int> bad{sbp::make_error(sbp::ErrorCode::NotFound, "missing", "x.png")};
    check(!bad.ok(), "Result<int> reports failure");
    check(bad.error().code == sbp::ErrorCode::NotFound, "error code is preserved");

    const auto names = sbp::available_backends();
    check(!names.empty(), "backends list is never empty");

    const sbp::BackendSelection sel;
    const auto backend = sbp::create_backend(sel);
    check(backend.ok(), "a render backend is instantiable (GPU-first, CPU fallback)");
    if (backend.ok()) {
        const std::string backend_name = backend.value()->name();
        // Platform-agnostic: whatever the host offers is fine, but the picked
        // backend must be one the registry advertises.
        check(std::find(names.begin(), names.end(), backend_name) != names.end(),
              "selection resolves to a compiled backend (GPU first, CPU fallback)");
    }

    if (g_failures == 0) {
        std::printf("\nall smoke checks passed\n");
        return 0;
    }
    std::fprintf(stderr, "\n%d check(s) failed\n", g_failures);
    return 1;
}
