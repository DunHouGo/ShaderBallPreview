// SPDX-License-Identifier: MIT
//
// CPU preview backend.
//
// Scope: deterministic, dependency-free shader-ball preview for machines without
// a usable GPU (CI, servers, VMs) and for pixel-level regression testing of the
// shading terms. It is a supersampled analytic renderer, not a path tracer:
// one bounce, GGX direct lighting from two analytic lights, plus a procedural
// studio environment for image-based diffuse/specular terms.

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <memory>
#include <string>
#include <thread>
#include <unordered_map>
#include <vector>

#include "sbp/core/log.hpp"
#include "environment.hpp"
#include "material_textures.hpp"
#include "sbp/render/backend.hpp"
#include "sbp/render/image_io.hpp"

namespace sbp {

namespace {

constexpr float kPi = 3.14159265358979323846f;
constexpr float kSphereRadius = 1.0f;
constexpr float kFloorY = -1.0f;

// ----------------------------------------------------------------------------- math

struct Vec3 {
    float x = 0.0f;
    float y = 0.0f;
    float z = 0.0f;

    Vec3() = default;
    Vec3(float xx, float yy, float zz) : x(xx), y(yy), z(zz) {}
    explicit Vec3(float s) : x(s), y(s), z(s) {}
};

inline Vec3 operator+(const Vec3& a, const Vec3& b) { return {a.x + b.x, a.y + b.y, a.z + b.z}; }
inline Vec3 operator-(const Vec3& a, const Vec3& b) { return {a.x - b.x, a.y - b.y, a.z - b.z}; }
inline Vec3 operator*(const Vec3& a, float s) { return {a.x * s, a.y * s, a.z * s}; }
inline Vec3 operator*(const Vec3& a, const Vec3& b) { return {a.x * b.x, a.y * b.y, a.z * b.z}; }
inline Vec3& operator+=(Vec3& a, const Vec3& b) {
    a.x += b.x;
    a.y += b.y;
    a.z += b.z;
    return a;
}

inline float dot(const Vec3& a, const Vec3& b) { return a.x * b.x + a.y * b.y + a.z * b.z; }
inline Vec3 cross(const Vec3& a, const Vec3& b) {
    return {a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x};
}
inline float length(const Vec3& v) { return std::sqrt(dot(v, v)); }
inline Vec3 normalize(const Vec3& v) {
    const float len = length(v);
    return len > 1e-8f ? v * (1.0f / len) : Vec3(0.0f, 0.0f, 1.0f);
}
inline Vec3 reflect_dir(const Vec3& v, const Vec3& n) { return v - n * (2.0f * dot(v, n)); }
inline float clampf(float v, float lo, float hi) { return v < lo ? lo : (v > hi ? hi : v); }
inline float mixf(float a, float b, float t) { return a + (b - a) * t; }
inline Vec3 mixv(const Vec3& a, const Vec3& b, float t) { return a * (1.0f - t) + b * t; }
inline float smoothstepf(float e0, float e1, float x) {
    const float t = clampf((x - e0) / (e1 - e0 + 1e-8f), 0.0f, 1.0f);
    return t * t * (3.0f - 2.0f * t);
}
inline float radians(float deg) { return deg * (kPi / 180.0f); }

/// Deterministic jitter for the sample grid: no RNG state, no thread coupling.
inline float jitter(int index, int salt) {
    std::uint32_t h = static_cast<std::uint32_t>(index) * 0x9E3779B9u +
                      static_cast<std::uint32_t>(salt) * 0x85EBCA6Bu;
    h ^= h >> 15;
    h *= 0x2C1B3C6Du;
    h ^= h >> 12;
    return static_cast<float>(h & 0xFFFFFFu) / static_cast<float>(0xFFFFFF);
}

// ----------------------------------------------------------------------------- environment

struct EnvRig {
    Vec3 key_dir;
    Vec3 fill_dir;
    Vec3 rim_dir;
    float rotation = 0.0f;   // radians

