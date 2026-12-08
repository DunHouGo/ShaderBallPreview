# SPDX-License-Identifier: MIT
# Dependency-free tests: a smoke test for the API surface and an end-to-end
# pipeline test (profiles -> detection -> sidecar -> CPU render determinism).
# A third-party framework (Catch2) is not needed at this stage.

add_executable(sbp_tests unit/m0_smoke.cpp)
target_link_libraries(sbp_tests PRIVATE sbp_core)
target_compile_definitions(sbp_tests PRIVATE
    SBP_TEST_DATA_DIR="${PROJECT_SOURCE_DIR}/tests/data")

add_executable(sbp_pipeline_tests unit/pipeline_test.cpp)
target_link_libraries(sbp_pipeline_tests PRIVATE sbp_core)
target_compile_definitions(sbp_pipeline_tests PRIVATE
    SBP_REPO_DIR="${PROJECT_SOURCE_DIR}")

add_executable(sbp_texture_tests unit/tiff_test.cpp)
target_link_libraries(sbp_texture_tests PRIVATE sbp_core)
target_compile_definitions(sbp_texture_tests PRIVATE
    SBP_TEST_DATA_DIR="${PROJECT_SOURCE_DIR}/tests/data")

add_executable(sbp_batch_tests unit/batch_test.cpp)
target_link_libraries(sbp_batch_tests PRIVATE sbp_core)

add_executable(sbp_settings_tests unit/settings_test.cpp)
target_link_libraries(sbp_settings_tests PRIVATE sbp_core)

add_executable(sbp_preset_tests unit/preset_test.cpp)
target_link_libraries(sbp_preset_tests PRIVATE sbp_core)

add_executable(sbp_detect_tests unit/detect_test.cpp)
target_link_libraries(sbp_detect_tests PRIVATE sbp_core)

add_test(NAME sbp_smoke COMMAND sbp_tests)
add_test(NAME sbp_pipeline COMMAND sbp_pipeline_tests)
add_test(NAME sbp_texture COMMAND sbp_texture_tests)
add_test(NAME sbp_batch COMMAND sbp_batch_tests)
add_test(NAME sbp_settings COMMAND sbp_settings_tests)
add_test(NAME sbp_preset COMMAND sbp_preset_tests)
add_test(NAME sbp_detect COMMAND sbp_detect_tests)
set_tests_properties(sbp_pipeline PROPERTIES TIMEOUT 120)
