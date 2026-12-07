// SPDX-License-Identifier: MIT
#include "environment.hpp"

#include <algorithm>
#include <cmath>
#include <cstring>

namespace sbp {

namespace {

constexpr float kPi = 3.14159265358979f;

inline float clampf(float v, float lo, float hi) { return v < lo ? lo : (v > hi ? hi : v); }

/// Equirect mapping: u wraps around Y, v runs from +Y (top) to -Y.
void dir_to_uv(const float dir[3], float* u, float* v) {
    const float x = dir[0];
    const float y = clampf(dir[1], -1.0f, 1.0f);
    const float z = dir[2];
    *u = 0.5f + std::atan2(z, x) / (2.0f * kPi);
    *v = std::acos(y) / kPi;
}

void texel(const EnvLevel& level, int x, int y, float* out_rgb) {
    const int width = level.width;
    const int height = level.height;
    x %= width;
    if (x < 0) x += width;
    y = std::clamp(y, 0, height - 1);   // clamp at the poles
    const std::size_t idx =
        (static_cast<std::size_t>(y) * static_cast<std::size_t>(width) +
         static_cast<std::size_t>(x)) *
        4u;
    out_rgb[0] = level.rgba[idx + 0];
    out_rgb[1] = level.rgba[idx + 1];
    out_rgb[2] = level.rgba[idx + 2];
}

/// Bilinear lookup with horizontal wrap and vertical clamp.
void sample_level(const EnvLevel& level, float u, float v, float* out_rgb) {
    if (level.empty()) {
        out_rgb[0] = out_rgb[1] = out_rgb[2] = 0.0f;
        return;
    }
    u -= std::floor(u);
    v = clampf(v, 0.0f, 1.0f);

    const float fx = u * static_cast<float>(level.width) - 0.5f;
    const float fy = v * static_cast<float>(level.height) - 0.5f;
    const int x0 = static_cast<int>(std::floor(fx));
    const int y0 = static_cast<int>(std::floor(fy));
    const float tx = fx - static_cast<float>(x0);
    const float ty = fy - static_cast<float>(y0);

    float c00[3];
    float c10[3];
    float c01[3];
    float c11[3];
    texel(level, x0, y0, c00);
    texel(level, x0 + 1, y0, c10);
    texel(level, x0, y0 + 1, c01);
    texel(level, x0 + 1, y0 + 1, c11);
    for (int i = 0; i < 3; ++i) {
        const float top = c00[i] * (1.0f - tx) + c10[i] * tx;
        const float bottom = c01[i] * (1.0f - tx) + c11[i] * tx;
        out_rgb[i] = top * (1.0f - ty) + bottom * ty;
    }
}

EnvLevel downsample(const EnvLevel& source) {
    EnvLevel out;
    out.width = std::max(source.width / 2, 1);
    out.height = std::max(source.height / 2, 1);
    out.rgba.assign(static_cast<std::size_t>(out.width) * static_cast<std::size_t>(out.height) * 4u,
                    0.0f);
    for (int y = 0; y < out.height; ++y) {
        for (int x = 0; x < out.width; ++x) {
            float acc[3] = {0.0f, 0.0f, 0.0f};
            for (int dy = 0; dy < 2; ++dy) {
                for (int dx = 0; dx < 2; ++dx) {
                    float c[3];
                    texel(source, x * 2 + dx, y * 2 + dy, c);
                    acc[0] += c[0];
                    acc[1] += c[1];
                    acc[2] += c[2];
                }
            }
            const std::size_t idx = (static_cast<std::size_t>(y) * static_cast<std::size_t>(out.width) +
                                     static_cast<std::size_t>(x)) * 4u;
            out.rgba[idx + 0] = acc[0] * 0.25f;
            out.rgba[idx + 1] = acc[1] * 0.25f;
            out.rgba[idx + 2] = acc[2] * 0.25f;
            out.rgba[idx + 3] = 1.0f;
        }
    }
    return out;
}

/// Cosine-weighted hemisphere convolution of the base level.
EnvLevel build_irradiance(const EnvLevel& base, int width, int height) {
    EnvLevel out;
    out.width = width;
    out.height = height;
    out.rgba.assign(static_cast<std::size_t>(width) * static_cast<std::size_t>(height) * 4u, 0.0f);

    constexpr int kAzimuth = 8;
    constexpr int kElevation = 6;

    for (int y = 0; y < height; ++y) {
        for (int x = 0; x < width; ++x) {
            const float u = (static_cast<float>(x) + 0.5f) / static_cast<float>(width);
            const float v = (static_cast<float>(y) + 0.5f) / static_cast<float>(height);
            const float phi = (u - 0.5f) * 2.0f * kPi;
            const float theta = v * kPi;
            const float normal[3] = {std::sin(theta) * std::cos(phi), std::cos(theta),
                                     std::sin(theta) * std::sin(phi)};

            // Tangent frame around the normal.
            float tangent[3] = {-std::sin(phi), 0.0f, std::cos(phi)};
            if (std::fabs(normal[1]) > 0.999f) {
                tangent[0] = 1.0f;
                tangent[2] = 0.0f;
            }
            float bitangent[3] = {normal[1] * tangent[2] - normal[2] * tangent[1],
                                  normal[2] * tangent[0] - normal[0] * tangent[2],
                                  normal[0] * tangent[1] - normal[1] * tangent[0]};

            float acc[3] = {0.0f, 0.0f, 0.0f};
            float weight_sum = 0.0f;
            for (int j = 0; j < kElevation; ++j) {
                const float theta_s = (static_cast<float>(j) + 0.5f) / kElevation * (kPi * 0.5f);
                const float cos_t = std::cos(theta_s);
                const float sin_t = std::sin(theta_s);
                for (int i = 0; i < kAzimuth; ++i) {
                    const float phi_s = (static_cast<float>(i) + 0.5f) / kAzimuth * (2.0f * kPi);
                    const float dir[3] = {tangent[0] * sin_t * std::cos(phi_s) +
                                              bitangent[0] * sin_t * std::sin(phi_s) + normal[0] * cos_t,
                                          tangent[1] * sin_t * std::cos(phi_s) +
                                              bitangent[1] * sin_t * std::sin(phi_s) + normal[1] * cos_t,
                                          tangent[2] * sin_t * std::cos(phi_s) +
                                              bitangent[2] * sin_t * std::sin(phi_s) + normal[2] * cos_t};
                    const float weight = cos_t * sin_t;
                    float uu = 0.0f;
                    float vv = 0.0f;
                    dir_to_uv(dir, &uu, &vv);
                    float c[3];
                    sample_level(base, uu, vv, c);
                    acc[0] += c[0] * weight;
                    acc[1] += c[1] * weight;
                    acc[2] += c[2] * weight;
                    weight_sum += weight;
                }
            }
            const std::size_t idx = (static_cast<std::size_t>(y) * static_cast<std::size_t>(width) +
                                     static_cast<std::size_t>(x)) * 4u;
            const float inv = weight_sum > 0.0f ? 1.0f / weight_sum : 0.0f;
            out.rgba[idx + 0] = acc[0] * inv;
            out.rgba[idx + 1] = acc[1] * inv;
            out.rgba[idx + 2] = acc[2] * inv;
            out.rgba[idx + 3] = 1.0f;
        }
    }
    return out;
}

}  // namespace

void Environment::clear() {
    valid = false;
    source_path.clear();
    error.clear();
    levels.clear();
    irradiance = EnvLevel{};
}

void Environment::sample_specular(const float dir[3], float roughness, float out_rgb[3]) const {
    if (levels.empty()) {
        out_rgb[0] = out_rgb[1] = out_rgb[2] = 0.0f;
        return;
    }
    float u = 0.0f;
    float v = 0.0f;
    dir_to_uv(dir, &u, &v);

    const float lod = clampf(roughness, 0.0f, 1.0f) * max_lod();
    const int lod0 = static_cast<int>(std::floor(lod));
    const int lod1 = std::min(lod0 + 1, static_cast<int>(levels.size()) - 1);
    const float t = lod - static_cast<float>(lod0);

    float a[3];
    float b[3];
    sample_level(levels[static_cast<std::size_t>(lod0)], u, v, a);
    sample_level(levels[static_cast<std::size_t>(lod1)], u, v, b);
    for (int i = 0; i < 3; ++i) out_rgb[i] = a[i] * (1.0f - t) + b[i] * t;
}

void Environment::sample_irradiance(const float normal[3], float out_rgb[3]) const {
    if (irradiance.empty()) {
        out_rgb[0] = out_rgb[1] = out_rgb[2] = 0.0f;
        return;
    }
    float u = 0.0f;
    float v = 0.0f;
    dir_to_uv(normal, &u, &v);
    sample_level(irradiance, u, v, out_rgb);
}

bool load_environment(const std::string& path, Environment& out, std::string& error) {
    out.clear();
    out.source_path = path;

    Texture2D image;
    std::string decode_error;
    if (!image.load(path, ColorSpace::Linear, decode_error)) {
        error = decode_error;
        out.error = decode_error;
        return false;
    }
    if (image.width < 8 || image.height < 4) {
        error = "environment image is too small";
        out.error = error;
        return false;
    }

    EnvLevel base;
    base.width = image.width;
    base.height = image.height;
    base.rgba = image.data;   // RGBA float, linear
    out.levels.push_back(std::move(base));

    // Roughness chain: box-downsample until 8 px wide.
    while (out.levels.back().width > 8 && out.levels.size() < 8) {
        out.levels.push_back(downsample(out.levels.back()));
    }

    out.irradiance = build_irradiance(out.levels.front(), 32, 16);
    out.valid = true;
    return true;
}

}  // namespace sbp