    [[nodiscard]] Vec3 rotate(const Vec3& d) const {
        if (rotation == 0.0f) return d;
        const float c = std::cos(-rotation);
        const float s = std::sin(-rotation);
        return {d.x * c + d.z * s, d.y, -d.x * s + d.z * c};
    }
};

/// Procedural studio: vertical gradient plus three soft boxes.
/// width_mul widens every lobe (roughness-dependent, mirrors the MSL kernel).
inline Vec3 env_color(const EnvRig& rig, const Vec3& dir, float lobe_scale,
                      float width_mul) {
    const Vec3 d = rig.rotate(dir);

    const float t = smoothstepf(-0.55f, 0.95f, d.y);
    Vec3 base = mixv(Vec3(0.055f, 0.058f, 0.065f), Vec3(0.42f, 0.45f, 0.50f), t);

    auto lobe = [&](const Vec3& center, float width, float gain, const Vec3& tint) {
        const float c = clampf(dot(d, center), -1.0f, 1.0f);
        const float angle = std::acos(c);
        const float w = angle / (width * width_mul);
        return tint * (gain * std::exp(-w * w));
    };

    base += lobe(rig.key_dir, 0.34f, 9.0f, Vec3(1.0f, 0.94f, 0.86f)) * lobe_scale;
    base += lobe(rig.fill_dir, 0.55f, 2.1f, Vec3(0.62f, 0.74f, 1.0f)) * lobe_scale;
    base += lobe(rig.rim_dir, 0.30f, 2.6f, Vec3(1.0f, 0.86f, 0.72f)) * lobe_scale;
    return base;
}

// ----------------------------------------------------------------------------- material

using Slot = TextureSlot;

float slot_scalar(const Slot& slot, float u, float v, float fallback) {
    if (!slot.valid()) return fallback;
    float c[4];
    slot.tex->sample(u, v, c);
    const float value = slot.channel >= 0 ? c[slot.channel] : c[0];
    return clampf(value, 0.0f, 1.0f);
}

Vec3 slot_rgb(const Slot& slot, float u, float v, const Vec3& fallback) {
    if (!slot.valid()) return fallback;
    float c[4];
    slot.tex->sample(u, v, c);
    return {c[0], c[1], c[2]};
}

// ----------------------------------------------------------------------------- shading

struct Surface {
    Vec3 p;
    Vec3 n;
    Vec3 t;
    Vec3 b;
    float u = 0.0f;
    float v = 0.0f;
    bool is_floor = false;
};

inline float distribution_ggx(float ndoth, float alpha) {
    const float a2 = alpha * alpha;
    const float d = ndoth * ndoth * (a2 - 1.0f) + 1.0f;
    return a2 / (kPi * d * d + 1e-7f);
}

inline float geometry_schlick(float ndotv, float k) { return ndotv / (ndotv * (1.0f - k) + k); }

inline float geometry_smith(float ndotv, float ndotl, float roughness) {
    const float k = (roughness + 1.0f) * (roughness + 1.0f) / 8.0f;
    return geometry_schlick(ndotv, k) * geometry_schlick(ndotl, k);
}

inline Vec3 fresnel_schlick(const Vec3& f0, float cos_theta) {
    const float f = std::pow(1.0f - clampf(cos_theta, 0.0f, 1.0f), 5.0f);
    return f0 + (Vec3(1.0f) - f0) * f;
}

/// Direct lighting from one analytic light (directional).
inline Vec3 shade_direct(const Vec3& n, const Vec3& v, const Vec3& l, const Vec3& radiance,
                         const Vec3& diffuse, const Vec3& f0, float roughness) {
    const float ndotl = dot(n, l);
    if (ndotl <= 0.0f) return Vec3(0.0f);
    const float ndotv = clampf(dot(n, v), 1e-4f, 1.0f);
    const Vec3 h = normalize(l + v);
    const float ndoth = clampf(dot(n, h), 0.0f, 1.0f);
    const float vdoth = clampf(dot(v, h), 0.0f, 1.0f);
    const float alpha = std::max(roughness * roughness, 1e-4f);

    const float d = distribution_ggx(ndoth, alpha);
    const float g = geometry_smith(ndotv, ndotl, roughness);
    const Vec3 f = fresnel_schlick(f0, vdoth);
    const Vec3 spec = f * (d * g / (4.0f * ndotv * ndotl + 1e-6f));

    const Vec3 kd = (Vec3(1.0f) - f) * diffuse;
    return (kd * (1.0f / kPi) + spec) * radiance * ndotl;
}

}  // namespace

// ----------------------------------------------------------------------------- backend

class CpuBackend final : public IRenderBackend {
public:
    [[nodiscard]] const char* name() const noexcept override { return "cpu"; }
    [[nodiscard]] bool is_gpu() const noexcept override { return false; }

