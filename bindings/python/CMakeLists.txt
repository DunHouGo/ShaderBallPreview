# SPDX-License-Identifier: MIT
# pybind11 module target lands in M4: `import sbp` mirrors the C++ facade in
# include/sbp/api.hpp one-to-one. Intentionally a no-op until then so that
# `-DSBP_BUILD_PYTHON=ON` never produces a half-configured build.
#
# M4 will add:
#   pybind11_add_module(sbp_module sbp_module.cpp pbr_bindings.cpp render_bindings.cpp)
#   target_link_libraries(sbp_module PRIVATE sbp_core)

message(STATUS "SBP_BUILD_PYTHON=ON: pybind11 module target is scheduled for M4")
