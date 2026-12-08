// SPDX-License-Identifier: MIT
//
// Shared parameter block for the Metal preview kernel.
//
// Layout rules: only 4-byte scalars and arrays are used (no float3/float4),
// so the struct has identical layout under both MSL and host C++ without
// packing pragmas or alignment surprises.
//
// This header is included by pbr_preview.metal (when compiled offline) and its
// text is prepended to the kernel source at build time for runtime compilation.

#ifndef SBP_PBR_PARAMS_H
#define SBP_PBR_PARAMS_H

#define SBP_SLOT_COUNT 8

struct SbpPbrParams {
    float eye[4];
    float forward[4];
    float right[4];
    float up[4];

    float key_dir[4];
    float fill_dir[4];
    float rim_dir[4];
    float bg_color[4];

    float tan_half_fov;
    float aspect;
    float tiling;
    float normal_strength;

    float height_strength;
    float exposure;
    float env_rotation;
    float key_intensity;

    float fill_intensity;
    float env_intensity;
    float floor_y;
    float height_texel_w;   // 1 / height-map width
    float height_texel_h;   // 1 / height-map height

    int width;
    int height;
    int grid;
    int tonemap;      // 0 aces, 1 agx, 2 reinhard, 3 linear

    int background;   // 0 gradient, 1 solid, 2 transparent
    int floor_on;
    int spec_gloss;
    int share_arm;    // 1 when roughness and metallic reference the same texture

    int slot_chan[SBP_SLOT_COUNT];    // -1 = use R, 0..3 = RGBA channel, -999 = slot unused
    int slot_flags[SBP_SLOT_COUNT];   // bit0 = flip green (DirectX normals)

    int env_mode;        // 0 = analytic rig, 1 = equirect environment map
    int env_levels;      // mip levels uploaded for the environment
    float env_lod_scale; // env_levels - 1
    float ambient;       // flat ambient added to the diffuse term
    float key_size;      // key source angular radius (radians)
    float rim_intensity; // rim softbox multiplier (analytic rig)
    float key_color[4];
    float fill_color[4];
    float debug_rough;   // >= 0 forces roughness (diagnostics)
};

#endif  // SBP_PBR_PARAMS_H
