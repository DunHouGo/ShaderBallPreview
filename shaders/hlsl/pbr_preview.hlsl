// SPDX-License-Identifier: MIT
//
// Direct3D 12 compute kernel: analytic shader-ball preview (cs_5_0).
//
// This is a term-for-term port of shaders/metal/pbr_preview.metal, which is in
// turn a mirror of src/render/cpu_backend.cpp: camera basis, sphere/floor
// intersection, GGX direct lighting, procedural studio IBL, normal-map +
// displacement bump, ACES/AgX tonemap and sRGB encode are evaluated in the same
// order with the same constants, so the CPU, Metal and D3D12 paths agree to
// PSNR >= 40 dB on the same scene.
//
// The parameter block (shaders/metal/pbr_params.h) is prepended verbatim at
// build time by cmake/EmbedHLSL.cmake, and is read here through a structured
// buffer rather than a constant buffer. A cbuffer would break the shared layout:
// constant-buffer arrays of scalars stride a full 16-byte register, so
// `int slot_chan[8]` would occupy 128 bytes where the host struct has 32. A
// structured buffer keeps the plain C layout, so the same 336-byte header serves
// the host, the Metal kernel and this shader.
//
// Bindings: t12 params (root SRV), t0..t7 material slots, t9 environment,
// t10 irradiance, u0 output, s0 material sampler (repeat/linear), s1 environment
// sampler (repeat-u, clamp-v, trilinear). Slot order matches the host resolved
// material: 0 base, 1 normal, 2 height, 3 roughness, 4 metallic, 5 ao,
// 6 emissive, 7 specular.

#include "pbr_params.h"

StructuredBuffer<SbpPbrParams> g_params : register(t12);

Texture2D<float4> g_slot0 : register(t0);
Texture2D<float4> g_slot1 : register(t1);
Texture2D<float4> g_slot2 : register(t2);
Texture2D<float4> g_slot3 : register(t3);
Texture2D<float4> g_slot4 : register(t4);
Texture2D<float4> g_slot5 : register(t5);
Texture2D<float4> g_slot6 : register(t6);
Texture2D<float4> g_slot7 : register(t7);
Texture2D<float4> g_environment : register(t9);
Texture2D<float4> g_irradiance : register(t10);
RWStructuredBuffer<float4> g_output : register(u0);

SamplerState g_material_sampler : register(s0);
SamplerState g_environment_sampler : register(s1);

static const float kPi = 3.14159265358979f;
static const float kSphereRadius = 1.0f;
static const int kUnusedSlot = -999;

// ---------------------------------------------------------------- scalar helpers

float sat(float v) { return saturate(v); }

// Extra epsilon on the denominator matches the MSL/CPU helpers: the CPU version
// divides by (e1 - e0 + 1e-8), and parity is measured against it.
float smoothstepf(float e0, float e1, float x) {
    const float t = saturate((x - e0) / (e1 - e0 + 1e-8f));
    return t * t * (3.0f - 2.0f * t);
}

// The CPU reference has two blend helpers with different rounding orders;
// both are mirrored here so the GPU matches it bit for bit:
//   mixv(a,b,t) = a*(1-t) + b*t
//   mixf(a,b,t) = a + (b-a)*t
float3 mixv(float3 a, float3 b, float t) { return a * (1.0f - t) + b * t; }
float mixf(float a, float b, float t) { return a + (b - a) * t; }

float3 normalize3(float3 a) {
    const float l = length(a);
    return l > 1e-8f ? a * (1.0f / l) : float3(0.0f, 0.0f, 1.0f);
}

float3 reflect_dir(float3 v, float3 n) { return v - n * (2.0f * dot(v, n)); }

float jitter(int index, int salt) {
    uint h = (uint)index * 0x9E3779B9u + (uint)salt * 0x85EBCA6Bu;
    h ^= h >> 15;
    h *= 0x2C1B3C6Du;
    h ^= h >> 12;
    return (float)(h & 0xFFFFFFu) / 16777215.0f;
}

struct Surface {
    float3 p;
    float3 n;
    float3 t;
    float3 b;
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
    float3 key_dir;
    float3 fill_dir;
    float3 rim_dir;
    float rotation;
};

float3 env_rotate(EnvRig rig, float3 d) {
    if (rig.rotation == 0.0f) return d;
    const float c = cos(-rig.rotation);
    const float s = sin(-rig.rotation);
    return float3(d.x * c + d.z * s, d.y, -d.x * s + d.z * c);
}

