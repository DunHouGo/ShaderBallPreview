# SPDX-License-Identifier: MIT
# M0 ships a dependency-free smoke test so CI can verify the toolchain and the
# public header surface before any third-party test framework is introduced.
# Catch2 is added in M1 alongside the detector tests.

add_executable(sbp_tests unit/m0_smoke.cpp)
target_link_libraries(sbp_tests PRIVATE sbp_core)
target_compile_definitions(sbp_tests PRIVATE SBP_TEST_DATA_DIR="${PROJECT_SOURCE_DIR}/tests/data")

add_test(NAME sbp_tests COMMAND sbp_tests)
set_tests_properties(sbp_tests PROPERTIES TIMEOUT 60)
