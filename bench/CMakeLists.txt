# SPDX-License-Identifier: MIT
# Benchmark targets. Micro benchmarks (Google Benchmark) arrive in M1; the
# end-to-end harness (bench/e2e/run_bench.py) is independent of the C++ build.

add_executable(sbp_bench_alloc e2e/bench_stub.cpp)
target_link_libraries(sbp_bench_alloc PRIVATE sbp_core)
set_target_properties(sbp_bench_alloc PROPERTIES
    RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin")