float3 env_lobe(float3 d, float3 center, float width, float gain, float3 tint) {
    const float c = clamp(dot(d, center), -1.0f, 1.0f);
    const float angle = acos(c);
    const float w = angle / width;
    return tint * (gain * exp(-w * w));
}

// width_mul widens every lobe: rougher reflections sample a wider cone of the
// environment (spec = env convolved with a roughness-dependent lobe), turning a
// hard hotspot into the broad soft band seen in reference previews.
float3 env_color(EnvRig rig, float3 dir, float lobe_scale, float width_mul) {
    const float3 d = env_rotate(rig, dir);
    const float t = smoothstepf(-0.55f, 0.95f, d.y);
    float3 base = mixv(float3(0.055f, 0.058f, 0.065f), float3(0.42f, 0.45f, 0.50f), t);
    // Widths are 0.34 / 0.55 / 0.30 scaled by width_mul, matching cpu_backend.
    base = base + env_lobe(d, rig.key_dir, 0.34f * width_mul, 9.0f, float3(1.0f, 0.94f, 0.86f)) * lobe_scale;
    base = base + env_lobe(d, rig.fill_dir, 0.55f * width_mul, 2.1f, float3(0.62f, 0.74f, 1.0f)) * lobe_scale;
    base = base + env_lobe(d, rig.rim_dir, 0.30f * width_mul, 2.6f, float3(1.0f, 0.86f, 0.72f)) * lobe_scale;
    return base;
}

// Backdrop in display space (sRGB 0..1): bypasses exposure and tonemapping so a
// solid colour comes out exactly as requested.
float3 backdrop(const float bg_color[4], int background, float3 d) {
    // enum BgMode: 0 transparent, 1 gradient, 2 solid
    if (background == 2) return float3(bg_color[0], bg_color[1], bg_color[2]);
    const float t = smoothstepf(-0.6f, 0.8f, d.y);
    return mixv(float3(0.043f, 0.047f, 0.055f), float3(0.165f, 0.180f, 0.212f), t);
}

float3 rotate_y(float3 v, float rotation) {
    const float c = cos(rotation);
    const float s = sin(rotation);
    return float3(v.x * c + v.z * s, v.y, -v.x * s + v.z * c);
}

float2 equirect_uv(float3 dir) {
    const float u = 0.5f + atan2(dir.z, dir.x) / (2.0f * kPi);
    const float v = acos(saturate(dir.y)) / kPi;
    return float2(u, v);
}

// AgX-style sigmoid, kept bit-compatible with cpu_backend's agx() helper.
float agx_tonemap(float x) {
    const float v = clamp(x, 0.0f, 4.0f);
    const float num = v * (v * 0.36f + 0.09f);
    const float den = v * (v * 0.30f + 0.35f) + 0.12f;
    return sat(num / den);
}

float s_srgb(float x) {
    const float v = sat(x);
    return v <= 0.0031308f ? v * 12.92f : 1.055f * pow(v, 1.0f / 2.4f) - 0.055f;
}

float3 encode_display(float3 c) {
    return float3(s_srgb(c.x), s_srgb(c.y), s_srgb(c.z));
}

// ---------------------------------------------------------------- BRDF

float distribution_ggx(float ndoth, float alpha) {
    const float a2 = alpha * alpha;
    const float d = ndoth * ndoth * (a2 - 1.0f) + 1.0f;
    return a2 / (kPi * d * d + 1e-7f);
}

float geometry_smith(float ndotv, float ndotl, float roughness) {
    const float k = (roughness + 1.0f) * (roughness + 1.0f) / 8.0f;
    const float gv = ndotv / (ndotv * (1.0f - k) + k);
    const float gl = ndotl / (ndotl * (1.0f - k) + k);
    return gv * gl;
}

float3 fresnel_schlick(float3 f0, float cos_theta) {
    const float f = pow(1.0f - sat(cos_theta), 5.0f);
    return f0 + (float3(1.0f, 1.0f, 1.0f) - f0) * f;
}

