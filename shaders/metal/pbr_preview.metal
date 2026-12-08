// SPDX-License-Identifier: MIT
//
// Metal compute kernel: analytic shader-ball preview.
//
// Deliberately mirrors src/render/cpu_backend.cpp term by term (camera basis,
// sphere/floor intersection, GGX direct lighting, procedural studio IBL,
// normal-map + displacement bump, ACES/AgX tonemap, sRGB encode) so that the
// CPU fallback and the GPU path produce comparable images.
//
// Slot order matches the host ResolvedMaterial: 0 base, 1 normal, 2 height,
// 3 roughness, 4 metallic, 5 ao, 6 emissive, 7 specular.

#include <metal_stdlib>
#include "pbr_params.h"

using namespace metal;

namespace {

constant float kPi = 3.14159265358979f;
constant float kSphereRadius = 1.0f;
constant int kUnusedSlot = -999;
constant int kEnvTextureIndex = 9;
constant int kIrradianceTextureIndex = 10;

// Equirect lookup (mipmapped) and its tiny irradiance companion.
constant sampler kEnvSampler(address::repeat, address::clamp_to_edge, filter::linear,
                             mip_filter::linear, coord::normalized);

struct V3 {
    float x;
    float y;
    float z;
};

inline V3 make_v3(float x, float y, float z) { return V3{x, y, z}; }
inline V3 operator+(V3 a, V3 b) { return make_v3(a.x + b.x, a.y + b.y, a.z + b.z); }
inline V3 operator-(V3 a, V3 b) { return make_v3(a.x - b.x, a.y - b.y, a.z - b.z); }
inline V3 operator*(V3 a, float s) { return make_v3(a.x * s, a.y * s, a.z * s); }
inline V3 operator*(V3 a, V3 b) { return make_v3(a.x * b.x, a.y * b.y, a.z * b.z); }
// V3 has no operator+=: MSL 4 (macOS 26+) rejects unqualified reference types,
// so accumulation is written explicitly below.
inline float dot3(V3 a, V3 b) { return a.x * b.x + a.y * b.y + a.z * b.z; }
inline V3 cross3(V3 a, V3 b) {
    return make_v3(a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x);
}
inline float length3(V3 a) { return sqrt(dot3(a, a)); }
inline V3 normalize3(V3 a) {
    const float l = length3(a);
    return l > 1e-8f ? a * (1.0f / l) : make_v3(0.0f, 0.0f, 1.0f);
}
inline float sat(float v) { return clamp(v, 0.0f, 1.0f); }
inline float smoothstepf(float e0, float e1, float x) {
    const float t = clamp((x - e0) / (e1 - e0 + 1e-8f), 0.0f, 1.0f);
    return t * t * (3.0f - 2.0f * t);
}
inline V3 mixv(V3 a, V3 b, float t) { return a * (1.0f - t) + b * t; }
inline V3 reflect_dir(V3 v, V3 n) { return v - n * (2.0f * dot3(v, n)); }

inline float jitter(int index, int salt) {
    uint h = uint(index) * 0x9E3779B9u + uint(salt) * 0x85EBCA6Bu;
    h ^= h >> 15;
    h *= 0x2C1B3C6Du;
    h ^= h >> 12;
    return float(h & 0xFFFFFFu) / 16777215.0f;
}

struct Surface {
    V3 p;
    V3 n;
    V3 t;
    V3 b;
    float u;
    float v;
    bool is_floor;
};

struct SlotSample {
    float4 rgba;
    int channel;
    bool used;
};

// ---------------------------------------------------------------- environment

struct EnvRig {
    V3 key_dir;
    V3 fill_dir;
    V3 rim_dir;
    float rotation;
};

inline V3 env_rotate(EnvRig rig, V3 d) {
    if (rig.rotation == 0.0f) return d;
    const float c = cos(-rig.rotation);
    const float s = sin(-rig.rotation);
    return make_v3(d.x * c + d.z * s, d.y, -d.x * s + d.z * c);
}

inline V3 env_lobe(V3 d, V3 center, float width, float gain, V3 tint) {
    const float c = clamp(dot3(d, center), -1.0f, 1.0f);
    const float angle = acos(c);
    const float w = angle / width;
    return tint * (gain * exp(-w * w));
}

// width_mul widens every lobe: rougher reflections sample a wider cone of the
// environment (spec = env convolved with a roughness-dependent lobe), turning a
// hard hotspot into the broad soft band seen in reference previews.
inline V3 env_color(EnvRig rig, V3 dir, float lobe_scale, float width_mul) {
    const V3 d = env_rotate(rig, dir);
    const float t = smoothstepf(-0.55f, 0.95f, d.y);
    V3 base = mixv(make_v3(0.055f, 0.058f, 0.065f), make_v3(0.42f, 0.45f, 0.50f), t);
    base = base + env_lobe(d, rig.key_dir, 0.34f * width_mul, 9.0f, make_v3(1.0f, 0.94f, 0.86f)) * lobe_scale;
    base = base + env_lobe(d, rig.fill_dir, 0.55f * width_mul, 2.1f, make_v3(0.62f, 0.74f, 1.0f)) * lobe_scale;
    base = base + env_lobe(d, rig.rim_dir, 0.30f * width_mul, 2.6f, make_v3(1.0f, 0.86f, 0.72f)) * lobe_scale;
    return base;
}

// Backdrop in display space (sRGB 0..1): bypasses exposure and tonemapping so a
// solid colour comes out exactly as requested.
inline V3 backdrop(constant SbpPbrParams& p, V3 d) {
    // enum BgMode: 0 transparent, 1 gradient, 2 solid
    if (p.background == 2) return make_v3(p.bg_color[0], p.bg_color[1], p.bg_color[2]);
    const float t = smoothstepf(-0.6f, 0.8f, d.y);
    return mixv(make_v3(0.043f, 0.047f, 0.055f), make_v3(0.165f, 0.180f, 0.212f), t);
}

inline V3 rotate_y(V3 v, float rotation) {
    const float c = cos(rotation);
    const float s = sin(rotation);
    return make_v3(v.x * c + v.z * s, v.y, -v.x * s + v.z * c);
}

inline float2 equirect_uv(V3 dir) {
    const float u = 0.5f + atan2(dir.z, dir.x) / (2.0f * kPi);
    const float v = acos(clamp(dir.y, -1.0f, 1.0f)) / kPi;
    return float2(u, v);
}

inline V3 encode_display(V3 c) {
    return make_v3(c.x <= 0.0031308f ? c.x * 12.92f : 1.055f * pow(c.x, 1.0f / 2.4f) - 0.055f,
                   c.y <= 0.0031308f ? c.y * 12.92f : 1.055f * pow(c.y, 1.0f / 2.4f) - 0.055f,
                   c.z <= 0.0031308f ? c.z * 12.92f : 1.055f * pow(c.z, 1.0f / 2.4f) - 0.055f);
}

// ---------------------------------------------------------------- BRDF

inline float distribution_ggx(float ndoth, float alpha) {
    const float a2 = alpha * alpha;
    const float d = ndoth * ndoth * (a2 - 1.0f) + 1.0f;
    return a2 / (kPi * d * d + 1e-7f);
}

inline float geometry_smith(float ndotv, float ndotl, float roughness) {
    const float k = (roughness + 1.0f) * (roughness + 1.0f) / 8.0f;
    const float gv = ndotv / (ndotv * (1.0f - k) + k);
    const float gl = ndotl / (ndotl * (1.0f - k) + k);
    return gv * gl;
}

inline V3 fresnel_schlick(V3 f0, float cos_theta) {
    const float f = pow(1.0f - sat(cos_theta), 5.0f);
    return f0 + (make_v3(1.0f, 1.0f, 1.0f) - f0) * f;
}

inline V3 shade_direct(V3 n, V3 v, V3 l, V3 radiance, V3 diffuse, V3 f0, float roughness) {
    const float ndotl = dot3(n, l);
    if (ndotl <= 0.0f) return make_v3(0.0f, 0.0f, 0.0f);
    const float ndotv = clamp(dot3(n, v), 1e-4f, 1.0f);
    const V3 h = normalize3(l + v);
    const float ndoth = sat(dot3(n, h));
    const float vdoth = sat(dot3(v, h));
    const float alpha = max(roughness * roughness, 1e-4f);

    const float d = distribution_ggx(ndoth, alpha);
    const float g = geometry_smith(ndotv, ndotl, roughness);
    const V3 f = fresnel_schlick(f0, vdoth);
    const V3 spec = f * (d * g / (4.0f * ndotv * ndotl + 1e-6f));
    const V3 kd = (make_v3(1.0f, 1.0f, 1.0f) - f) * diffuse;
    return (kd * (1.0f / kPi) + spec) * radiance * ndotl;
}

// ---------------------------------------------------------------- sampling

inline float slot_scalar(constant SbpPbrParams& p, int slot, SlotSample s, float fallback) {
    if (!s.used) return fallback;
    const int chan = p.slot_chan[slot];
    float value = s.rgba.x;
    if (chan == 1) value = s.rgba.y;
    else if (chan == 2) value = s.rgba.z;
    else if (chan == 3) value = s.rgba.w;
    return sat(value);
}

inline V3 slot_rgb(SlotSample s, V3 fallback) {
    if (!s.used) return fallback;
    return make_v3(s.rgba.x, s.rgba.y, s.rgba.z);
}

inline SlotSample make_sample(texture2d<float> tex, sampler smp, constant SbpPbrParams& p,
                              int slot, float u, float v) {
    SlotSample s;
    s.channel = p.slot_chan[slot];
    s.used = s.channel != kUnusedSlot;
    s.rgba = s.used ? tex.sample(smp, float2(u, v)) : float4(0.0f);
    return s;
}

}  // namespace

