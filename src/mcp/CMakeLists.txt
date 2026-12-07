# SPDX-License-Identifier: MIT
# MCP stdio server. Transport: JSON-RPC 2.0 over stdio, newline-delimited.
# Tools exposed (see docs/DEVELOPMENT_PLAN.md §7):
#   sbp_version, sbp_list_backends, sbp_detect_materials,
#   sbp_read_pbr_config, sbp_write_pbr_config,
#   sbp_render_preview, sbp_batch_render

message(STATUS "SBP_BUILD_MCP=ON: MCP stdio server target is scheduled for M4")
