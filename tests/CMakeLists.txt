# SPDX-License-Identifier: MIT
# Dependency-free tests: a smoke test for the API surface, an end-to-end
# pipeline test (detection -> sidecar -> render determinism) and a
# GPU parity test (CPU image against the platform GPU backend).
# A third-party framework (Catch2) is not needed at this stage.

# Every test binary gets the project warning flags: they also carry UTF-8
# sources that MSVC has to be told to read as UTF-8.
function(sbp_test name source)
    add_executable(${name} ${source})
    target_link_libraries(${name} PRIVATE sbp_core sbp_flags)
    if(ARGN)
        target_compile_definitions(${name} PRIVATE ${ARGN})
    endif()
endfunction()

sbp_test(sbp_tests unit/m0_smoke.cpp
    SBP_EXPECTED_VERSION="${PROJECT_VERSION}")

sbp_test(sbp_pipeline_tests unit/pipeline_test.cpp
    SBP_REPO_DIR="${PROJECT_SOURCE_DIR}")
target_include_directories(sbp_pipeline_tests PRIVATE "${PROJECT_SOURCE_DIR}/src/render")

sbp_test(sbp_texture_tests unit/tiff_test.cpp
    SBP_TEST_DATA_DIR="${PROJECT_SOURCE_DIR}/tests/data")

sbp_test(sbp_batch_tests unit/batch_test.cpp)

sbp_test(sbp_settings_tests unit/settings_test.cpp)

sbp_test(sbp_preset_tests unit/preset_test.cpp)

sbp_test(sbp_detect_tests unit/detect_test.cpp)

# Pure string work: the matcher is exercised without touching the filesystem.
sbp_test(sbp_match_tests unit/match_test.cpp)

sbp_test(sbp_output_name_tests unit/output_name_test.cpp)

sbp_test(sbp_gpu_tests unit/gpu_test.cpp
    SBP_REPO_DIR="${PROJECT_SOURCE_DIR}")

add_test(NAME sbp_smoke COMMAND sbp_tests)
add_test(NAME sbp_pipeline COMMAND sbp_pipeline_tests)
add_test(NAME sbp_texture COMMAND sbp_texture_tests)
add_test(NAME sbp_batch COMMAND sbp_batch_tests)
add_test(NAME sbp_settings COMMAND sbp_settings_tests)
add_test(NAME sbp_preset COMMAND sbp_preset_tests)
add_test(NAME sbp_detect COMMAND sbp_detect_tests)
add_test(NAME sbp_gpu COMMAND sbp_gpu_tests)
add_test(NAME sbp_match COMMAND sbp_match_tests)
add_test(NAME sbp_output_name COMMAND sbp_output_name_tests)
set_tests_properties(sbp_pipeline PROPERTIES TIMEOUT 120)
set_tests_properties(sbp_gpu PROPERTIES TIMEOUT 180)