kernel void pbr_preview(constant SbpPbrParams& p [[buffer(0)]],
                        texture2d<float> tex0 [[texture(0)]],
                        texture2d<float> tex1 [[texture(1)]],
                        texture2d<float> tex2 [[texture(2)]],
                        texture2d<float> tex3 [[texture(3)]],
                        texture2d<float> tex4 [[texture(4)]],
                        texture2d<float> tex5 [[texture(5)]],
                        texture2d<float> tex6 [[texture(6)]],
                        texture2d<float> tex7 [[texture(7)]],
                        texture2d<float> tex_environment [[texture(9)]],
                        texture2d<float> tex_irradiance [[texture(10)]],
                        texture2d<float, access::write> out_tex [[texture(8)]],
                        uint2 gid [[thread_position_in_grid]]) {
    if (int(gid.x) >= p.width || int(gid.y) >= p.height) return;

    constexpr sampler smp(address::repeat, filter::linear, coord::normalized);

    const int x = int(gid.x);
    const int y = int(gid.y);

    const V3 eye = make_v3(p.eye[0], p.eye[1], p.eye[2]);
    const V3 forward = make_v3(p.forward[0], p.forward[1], p.forward[2]);
    const V3 right = make_v3(p.right[0], p.right[1], p.right[2]);
    const V3 up = make_v3(p.up[0], p.up[1], p.up[2]);

    EnvRig rig;
    rig.key_dir = normalize3(make_v3(p.key_dir[0], p.key_dir[1], p.key_dir[2]));
    rig.fill_dir = normalize3(make_v3(p.fill_dir[0], p.fill_dir[1], p.fill_dir[2]));
    rig.rim_dir = normalize3(make_v3(p.rim_dir[0], p.rim_dir[1], p.rim_dir[2]));
    rig.rotation = p.env_rotation;

    const V3 key_radiance = make_v3(p.key_color[0], p.key_color[1], p.key_color[2]) *
                            (p.key_intensity * 3.1f);
    const V3 fill_radiance = make_v3(p.fill_color[0], p.fill_color[1], p.fill_color[2]) *
                             (p.fill_intensity * 1.6f);
    const float key_size = p.key_size;
    const float env_intensity = p.env_intensity;
    const float tiling = max(p.tiling, 0.05f);
    const float exposure = pow(2.0f, p.exposure);
    const bool floor_on = p.floor_on != 0;

    const float ndc_x0 = (float(x) + 0.5f) / float(p.width) * 2.0f - 1.0f;
    const float ndc_y0 = 1.0f - (float(y) + 0.5f) / float(p.height) * 2.0f;
    const V3 pixel_dir = normalize3(forward + right * (ndc_x0 * p.aspect * p.tan_half_fov) +
                                    up * (ndc_y0 * p.tan_half_fov));

    // Fast path: a pixel whose centre ray clears the sphere silhouette AND sits
    // above the floor horizon cannot hit anything, so the whole sample loop is
    // skipped. Background pixels are a large share of a catalogue preview.
    {
        const float distance_to_axis = length3(cross3(eye, pixel_dir));
        (void)ndc_x0;
        (void)ndc_y0;
        const bool above_horizon = pixel_dir.y >= 0.0f;
        if (distance_to_axis > kSphereRadius * 1.02f && (!floor_on || above_horizon)) {
            if (p.background == 0) {
                out_tex.write(float4(0.0f), gid);
            } else {
                const V3 bg = backdrop(p, pixel_dir);
                out_tex.write(float4(sat(bg.x), sat(bg.y), sat(bg.z), 1.0f), gid);
            }
            return;
        }
    }

    V3 accum = make_v3(0.0f, 0.0f, 0.0f);
    float alpha_sum = 0.0f;
    float fade_sum = 0.0f;

    const int grid = p.grid;
    for (int sy = 0; sy < grid; ++sy) {
        for (int sx = 0; sx < grid; ++sx) {
            const int sx_seed = x * 131 + sx;
            const int sy_seed = y * 131 + sy;
            const float jx = (float(sx) + jitter(sx_seed, y)) / float(grid);
            const float jy = (float(sy) + jitter(sy_seed, x)) / float(grid);
            const float ndc_x = ((float(x) + jx) / float(p.width) * 2.0f - 1.0f) * p.aspect;
            const float ndc_y = 1.0f - (float(y) + jy) / float(p.height) * 2.0f;
            const V3 dir = normalize3(forward + right * (ndc_x * p.tan_half_fov) +
                                      up * (ndc_y * p.tan_half_fov));

            float out_alpha = 0.0f;
            // ---- intersection
            float t_sphere = -1.0f;
            {
                const float b = dot3(eye, dir);
                const float c = dot3(eye, eye) - kSphereRadius * kSphereRadius;
                const float disc = b * b - c;
                if (disc > 0.0f) {
                    const float sqrt_disc = sqrt(disc);
                    const float t0 = -b - sqrt_disc;
                    const float t1 = -b + sqrt_disc;
                    t_sphere = t0 > 1e-4f ? t0 : (t1 > 1e-4f ? t1 : -1.0f);
                }
            }
            float t_floor = -1.0f;
            if (floor_on && dir.y < -1e-4f) {
                const float t = (p.floor_y - eye.y) / dir.y;
                if (t > 1e-4f) t_floor = t;
            }

            if (t_sphere < 0.0f && t_floor < 0.0f) {
                // Misses only affect coverage; the backdrop is composited in
                // display space after tonemapping.
                continue;
            }

            const bool hit_floor = t_floor > 0.0f && (t_sphere < 0.0f || t_floor < t_sphere);
            const float t_hit = hit_floor ? t_floor : t_sphere;
            const V3 pt = eye + dir * t_hit;

            Surface surf;
            surf.p = pt;
            surf.is_floor = hit_floor;
            V3 n;
            if (hit_floor) {
                n = make_v3(0.0f, 1.0f, 0.0f);
                surf.u = pt.x * tiling * 0.5f + 0.5f;
                surf.v = pt.z * tiling * 0.5f + 0.5f;
            } else {
                n = normalize3(pt);
                const float phi = atan2(n.z, n.x);
                const float theta = acos(clamp(n.y, -1.0f, 1.0f));
                surf.u = 0.5f + phi / (2.0f * kPi);
                surf.v = theta / kPi;
            }
            surf.n = n;
            {
                const float phi = atan2(n.z, n.x);
                surf.t = normalize3(make_v3(-sin(phi), 0.0f, cos(phi)));
                surf.b = normalize3(cross3(surf.t, n));
            }

            const float u = surf.u * tiling;
            const float v = surf.v * tiling;

            const SlotSample s_base = make_sample(tex0, smp, p, 0, u, v);
            const SlotSample s_normal = make_sample(tex1, smp, p, 1, u, v);
            const SlotSample s_height = make_sample(tex2, smp, p, 2, u, v);
            const SlotSample s_rough = make_sample(tex3, smp, p, 3, u, v);
            // Reuse the packed-map fetch when ARM/ORM feeds both slots.
            const SlotSample s_metal =
                p.share_arm != 0 && s_rough.used ? s_rough : make_sample(tex4, smp, p, 4, u, v);
            const SlotSample s_ao = make_sample(tex5, smp, p, 5, u, v);
            const SlotSample s_emis = make_sample(tex6, smp, p, 6, u, v);
            const SlotSample s_spec = make_sample(tex7, smp, p, 7, u, v);

            V3 base = slot_rgb(s_base, make_v3(0.72f, 0.72f, 0.72f));
            float metallic = slot_scalar(p, 4, s_metal, 0.0f);
            float roughness = slot_scalar(p, 3, s_rough, 0.55f);
            if (p.spec_gloss != 0) {
                const float gloss = slot_scalar(p, 3, s_rough, 0.5f);
                roughness = clamp(1.0f - gloss, 0.04f, 1.0f);
                const V3 spec_tint = slot_rgb(s_spec, make_v3(0.04f, 0.04f, 0.04f));
                base = mixv(base, spec_tint, 0.35f);
            }
            roughness = clamp(roughness, 0.045f, 1.0f);
            if (p.debug_rough >= 0.0f) roughness = p.debug_rough;
            metallic = sat(metallic);
            // A finite key size widens the highlight and the shadow penumbra
            // without integrating over the source's solid angle.
            const float direct_rough =
                sqrt(roughness * roughness + key_size * key_size * 0.25f);
            float ao = slot_scalar(p, 5, s_ao, 1.0f);
            if (hit_floor) {
                roughness = max(roughness, 0.85f);
                metallic = 0.0f;
            }

            V3 n_shade = n;
            if (s_normal.used && p.normal_strength > 0.0f) {
                float nx = s_normal.rgba.x * 2.0f - 1.0f;
                float ny = s_normal.rgba.y * 2.0f - 1.0f;
                if ((p.slot_flags[1] & 1) != 0) ny = -ny;
                const float nz = sqrt(max(0.0f, 1.0f - nx * nx - ny * ny));
                nx *= p.normal_strength;
                ny *= p.normal_strength;
                n_shade = normalize3(surf.t * nx + surf.b * ny + n * max(nz, 0.05f));
            }
            // Displacement adds large-scale relief (e.g. plank gaps) on top of the
            // normal-mapped detail, matching the CPU backend.
            if (s_height.used && p.height_strength > 0.0f) {
                const float h0 = slot_scalar(p, 2, s_height, 0.5f);
                const float hu = slot_scalar(
                    p, 2, make_sample(tex2, smp, p, 2, u + p.height_texel_w * tiling, v), h0);
                const float hv = slot_scalar(
                    p, 2, make_sample(tex2, smp, p, 2, u, v + p.height_texel_h * tiling), h0);
                const float strength = p.height_strength * 6.0f;
                n_shade = normalize3(n_shade - surf.t * ((hu - h0) * strength) -
                                     surf.b * ((hv - h0) * strength));
            }

            const V3 view = normalize3(eye - pt);
            if (dot3(n_shade, view) < 0.0f) n_shade = n;

            const V3 f0 = mixv(make_v3(0.04f, 0.04f, 0.04f), base, metallic);
            const V3 diffuse = base * (1.0f - metallic);

            V3 color = make_v3(0.0f, 0.0f, 0.0f);

            {
                const V3 l = rig.key_dir;
                float shadow = 1.0f;
                const float b = dot3(pt, l);
                const float c = dot3(pt, pt) - kSphereRadius * kSphereRadius;
                const float disc = b * b - c;
                if (!hit_floor && disc > 0.0f) {
                    shadow = 1.0f;
                } else if (disc > 0.0f) {
                    const float t0 = -b - sqrt(disc);
                    if (t0 > 1e-4f) {
                        const V3 closest = pt + l * b;
                        const float d = length3(closest);
                        shadow = smoothstepf(0.96f, 1.16f, d);
                    }
                }
                color = color +
                        shade_direct(n_shade, view, l, key_radiance, diffuse, f0, direct_rough) *
                            shadow;
            }
            color = color + shade_direct(n_shade, view, rig.fill_dir, fill_radiance, diffuse, f0,
                                         min(direct_rough + 0.15f, 1.0f));
            if (p.ambient > 0.0f) color = color + diffuse * p.ambient;

            if (env_intensity > 0.0f) {
                V3 irradiance;
                V3 spec_env;
                if (p.env_mode == 1) {
                    const V3 n_rot = rotate_y(n_shade, -p.env_rotation);
                    const float3 irr = tex_irradiance.sample(kEnvSampler, equirect_uv(n_rot)).xyz;
                    irradiance = make_v3(irr.x, irr.y, irr.z);

                    const V3 refl_rot = rotate_y(reflect_dir(dir * -1.0f, n_shade), -p.env_rotation);
                    const float lod = sat(roughness) * p.env_lod_scale;
                    const float3 spec = tex_environment.sample(kEnvSampler, equirect_uv(refl_rot),
                                                               level(lod)).xyz;
                    spec_env = make_v3(spec.x, spec.y, spec.z);
                } else {
                    irradiance = mixv(env_color(rig, n_shade, 0.35f, 1.0f),
                                      make_v3(0.46f, 0.48f, 0.52f), 0.55f);
                    const V3 refl = reflect_dir(dir * -1.0f, n_shade);
                    const V3 sharp = env_color(rig, refl, p.rim_intensity,
                                               mix(1.0f, 3.0f, roughness));
                    const V3 avg = make_v3(0.46f, 0.48f, 0.52f);
                    // A satin surface (roughness ~0.4) must already show a broad
                    // soft sheen; the old 0.34..0.96 band kept the key lobe a
                    // hard hotspot until roughness was nearly 1.
                    const float blur = smoothstepf(0.12f, 0.85f, roughness);
                    spec_env = mixv(sharp, avg, blur);
                }
                const V3 f = fresnel_schlick(f0, dot3(n_shade, view));
                const V3 env_diffuse = irradiance * diffuse * env_intensity * ao;
                const V3 env_spec = spec_env * f * env_intensity * mix(1.0f, ao, 0.65f);
                color = color + env_diffuse + env_spec;
            }

            if (hit_floor) {
                color = color * 0.50f;
                const float radial = sqrt(pt.x * pt.x + pt.z * pt.z);
                const float contact = mix(0.35f, 1.0f, smoothstepf(1.02f, 2.4f, radial));
                color = color * contact;
                fade_sum = fade_sum + smoothstepf(2.2f, 6.0f, radial);
            }

            if (s_emis.used)
                color = color + make_v3(s_emis.rgba.x, s_emis.rgba.y, s_emis.rgba.z);

            accum = accum + color;
            out_alpha = 1.0f;
            alpha_sum = alpha_sum + out_alpha;
        }
    }

    const float inv = 1.0f / float(grid * grid);
    const float alpha = sat(alpha_sum * inv);
    V3 c = alpha > 1e-4f ? accum * (inv / alpha) : make_v3(0.0f, 0.0f, 0.0f);

    c = c * exposure;
    if (p.tonemap == 0) {
        const float a = 2.51f, b = 0.03f, cc = 2.43f, d = 0.59f, e = 0.14f;
        c = make_v3(sat((c.x * (a * c.x + b)) / (c.x * (cc * c.x + d) + e)),
                    sat((c.y * (a * c.y + b)) / (c.y * (cc * c.y + d) + e)),
                    sat((c.z * (a * c.z + b)) / (c.z * (cc * c.z + d) + e)));
    } else if (p.tonemap == 1) {
        // AgX fit: clamp the input first so highlights roll off to a near-white
        // shoulder (0.968) instead of hard-clipping to 1.0 — must match the CPU
        // backend exactly or GPU/CPU parity drops on bright regions.
        auto agx = [](float x) {
            const float v = clamp(x, 0.0f, 4.0f);
            return clamp((v * (v * 0.36f + 0.09f)) / (v * (v * 0.30f + 0.35f) + 0.12f), 0.0f, 1.0f);
        };
        c = make_v3(agx(c.x), agx(c.y), agx(c.z));
    } else if (p.tonemap == 2) {
        c = make_v3(c.x / (1.0f + c.x), c.y / (1.0f + c.y), c.z / (1.0f + c.z));
    } else {
        c = make_v3(sat(c.x), sat(c.y), sat(c.z));
    }

    V3 display = encode_display(c);

    // Floor fades into the backdrop after tonemapping to avoid a seam.
    const float fade = sat(fade_sum * inv);
    const V3 bg = backdrop(p, pixel_dir);
    if (fade > 0.0f) display = mixv(display, bg, fade);

    // Transparent output keeps straight alpha; opaque output composites the
    // backdrop into RGB and advertises alpha=1. Emitting the coverage alpha
    // there makes the UI blend the edge pixels against its dark stage colour a
    // second time (dark fringe at the silhouette).
    if (p.background != 0) display = mixv(bg, display, alpha);
    const float out_alpha = (p.background == 0) ? alpha : 1.0f;
    out_tex.write(float4(sat(display.x), sat(display.y), sat(display.z), out_alpha), gid);
}