float3 shade_direct(float3 n, float3 v, float3 l, float3 radiance, float3 diffuse, float3 f0,
                    float roughness) {
    const float ndotl = dot(n, l);
    if (ndotl <= 0.0f) return float3(0.0f, 0.0f, 0.0f);
    const float ndotv = clamp(dot(n, v), 1e-4f, 1.0f);
    const float3 h = normalize3(l + v);
    const float ndoth = sat(dot(n, h));
    const float vdoth = sat(dot(v, h));
    const float alpha = max(roughness * roughness, 1e-4f);

    const float d = distribution_ggx(ndoth, alpha);
    const float g = geometry_smith(ndotv, ndotl, roughness);
    const float3 f = fresnel_schlick(f0, vdoth);
    const float3 spec = f * (d * g / (4.0f * ndotv * ndotl + 1e-6f));
    const float3 kd = (float3(1.0f, 1.0f, 1.0f) - f) * diffuse;
    return (kd * (1.0f / kPi) + spec) * radiance * ndotl;
}

// ---------------------------------------------------------------- sampling

float4 fetch_slot(int slot, float2 uv) {
    if (slot == 0) return g_slot0.SampleLevel(g_material_sampler, uv, 0.0f);
    if (slot == 1) return g_slot1.SampleLevel(g_material_sampler, uv, 0.0f);
    if (slot == 2) return g_slot2.SampleLevel(g_material_sampler, uv, 0.0f);
    if (slot == 3) return g_slot3.SampleLevel(g_material_sampler, uv, 0.0f);
    if (slot == 4) return g_slot4.SampleLevel(g_material_sampler, uv, 0.0f);
    if (slot == 5) return g_slot5.SampleLevel(g_material_sampler, uv, 0.0f);
    if (slot == 6) return g_slot6.SampleLevel(g_material_sampler, uv, 0.0f);
    if (slot == 7) return g_slot7.SampleLevel(g_material_sampler, uv, 0.0f);
    return float4(0.0f, 0.0f, 0.0f, 0.0f);
}

/// Channel selector for a material slot. Read through a local copy of the
/// parameter block: dynamic indexing into a structured-buffer element needs the
/// element in a temp first, and the helpers below run outside the kernel body.
int slot_chan_of(int slot) {
    const SbpPbrParams params = g_params[0];
    return params.slot_chan[slot];
}

float slot_scalar(int slot, SlotSample s, float fallback) {
    if (!s.used) return fallback;
    const int chan = slot_chan_of(slot);
    float value = s.rgba.x;
    if (chan == 1) value = s.rgba.y;
    else if (chan == 2) value = s.rgba.z;
    else if (chan == 3) value = s.rgba.w;
    return sat(value);
}

float3 slot_rgb(SlotSample s, float3 fallback) {
    if (!s.used) return fallback;
    return float3(s.rgba.x, s.rgba.y, s.rgba.z);
}

SlotSample make_sample(int slot, float u, float v) {
    SlotSample s;
    s.channel = slot_chan_of(slot);
    s.used = s.channel != kUnusedSlot;
    s.rgba = s.used ? fetch_slot(slot, float2(u, v)) : float4(0.0f, 0.0f, 0.0f, 0.0f);
    return s;
}

// ---------------------------------------------------------------- kernel