    [[nodiscard]] Result<std::string> device_info() const override {
        return std::string("CPU: supersampled analytic shader ball (") +
               std::to_string(std::thread::hardware_concurrency()) + " threads)";
    }

    [[nodiscard]] Result<bool> prepare(const MaterialSet& material,
                                      const RenderSettings& settings) override {
        material_ = material;
        std::string error;
        if (!resolve_material_textures(material_, textures_, error)) {
            return make_error(ErrorCode::IoError, error, material_.name);
        }

        // Environment maps are per-render settings, not per material; load once
        // and keep it for the life of the backend instance.
        const std::string& env_path = settings.lighting.envmap_path;
        if (!env_path.empty() && env_path != env_loaded_path_) {
            Environment loaded;
            std::string env_error;
            if (load_environment(env_path, loaded, env_error)) {
                env_ = std::move(loaded);
            } else {
                env_.clear();
                textures_.warnings.push_back("environment-unreadable: " + env_path + " (" +
                                             env_error + ")");
            }
            env_loaded_path_ = env_path;
        } else if (env_path.empty()) {
            env_.clear();
            env_loaded_path_.clear();
        }
        return true;
    }

    [[nodiscard]] Result<PreviewResult> render(const RenderSettings& settings) override {
        if (settings.width == 0 || settings.height == 0) {
            return make_error(ErrorCode::InvalidArgument, "zero-sized render target", "render");
        }
        const std::uint32_t width = std::min<std::uint32_t>(settings.width, 8192);
        const std::uint32_t height = std::min<std::uint32_t>(settings.height, 8192);
        const std::uint32_t spp = std::clamp<std::uint32_t>(settings.spp, 1, 64);
        const int grid = std::max(1, static_cast<int>(std::lround(std::sqrt(static_cast<double>(spp)))));

        ScopedTimer timer;
        ImageBuffer image;
        image.width = width;
        image.height = height;
        image.format = ImageBuffer::Format::Rgba8;
        image.pixels.assign(static_cast<std::size_t>(width) * height * 4u, 0u);

        // Camera
        const float yaw = radians(settings.camera.yaw_deg);
        const float pitch = radians(settings.camera.pitch_deg);
        const float dist = 4.8f * std::max(settings.camera.distance_scale, 0.2f);
        const Vec3 eye(std::sin(yaw) * std::cos(pitch) * dist, std::sin(pitch) * dist,
                       std::cos(yaw) * std::cos(pitch) * dist);
        const Vec3 forward = normalize(Vec3(0.0f) - eye);
        const Vec3 right = normalize(cross(forward, Vec3(0.0f, 1.0f, 0.0f)));
        const Vec3 up = cross(right, forward);
        const float tan_half = std::tan(radians(settings.camera.fov_y_deg) * 0.5f);
        const float aspect = static_cast<float>(width) / static_cast<float>(height);

        EnvRig rig;
        rig.key_dir = normalize(Vec3(std::cos(radians(settings.lighting.key_elevation_deg)) *
                                         std::cos(radians(settings.lighting.key_azimuth_deg)),
                                     std::sin(radians(settings.lighting.key_elevation_deg)),
                                     std::cos(radians(settings.lighting.key_elevation_deg)) *
                                         std::sin(radians(settings.lighting.key_azimuth_deg))));
        rig.fill_dir = normalize(Vec3(-rig.key_dir.x * 0.75f, 0.25f, -rig.key_dir.z * 0.75f));
        rig.rim_dir = normalize(Vec3(rig.key_dir.z, 0.45f, -rig.key_dir.x));
        rig.rotation = radians(settings.lighting.env_rotation_deg);

        const Vec3 key_radiance = Vec3(settings.lighting.key_color[0],
                                       settings.lighting.key_color[1],
                                       settings.lighting.key_color[2]) *
                                  (settings.lighting.key_intensity * 3.1f);
        const Vec3 fill_radiance = Vec3(settings.lighting.fill_color[0],
                                        settings.lighting.fill_color[1],
                                        settings.lighting.fill_color[2]) *
                                   (settings.lighting.fill_intensity * 1.6f);
        const float key_size = radians(std::max(settings.lighting.key_size_deg, 0.0f));
        const float ambient = settings.lighting.ambient;
        const bool use_env_map = env_.valid && !env_loaded_path_.empty();
        const float env_rotation = radians(settings.lighting.env_rotation_deg);
        const float env_intensity = settings.lighting.env_intensity;
        const float tiling = std::max(settings.tiling, 0.05f);
        const float exposure = std::pow(2.0f, settings.exposure);

        const MaterialTextures& mat = textures_;
        const bool floor_on = settings.lighting.ground_plane;

        // Backdrop in *display* space (sRGB, 0..1). It bypasses exposure and
        // tonemapping: a solid colour must come out as the exact colour asked for.
        auto backdrop = [&](const Vec3& d) -> Vec3 {
            if (settings.background == BgMode::Solid) {
                return Vec3(settings.bg_color[0], settings.bg_color[1], settings.bg_color[2]);
            }
            const float t = smoothstepf(-0.6f, 0.8f, d.y);
            return mixv(Vec3(0.043f, 0.047f, 0.055f), Vec3(0.165f, 0.180f, 0.212f), t);
        };

        auto encode_srgb = [](float x) {
            const float v = clampf(x, 0.0f, 1.0f);
            return v <= 0.0031308f ? v * 12.92f : 1.055f * std::pow(v, 1.0f / 2.4f) - 0.055f;
        };

        // Radiance for one ray.
        auto trace = [&](const Vec3& origin, const Vec3& dir, float* out_alpha,
                        float* out_fade) -> Vec3 {
            *out_alpha = 0.0f;
            *out_fade = 0.0f;

            float t_sphere = -1.0f;
            {
                const float b = dot(origin, dir);
                const float c = dot(origin, origin) - kSphereRadius * kSphereRadius;
                const float disc = b * b - c;
                if (disc > 0.0f) {
                    const float sqrt_disc = std::sqrt(disc);
                    const float t0 = -b - sqrt_disc;
                    const float t1 = -b + sqrt_disc;
                    t_sphere = t0 > 1e-4f ? t0 : (t1 > 1e-4f ? t1 : -1.0f);
                }
            }

            float t_floor = -1.0f;
            if (floor_on && dir.y < -1e-4f) {
                const float t = (kFloorY - origin.y) / dir.y;
                if (t > 1e-4f) t_floor = t;
            }

            if (t_sphere < 0.0f && t_floor < 0.0f) {
                *out_alpha = 0.0f;   // composited against the backdrop later
                return Vec3(0.0f);
            }

            const bool hit_floor = t_floor > 0.0f && (t_sphere < 0.0f || t_floor < t_sphere);
            const float t_hit = hit_floor ? t_floor : t_sphere;
            const Vec3 p = origin + dir * t_hit;

            Surface surface;
            surface.p = p;
            surface.is_floor = hit_floor;
            Vec3 n;
            if (hit_floor) {
                n = Vec3(0.0f, 1.0f, 0.0f);
                surface.u = p.x * tiling * 0.5f + 0.5f;
                surface.v = p.z * tiling * 0.5f + 0.5f;
            } else {
                n = normalize(p);
                const float phi = std::atan2(n.z, n.x);
                const float theta = std::acos(clampf(n.y, -1.0f, 1.0f));
                surface.u = 0.5f + phi / (2.0f * kPi);
                surface.v = theta / kPi;
            }
            surface.n = n;
            {
                const float phi = std::atan2(n.z, n.x);
                surface.t = normalize(Vec3(-std::sin(phi), 0.0f, std::cos(phi)));
                surface.b = normalize(cross(surface.t, n));
            }

            const float u = surface.u * tiling;
            const float v = surface.v * tiling;

            Vec3 base = slot_rgb(mat.base, u, v, Vec3(0.72f, 0.72f, 0.72f));
            float metallic = slot_scalar(mat.metallic, u, v, 0.0f);
            float roughness = slot_scalar(mat.roughness, u, v, 0.55f);
            if (mat.spec_glossiness) {
                const float gloss = slot_scalar(mat.roughness, u, v, 0.5f);
                roughness = clampf(1.0f - gloss, 0.04f, 1.0f);
                const Vec3 spec_tint = slot_rgb(mat.specular, u, v, Vec3(0.04f));
                base = mixv(base, spec_tint, 0.35f);
            }
            roughness = clampf(roughness, 0.045f, 1.0f);
            metallic = clampf(metallic, 0.0f, 1.0f);
            if (hit_floor) {
                // The backdrop must not mirror the studio at grazing angles.
                roughness = std::max(roughness, 0.85f);
                metallic = 0.0f;
            }
            float ao = slot_scalar(mat.ao, u, v, 1.0f);

            // Shading normal: normal map first, then displacement bump.
            Vec3 n_shade = n;
            if (mat.normal.valid() && settings.normal_strength > 0.0f) {
                float c[4];
                mat.normal.tex->sample(u, v, c);
                float nx = c[0] * 2.0f - 1.0f;
                float ny = c[1] * 2.0f - 1.0f;
                if (mat.normal.flip_green) ny = -ny;
                const float nz = std::sqrt(std::max(0.0f, 1.0f - nx * nx - ny * ny));
                nx *= settings.normal_strength;
                ny *= settings.normal_strength;
                n_shade = normalize(surface.t * nx + surface.b * ny + n * std::max(nz, 0.05f));
            }
            // Displacement adds the large-scale relief (plank gaps) that a
            // tangent-space normal map alone does not carry; it is applied on top
            // of the normal-mapped result rather than replacing it.
            if (mat.height.valid() && settings.height_strength > 0.0f) {
                const float inv_w = 1.0f / static_cast<float>(mat.height.tex->width);
                const float inv_h = 1.0f / static_cast<float>(mat.height.tex->height);
                const float h0 = slot_scalar(mat.height, u, v, 0.5f);
                const float hu = slot_scalar(mat.height, u + inv_w * tiling, v, h0);
                const float hv = slot_scalar(mat.height, u, v + inv_h * tiling, h0);
                const float strength = settings.height_strength * 6.0f;
                n_shade = normalize(n_shade - surface.t * ((hu - h0) * strength) -
                                    surface.b * ((hv - h0) * strength));
            }

            const Vec3 view = normalize(eye - p);
            if (dot(n_shade, view) < 0.0f) n_shade = n;

            const Vec3 f0 = mixv(Vec3(0.04f), base, metallic);
            const Vec3 diffuse = base * (1.0f - metallic);

            Vec3 color(0.0f);

            // Key light, with an analytic sphere shadow.
            {
                const Vec3 l = rig.key_dir;
                float shadow = 1.0f;
                const float b = dot(p, l);
                const float c = dot(p, p) - kSphereRadius * kSphereRadius;
                const float disc = b * b - c;
                if (!hit_floor && disc > 0.0f) {
                    shadow = 1.0f;
                } else if (disc > 0.0f) {
                    const float t0 = -b - std::sqrt(disc);
                    if (t0 > 1e-4f) {
                        const Vec3 closest = p + l * b;
                        const float d = length(closest);
                        shadow = smoothstepf(1.0f - 0.04f - key_size * 0.5f,
                                             1.0f + 0.16f + key_size * 1.5f, d);
                    }
                }
                    // A finite key size widens the highlight and the shadow penumbra
                // without integrating over the source's solid angle.
                const float rough_direct =
                    std::sqrt(roughness * roughness + key_size * key_size * 0.25f);
                color += shade_direct(n_shade, view, l, key_radiance, diffuse, f0, rough_direct) *
                         shadow;
            }
            // Fill light, no shadow term (soft studio bounce).
            {
                color += shade_direct(n_shade, view, rig.fill_dir, fill_radiance, diffuse, f0,
                                      std::min(std::sqrt(roughness * roughness +
                                                         key_size * key_size * 0.25f) + 0.15f,
                                               1.0f));
            }
            if (ambient > 0.0f) color += diffuse * ambient;

            // Image-based terms.
            if (env_intensity > 0.0f) {
                Vec3 irradiance;
                Vec3 spec_env;
                if (use_env_map) {
                    // Rotate the lookup direction by -rotation so the map spins
                    // with --env-rotation instead of the camera.
                    const auto rotate = [&](const Vec3& v) {
                        const float c = std::cos(-env_rotation);
                        const float sn = std::sin(-env_rotation);
                        return Vec3(v.x * c + v.z * sn, v.y, -v.x * sn + v.z * c);
                    };
                    const Vec3 n_rot = rotate(n_shade);
                    float irr[3];
                    env_.sample_irradiance(&n_rot.x, irr);
                    irradiance = Vec3(irr[0], irr[1], irr[2]);

                    const Vec3 refl_rot = rotate(reflect_dir(dir * -1.0f, n_shade));
                    float spec[3];
                    env_.sample_specular(&refl_rot.x, roughness, spec);
                    spec_env = Vec3(spec[0], spec[1], spec[2]);
                } else {
                    irradiance = mixv(env_color(rig, n_shade, 0.35f, 1.0f),
                                      Vec3(0.46f, 0.48f, 0.52f), 0.55f);
                    const Vec3 refl = reflect_dir(dir * -1.0f, n_shade);
                    const Vec3 sharp = env_color(rig, refl, settings.lighting.rim_intensity,
                                                 mixf(1.0f, 3.0f, roughness));
                    const Vec3 avg(0.46f, 0.48f, 0.52f);
                    // Mirrors the MSL band: satin roughness already blurs.
                    const float blur = smoothstepf(0.12f, 0.85f, roughness);
                    spec_env = mixv(sharp, avg, blur);
                }
                const Vec3 f = fresnel_schlick(f0, dot(n_shade, view));
                const Vec3 env_diffuse = irradiance * diffuse * env_intensity * ao;
                const Vec3 env_spec = spec_env * f * env_intensity * mixf(1.0f, ao, 0.65f);
                color += env_diffuse + env_spec;
            }

            // Floor reads as a dim backdrop: it must not compete with the asset.
            if (hit_floor) {
                color = color * 0.50f;
                const float radial = std::sqrt(p.x * p.x + p.z * p.z);
                const float contact = mixf(0.35f, 1.0f, smoothstepf(1.02f, 2.4f, radial));
                color = color * contact;
                *out_fade = smoothstepf(2.2f, 6.0f, radial);
            }

            if (mat.emissive.valid()) {
                color += slot_rgb(mat.emissive, u, v, Vec3(0.0f));
            }

            *out_alpha = 1.0f;
            return color;
        };

        // Tone mapping + sRGB encode.
        /// Tone-map + encode a linear radiance sum, then composite over the
        /// display-space backdrop. Hits are averaged over their own sample count
        /// so silhouette edges anti-alias correctly against the backdrop.
        auto resolve = [&](const Vec3& radiance_sum, float alpha_sum, float fade_sum, float inv,
                           const Vec3& bg_display, unsigned char* out) {
            const float alpha = clampf(alpha_sum * inv, 0.0f, 1.0f);
            Vec3 display(0.0f);
            if (alpha > 1e-4f) {
                Vec3 c = radiance_sum * (inv / alpha) * exposure;
                switch (settings.tonemap) {
                    case Tonemap::Aces: {
                        const float a = 2.51f, b = 0.03f, cc = 2.43f, d = 0.59f, e = 0.14f;
                        auto aces = [&](float x) {
                            return clampf((x * (a * x + b)) / (x * (cc * x + d) + e), 0.0f, 1.0f);
                        };
                        c = Vec3(aces(c.x), aces(c.y), aces(c.z));
                        break;
                    }
                    case Tonemap::Agx: {
                        auto agx = [](float x) {
                            const float v = clampf(x, 0.0f, 4.0f);
                            return clampf(
                                (v * (v * 0.36f + 0.09f)) / (v * (v * 0.30f + 0.35f) + 0.12f), 0.0f,
                                1.0f);
                        };
                        c = Vec3(agx(c.x), agx(c.y), agx(c.z));
                        break;
                    }
                    case Tonemap::Reinhard:
                        c = Vec3(c.x / (1.0f + c.x), c.y / (1.0f + c.y), c.z / (1.0f + c.z));
                        break;
                    case Tonemap::Linear:
                        c = Vec3(clampf(c.x, 0.0f, 1.0f), clampf(c.y, 0.0f, 1.0f),
                                 clampf(c.z, 0.0f, 1.0f));
                        break;
                }
                display = Vec3(encode_srgb(c.x), encode_srgb(c.y), encode_srgb(c.z));
            }

            // Floor fades into the backdrop after tonemapping to avoid a seam.
            const float fade = clampf(fade_sum * inv, 0.0f, 1.0f);
            if (fade > 0.0f) display = mixv(display, bg_display, fade);

            // Transparent output keeps straight alpha; opaque output is composited.
            if (settings.background != BgMode::Transparent) {
                display = mixv(bg_display, display, alpha);
            }
            // Transparent output keeps straight alpha; opaque output composites
            // the backdrop into RGB and advertises alpha=1 - emitting coverage
            // alpha re-darkens the silhouette wherever the consumer blends
            // again (GUI stage, PNG viewers).
            const float out_alpha =
                settings.background == BgMode::Transparent ? alpha : 1.0f;
            out[0] = static_cast<unsigned char>(clampf(display.x, 0.0f, 1.0f) * 255.0f + 0.5f);
            out[1] = static_cast<unsigned char>(clampf(display.y, 0.0f, 1.0f) * 255.0f + 0.5f);
            out[2] = static_cast<unsigned char>(clampf(display.z, 0.0f, 1.0f) * 255.0f + 0.5f);
            out[3] = static_cast<unsigned char>(out_alpha * 255.0f + 0.5f);
        };

        const unsigned threads = std::max(1u, std::min(16u, std::thread::hardware_concurrency()));
        std::atomic<std::uint32_t> next_row{0};

        auto worker = [&]() {
            for (;;) {
                const std::uint32_t y = next_row.fetch_add(1);
                if (y >= height) break;
                for (std::uint32_t x = 0; x < width; ++x) {
                    // Fast path: centre ray clears the silhouette and the floor
                    // horizon -> nothing can be hit, skip every sample.
                    {
                        const float cx =
                            (static_cast<float>(x) + 0.5f) / static_cast<float>(width) * 2.0f - 1.0f;
                        const float cy =
                            1.0f - (static_cast<float>(y) + 0.5f) / static_cast<float>(height) * 2.0f;
                        const Vec3 centre_dir = normalize(forward + right * (cx * aspect * tan_half) +
                                                          up * (cy * tan_half));
                        const float axis_distance = length(cross(eye, centre_dir));
                        const bool above_horizon = centre_dir.y >= 0.0f;
                        if (axis_distance > 1.02f && (!floor_on || above_horizon)) {
                            unsigned char* out_px =
                                image.pixels.data() +
                                (static_cast<std::size_t>(y) * width + x) * 4u;
                            if (settings.background == BgMode::Transparent) {
                                out_px[0] = out_px[1] = out_px[2] = out_px[3] = 0;
                            } else {
                                const Vec3 bg = backdrop(centre_dir);
                                out_px[0] = static_cast<unsigned char>(
                                    clampf(bg.x, 0.0f, 1.0f) * 255.0f + 0.5f);
                                out_px[1] = static_cast<unsigned char>(
                                    clampf(bg.y, 0.0f, 1.0f) * 255.0f + 0.5f);
                                out_px[2] = static_cast<unsigned char>(
                                    clampf(bg.z, 0.0f, 1.0f) * 255.0f + 0.5f);
                                out_px[3] = 255;
                            }
                            continue;
                        }
                    }

                    Vec3 accum(0.0f);
                    float alpha_sum = 0.0f;
                    float fade_sum = 0.0f;
                    for (int sy = 0; sy < grid; ++sy) {
                        for (int sx = 0; sx < grid; ++sx) {
                            const int sx_seed = static_cast<int>(x) * 131 + sx;
                            const int sy_seed = static_cast<int>(y) * 131 + sy;
                            const float jx =
                                (static_cast<float>(sx) + jitter(sx_seed, static_cast<int>(y))) /
                                static_cast<float>(grid);
                            const float jy =
                                (static_cast<float>(sy) + jitter(sy_seed, static_cast<int>(x))) /
                                static_cast<float>(grid);
                            const float ndc_x =
                                ((static_cast<float>(x) + jx) / static_cast<float>(width) * 2.0f -
                                 1.0f) * aspect;
                            const float ndc_y =
                                1.0f - (static_cast<float>(y) + jy) / static_cast<float>(height) *
                                           2.0f;
                            const Vec3 dir = normalize(forward + right * (ndc_x * tan_half) +
                                                       up * (ndc_y * tan_half));
                            float a = 0.0f;
                            float fade = 0.0f;
                            accum += trace(eye, dir, &a, &fade);
                            alpha_sum += a;
                            fade_sum += fade;
                        }
                    }
                    const float inv = 1.0f / static_cast<float>(grid * grid);
                    const std::size_t idx =
                        (static_cast<std::size_t>(y) * width + x) * 4u;
                    const float cx =
                        (static_cast<float>(x) + 0.5f) / static_cast<float>(width) * 2.0f - 1.0f;
                    const float cy =
                        1.0f - (static_cast<float>(y) + 0.5f) / static_cast<float>(height) * 2.0f;
                    const Vec3 pixel_dir = normalize(forward + right * (cx * aspect * tan_half) +
                                                     up * (cy * tan_half));
                    resolve(accum, alpha_sum, fade_sum, inv, backdrop(pixel_dir),
                            image.pixels.data() + idx);
                }
            }
        };

        std::vector<std::thread> pool;
        pool.reserve(threads);
        for (unsigned i = 0; i < threads; ++i) pool.emplace_back(worker);
        for (auto& thread : pool) thread.join();

        PreviewResult result;
        result.image = std::move(image);
        result.stats.backend = "cpu";
        auto info = device_info();
        result.stats.device_name = info.ok() ? info.value() : "cpu";
        result.stats.cpu_ms = timer.elapsed_ms();
        result.stats.gpu_ms = 0.0;
        result.stats.samples_rendered = static_cast<std::uint32_t>(grid * grid);
        result.stats.fell_back = false;
        result.stats.warnings = textures_.warnings;
        return result;
    }

    void release_material() override {
        textures_.clear();
        env_.clear();
        env_loaded_path_.clear();
    }

    const MaterialTextures& textures() const { return textures_; }

private:
    MaterialSet material_;
    MaterialTextures textures_;
    Environment env_;
    std::string env_loaded_path_;
};

std::unique_ptr<IRenderBackend> make_cpu_backend() {
    return std::make_unique<CpuBackend>();
}

}  // namespace sbp
