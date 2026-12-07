// SPDX-License-Identifier: MIT
#pragma once

#include <string>
#include <vector>

#include "sbp/render/image_io.hpp"

namespace sbp {

/// One level of the prefiltered environment chain (RGBA float, linear).
struct EnvLevel {
    int width = 0;
    int height = 0;
    std::vector<float> rgba;

    [[nodiscard]] bool empty() const noexcept { return rgba.empty(); }
};

/// Equirectangular environment, prefiltered once on the CPU so both backends
/// sample identical data. Filtering is a box-downsample mip chain rather than a
/// true GGX convolution: adequate for a preview and cheap to build.
struct Environment {
    bool valid = false;
    std::string source_path;
    std::string error;

    std::vector<EnvLevel> levels;   // [0] base, then progressively blurred
    EnvLevel irradiance;            // 32x16 cosine-convolved map (irradiance / PI)

    void clear();

    /// Specular lookup. `dir` is a unit vector with environment rotation applied.
    void sample_specular(const float dir[3], float roughness, float out_rgb[3]) const;

    /// Diffuse lookup by surface normal (rotation applied by the caller).
    void sample_irradiance(const float normal[3], float out_rgb[3]) const;

    [[nodiscard]] float max_lod() const {
        return levels.size() > 1 ? static_cast<float>(levels.size() - 1) : 0.0f;
    }
};

/// Loads an equirect image (HDR / EXR / PNG / JPG) and builds the prefiltered
/// chain. Returns false with `error` set when the file cannot be decoded.
[[nodiscard]] bool load_environment(const std::string& path, Environment& out, std::string& error);

}  // namespace sbp