[numthreads(8, 8, 1)]
void pbr_preview(uint3 gid : SV_DispatchThreadID) {
    // One load of the whole block into registers: a structured-buffer element is
    // already tightly packed, so a local copy indexes exactly like the host
    // struct (and keeps the body below identical to the Metal kernel).
    const SbpPbrParams p = g_params[0];

    if ((int)gid.x >= p.width || (int)gid.y >= p.height) return;

    const int x = (int)gid.x;
    const int y = (int)gid.y;
    // The colour target is a structured buffer, not a texture: a typed UAV cannot be
    // bound as a root descriptor, and a flat buffer keeps the readback a plain copy.
    const uint pixel = gid.y * (uint)p.width + gid.x;

    const float3 eye = float3(p.eye[0], p.eye[1], p.eye[2]);
    const float3 forward = float3(p.forward[0], p.forward[1], p.forward[2]);
    const float3 right = float3(p.right[0], p.right[1], p.right[2]);
    const float3 up = float3(p.up[0], p.up[1], p.up[2]);

    EnvRig rig;
    rig.key_dir = normalize3(float3(p.key_dir[0], p.key_dir[1], p.key_dir[2]));
    rig.fill_dir = normalize3(float3(p.fill_dir[0], p.fill_dir[1], p.fill_dir[2]));
    rig.rim_dir = normalize3(float3(p.rim_dir[0], p.rim_dir[1], p.rim_dir[2]));
    rig.rotation = p.env_rotation;

    const float3 key_radiance = float3(p.key_color[0], p.key_color[1], p.key_color[2]) *
                                (p.key_intensity * 3.1f);
    const float3 fill_radiance = float3(p.fill_color[0], p.fill_color[1], p.fill_color[2]) *
                                 (p.fill_intensity * 1.6f);
    const float key_size = p.key_size;
    const float env_intensity = p.env_intensity;
    const float tiling = max(p.tiling, 0.05f);
    const float exposure = pow(2.0f, p.exposure);
    const bool floor_on = p.floor_on != 0;

    const float ndc_x0 = ((float)x + 0.5f) / (float)p.width * 2.0f - 1.0f;
    const float ndc_y0 = 1.0f - ((float)y + 0.5f) / (float)p.height * 2.0f;
    const float3 pixel_dir = normalize3(forward + right * (ndc_x0 * p.aspect * p.tan_half_fov) +
                                        up * (ndc_y0 * p.tan_half_fov));

    // Fast path: a pixel whose centre ray clears the sphere silhouette AND sits
    // above the floor horizon cannot hit anything, so the whole sample loop is
    // skipped. Background pixels are a large share of a catalogue preview.
    {
        const float distance_to_axis = length(cross(eye, pixel_dir));
        const bool above_horizon = pixel_dir.y >= 0.0f;
        if (distance_to_axis > kSphereRadius * 1.02f && (!floor_on || above_horizon)) {
            if (p.background == 0) {
                g_output[pixel] = float4(0.0f, 0.0f, 0.0f, 0.0f);
            } else {
                const float3 bg = backdrop(p.bg_color, p.background, pixel_dir);
                g_output[pixel] = float4(sat(bg.x), sat(bg.y), sat(bg.z), 1.0f);
            }
            return;
        }
    }

    float3 accum = float3(0.0f, 0.0f, 0.0f);
    float alpha_sum = 0.0f;
    float fade_sum = 0.0f;

    const int grid = p.grid;
    for (int sy = 0; sy < grid; ++sy) {
        for (int sx = 0; sx < grid; ++sx) {
            const int sx_seed = x * 131 + sx;
            const int sy_seed = y * 131 + sy;
            const float jx = ((float)sx + jitter(sx_seed, y)) / (float)grid;
            const float jy = ((float)sy + jitter(sy_seed, x)) / (float)grid;
            const float ndc_x = (((float)x + jx) / (float)p.width * 2.0f - 1.0f) * p.aspect;
            const float ndc_y = 1.0f - ((float)y + jy) / (float)p.height * 2.0f;
            const float3 dir = normalize3(forward + right * (ndc_x * p.tan_half_fov) +
                                          up * (ndc_y * p.tan_half_fov));

            // ---- intersection
            float t_sphere = -1.0f;
            {
                const float b = dot(eye, dir);
                const float c = dot(eye, eye) - kSphereRadius * kSphereRadius;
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

            // Misses only affect coverage; the backdrop is composited in display
            // space after tonemapping.
            if (t_sphere < 0.0f && t_floor < 0.0f) continue;

            const bool hit_floor = t_floor > 0.0f && (t_sphere < 0.0f || t_floor < t_sphere);
            const float t_hit = hit_floor ? t_floor : t_sphere;
            const float3 pt = eye + dir * t_hit;

            Surface surf;
            surf.p = pt;
            surf.is_floor = hit_floor;
            float3 n;
            if (hit_floor) {
                n = float3(0.0f, 1.0f, 0.0f);
                surf.u = pt.x * tiling * 0.5f + 0.5f;
                surf.v = pt.z * tiling * 0.5f + 0.5f;
            } else {
                n = normalize3(pt);
                const float phi = atan2(n.z, n.x);
                const float theta = acos(sat(n.y));
                surf.u = 0.5f + phi / (2.0f * kPi);
                surf.v = theta / kPi;
            }
            surf.n = n;
            {
                const float phi = atan2(n.z, n.x);
                surf.t = normalize3(float3(-sin(phi), 0.0f, cos(phi)));
                surf.b = normalize3(cross(surf.t, n));
            }

            const float u = surf.u * tiling;
            const float v = surf.v * tiling;

            const SlotSample s_base = make_sample(0, u, v);
            const SlotSample s_normal = make_sample(1, u, v);
            const SlotSample s_height = make_sample(2, u, v);
            const SlotSample s_rough = make_sample(3, u, v);
            // Reuse the packed-map fetch when ARM/ORM feeds both slots.
            SlotSample s_metal = make_sample(4, u, v);
            if (p.share_arm != 0 && s_rough.used) s_metal = s_rough;
            const SlotSample s_ao = make_sample(5, u, v);
            const SlotSample s_emis = make_sample(6, u, v);
            const SlotSample s_spec = make_sample(7, u, v);

            float3 base = slot_rgb(s_base, float3(0.72f, 0.72f, 0.72f));
            float metallic = slot_scalar(4, s_metal, 0.0f);
            float roughness = slot_scalar(3, s_rough, 0.55f);
            if (p.spec_gloss != 0) {
                const float gloss = slot_scalar(3, s_rough, 0.5f);
                roughness = clamp(1.0f - gloss, 0.04f, 1.0f);
                const float3 spec_tint = slot_rgb(s_spec, float3(0.04f, 0.04f, 0.04f));
                base = mixv(base, spec_tint, 0.35f);
            }
            roughness = clamp(roughness, 0.045f, 1.0f);
            if (p.debug_rough >= 0.0f) roughness = p.debug_rough;
            metallic = sat(metallic);
            if (hit_floor) {
                // The backdrop must not mirror the studio at grazing angles.
                roughness = max(roughness, 0.85f);
                metallic = 0.0f;
            }
            const float ao = slot_scalar(5, s_ao, 1.0f);
            // A finite key size widens the highlight and the shadow penumbra
            // without integrating over the source's solid angle.
            const float direct_rough = sqrt(roughness * roughness + key_size * key_size * 0.25f);

            float3 n_shade = n;
            if (s_normal.used && p.normal_strength > 0.0f) {
                float nx = s_normal.rgba.x * 2.0f - 1.0f;
                float ny = s_normal.rgba.y * 2.0f - 1.0f;
                // bit0 = flip green: DirectX-normal maps are supplied as-is.
                if ((p.slot_flags[1] & 1) != 0) ny = -ny;
                const float nz = sqrt(max(0.0f, 1.0f - nx * nx - ny * ny));
                nx *= p.normal_strength;
                ny *= p.normal_strength;
                n_shade = normalize3(surf.t * nx + surf.b * ny + n * max(nz, 0.05f));
            }
            // Displacement adds large-scale relief (e.g. plank gaps) on top of the
            // normal-mapped detail, matching the CPU backend.
            if (s_height.used && p.height_strength > 0.0f) {
                const float h0 = slot_scalar(2, s_height, 0.5f);
                const float hu =
                    slot_scalar(2, make_sample(2, u + p.height_texel_w * tiling, v), h0);
                const float hv =
                    slot_scalar(2, make_sample(2, u, v + p.height_texel_h * tiling), h0);
                const float strength = p.height_strength * 6.0f;
                n_shade = normalize3(n_shade - surf.t * ((hu - h0) * strength) -
                                     surf.b * ((hv - h0) * strength));
            }

            const float3 view = normalize3(eye - pt);
            if (dot(n_shade, view) < 0.0f) n_shade = n;

            const float3 f0 = mixv(float3(0.04f, 0.04f, 0.04f), base, metallic);
            const float3 diffuse = base * (1.0f - metallic);

            float3 color = float3(0.0f, 0.0f, 0.0f);

            // Key light, with the floor shadowed by the sphere. The penumbra
            // widens with the key's angular size, exactly like the CPU path.
            {
                const float3 l = rig.key_dir;
                float shadow = 1.0f;
                const float b = dot(pt, l);
                const float c = dot(pt, pt) - kSphereRadius * kSphereRadius;
                const float disc = b * b - c;
                if (!hit_floor && disc > 0.0f) {
                    shadow = 1.0f;
                } else if (disc > 0.0f) {
                    const float t0 = -b - sqrt(disc);
                    if (t0 > 1e-4f) {
                        const float3 closest = pt + l * b;
                        const float d = length(closest);
                        shadow = smoothstepf(1.0f - 0.04f - key_size * 0.5f,
                                             1.0f + 0.16f + key_size * 1.5f, d);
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
                float3 irradiance;
                float3 spec_env;
                if (p.env_mode == 1) {
                    const float3 n_rot = rotate_y(n_shade, -p.env_rotation);
                    irradiance = g_irradiance.SampleLevel(g_environment_sampler,
                                                          equirect_uv(n_rot), 0.0f).rgb;

                    const float3 refl_rot =
                        rotate_y(reflect_dir(dir * -1.0f, n_shade), -p.env_rotation);
                    const float lod = sat(roughness) * p.env_lod_scale;
                    spec_env = g_environment.SampleLevel(g_environment_sampler,
                                                         equirect_uv(refl_rot), lod).rgb;
                } else {
                    irradiance = mixv(env_color(rig, n_shade, 0.35f, 1.0f),
                                      float3(0.46f, 0.48f, 0.52f), 0.55f);
                    const float3 refl = reflect_dir(dir * -1.0f, n_shade);
                    const float3 sharp =
                        env_color(rig, refl, p.rim_intensity, mixf(1.0f, 3.0f, roughness));
                    const float3 avg = float3(0.46f, 0.48f, 0.52f);
                    // A satin surface (roughness ~0.4) must already show a broad
                    // soft sheen; the old 0.34..0.96 band kept the key lobe a
                    // hard hotspot until roughness was nearly 1.
                    const float blur = smoothstepf(0.12f, 0.85f, roughness);
                    spec_env = mixv(sharp, avg, blur);
                }
                const float3 f = fresnel_schlick(f0, dot(n_shade, view));
                const float3 env_diffuse = irradiance * diffuse * env_intensity * ao;
                const float3 env_spec = spec_env * f * env_intensity * (1.0f + (ao - 1.0f) * 0.65f);
                color = color + env_diffuse + env_spec;
            }

            if (hit_floor) {
                color = color * 0.50f;
                const float radial = sqrt(pt.x * pt.x + pt.z * pt.z);
                const float contact = mixf(0.35f, 1.0f, smoothstepf(1.02f, 2.4f, radial));
                color = color * contact;
                fade_sum = fade_sum + smoothstepf(2.2f, 6.0f, radial);
            }

            if (s_emis.used) color = color + float3(s_emis.rgba.x, s_emis.rgba.y, s_emis.rgba.z);

            accum = accum + color;
            alpha_sum = alpha_sum + 1.0f;
        }
    }

    const float inv = 1.0f / (float)(grid * grid);
    const float alpha = sat(alpha_sum * inv);
    float3 c = alpha > 1e-4f ? accum * (inv / alpha) : float3(0.0f, 0.0f, 0.0f);

    c = c * exposure;
    if (p.tonemap == 0) {
        const float a = 2.51f, b = 0.03f, cc = 2.43f, d = 0.59f, e = 0.14f;
        c = float3(sat((c.x * (a * c.x + b)) / (c.x * (cc * c.x + d) + e)),
                   sat((c.y * (a * c.y + b)) / (c.y * (cc * c.y + d) + e)),
                   sat((c.z * (a * c.z + b)) / (c.z * (cc * c.z + d) + e)));
    } else if (p.tonemap == 1) {
        // AgX fit: clamp the input first so highlights roll off to a near-white
        // shoulder instead of hard-clipping to 1.0 — must match the CPU backend
        // exactly or GPU/CPU parity drops on bright regions.
        c = float3(agx_tonemap(c.x), agx_tonemap(c.y), agx_tonemap(c.z));
    } else if (p.tonemap == 2) {
        c = float3(c.x / (1.0f + c.x), c.y / (1.0f + c.y), c.z / (1.0f + c.z));
    } else {
        c = float3(sat(c.x), sat(c.y), sat(c.z));
    }

    float3 display = encode_display(c);

    // Floor fades into the backdrop after tonemapping to avoid a seam.
    const float fade = sat(fade_sum * inv);
    const float3 bg = backdrop(p.bg_color, p.background, pixel_dir);
    if (fade > 0.0f) display = mixv(display, bg, fade);

    // Transparent output keeps straight alpha; opaque output composites the
    // backdrop into RGB and advertises alpha=1 (see the MSL kernel for why).
    if (p.background != 0) display = bg + (display - bg) * alpha;
    const float out_alpha = (p.background == 0) ? alpha : 1.0f;
    g_output[pixel] = float4(sat(display.x), sat(display.y), sat(display.z), out_alpha);
}
