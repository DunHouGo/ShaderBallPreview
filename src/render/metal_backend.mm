// SPDX-License-Identifier: MIT
//
// Metal compute backend (Apple Silicon first).
//
// Why compute instead of a render pipeline: the preview is a per-pixel analytic
// shading problem with no raster geometry, so one compute dispatch with
// supersampling inside the kernel is the simplest correct mapping, and it needs
// no drawable/swapchain — batch and MCP use cases have no window.
//
// Shader handling: the MSL source is embedded at build time and compiled with
// -newLibraryWithSource: at startup. That keeps the build free of the offline
// Metal toolchain component while still using the real Metal compiler. Devices
// with unified memory use shared textures, so readback is a plain memcpy.

#include "metal_backend.hpp"

#import <Foundation/Foundation.h>
#import <Metal/Metal.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstring>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "environment.hpp"
#include "material_textures.hpp"
#include "pbr_params.h"
#include "pbr_preview_source.h"
#include "sbp/core/log.hpp"
#include "sbp/render/backend.hpp"
#include "sbp/render/image_io.hpp"

namespace sbp {

namespace {

/// One compiled library/pipeline per process: the batch engine creates one
/// backend per worker, and MSL compilation is the dominant start-up cost.
struct SharedPipeline {
    std::mutex mutex;
    id<MTLDevice> device = nil;
    id<MTLLibrary> library = nil;
    id<MTLComputePipelineState> pipeline = nil;
};

SharedPipeline& shared_pipeline() {
    static SharedPipeline instance;
    return instance;
}

constexpr int kSlotCount = SBP_SLOT_COUNT;
constexpr int kUnusedSlot = -999;

float radians_of(float deg) { return deg * 3.14159265358979f / 180.0f; }

/// IEEE-754 binary32 -> binary16 (round to nearest even), for RGBA16Float uploads.
std::uint16_t float_to_half_bits(float value) {
    std::uint32_t bits = 0;
    std::memcpy(&bits, &value, sizeof(bits));
    const std::uint32_t sign = (bits >> 16) & 0x8000u;
    std::int32_t exponent = static_cast<std::int32_t>((bits >> 23) & 0xFFu) - 127;
    std::uint32_t mantissa = bits & 0x7FFFFFu;

    if (exponent > 15) return static_cast<std::uint16_t>(sign | 0x7C00u);   // overflow -> inf
    if (exponent < -24) return static_cast<std::uint16_t>(sign);            // underflow -> 0
    if (exponent < -14) {
        // subnormal: shift the implicit bit into the mantissa
        const std::uint32_t shift = static_cast<std::uint32_t>(-exponent - 14);
        mantissa = (mantissa | 0x800000u) >> (shift + 1);
        const std::uint32_t rounded = (mantissa + 1u) >> 1;
        return static_cast<std::uint16_t>(sign | rounded);
    }
    const std::uint32_t half_exp = static_cast<std::uint32_t>(exponent + 15) << 10;
    const std::uint32_t half_mant = (mantissa + 0x1000u) >> 13;   // round to nearest
    return static_cast<std::uint16_t>(sign | half_exp | half_mant);
}

std::string ns_to_string(NSError* error) {
    if (error == nil) return "unknown error";
    const char* text = error.localizedDescription.UTF8String;
    return std::string(text != nullptr ? text : "unknown error");
}

}  // namespace

class MetalBackend final : public IRenderBackend {
public:
    explicit MetalBackend(id<MTLDevice> device) : device_(device) {
        queue_ = [device_ newCommandQueue];
    }

    [[nodiscard]] const char* name() const noexcept override { return "metal"; }
    [[nodiscard]] bool is_gpu() const noexcept override { return true; }

    [[nodiscard]] Result<std::string> device_info() const override {
        const char* raw_name = device_.name.UTF8String;
        std::string info(raw_name != nullptr ? raw_name : "Metal device");
        info += device_.hasUnifiedMemory ? " (unified memory)" : " (discrete memory)";
        return info;
    }

    Result<bool> init() {
        @autoreleasepool {
            SharedPipeline& shared = shared_pipeline();
            std::lock_guard<std::mutex> lock(shared.mutex);
            if (shared.device != nil && shared.device == device_ && shared.pipeline != nil) {
                library_ = shared.library;
                pipeline_ = shared.pipeline;
                dummy_ = make_texture_1x1();
                return true;
            }

            NSError* error = nil;
            NSString* source = [NSString stringWithUTF8String:sbp::metal::kPbrPreviewMSL];
            if (source == nil) {
                return make_error(ErrorCode::Internal, "embedded Metal source is not UTF-8", "metal");
            }
            // Fast math: transcendentals (acos/exp/pow) dominate the kernel and
            // the preview tolerates ~1e-4 relative error; parity is guarded by
            // the PSNR test rather than by exact bit equality with the CPU path.
            MTLCompileOptions* options = [[MTLCompileOptions alloc] init];
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wdeprecated-declarations"
            options.fastMathEnabled = YES;
#pragma clang diagnostic pop
            library_ = [device_ newLibraryWithSource:source options:options error:&error];
            if (library_ == nil) {
                return make_error(ErrorCode::RenderFailed,
                                  "Metal shader compilation failed: " + ns_to_string(error), "metal");
            }
            id<MTLFunction> function = [library_ newFunctionWithName:@"pbr_preview"];
            if (function == nil) {
                return make_error(ErrorCode::RenderFailed,
                                  "kernel 'pbr_preview' not found in Metal library", "metal");
            }
            pipeline_ = [device_ newComputePipelineStateWithFunction:function error:&error];
            if (pipeline_ == nil) {
                return make_error(ErrorCode::RenderFailed,
                                  "Metal pipeline creation failed: " + ns_to_string(error), "metal");
            }
            dummy_ = make_texture_1x1();

            shared.device = device_;
            shared.library = library_;
            shared.pipeline = pipeline_;
            return true;
        }
    }

    [[nodiscard]] Result<bool> prepare(const MaterialSet& material,
                                      const RenderSettings& settings) override {
        material_ = material;
        slot_textures_.fill(nil);
        slot_params_ = {};

        std::string error;
        if (!resolve_material_textures(material_, textures_, error)) {
            return make_error(ErrorCode::IoError, error, material_.name);
        }

        struct SlotRef {
            int index;
            const TextureSlot* slot;
        };
        const std::array<SlotRef, kSlotCount> refs{{
            {0, &textures_.base},
            {1, &textures_.normal},
            {2, &textures_.height},
            {3, &textures_.roughness},
            {4, &textures_.metallic},
            {5, &textures_.ao},
            {6, &textures_.emissive},
            {7, &textures_.specular},
        }};

        std::unordered_map<const Texture2D*, id<MTLTexture>> uploaded;
        for (const auto& ref : refs) {
            if (!ref.slot->valid()) {
                slot_textures_[static_cast<std::size_t>(ref.index)] = dummy_;
                slot_params_.slot_chan[static_cast<std::size_t>(ref.index)] = kUnusedSlot;
                continue;
            }
            auto it = uploaded.find(ref.slot->tex);
            if (it == uploaded.end()) {
                id<MTLTexture> texture = upload_texture(*ref.slot->tex);
                if (texture == nil) {
                    return make_error(ErrorCode::RenderFailed, "texture upload failed", "metal");
                }
                it = uploaded.emplace(ref.slot->tex, texture).first;
            }
            slot_textures_[static_cast<std::size_t>(ref.index)] = it->second;
            slot_params_.slot_chan[static_cast<std::size_t>(ref.index)] = ref.slot->channel;
            slot_params_.slot_flags[static_cast<std::size_t>(ref.index)] = ref.slot->flip_green ? 1 : 0;
        }

        // Roughness and metallic frequently come from the same packed map
        // (ARM/ORM). Sampling it twice costs one full bilinear fetch per sample.
        slot_params_.share_arm =
            (textures_.roughness.valid() && textures_.metallic.valid() &&
             textures_.roughness.tex == textures_.metallic.tex)
                ? 1
                : 0;

        // Environment map: per-render setting, loaded once per backend instance.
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
            env_texture_ = nil;
            irradiance_texture_ = nil;
        } else if (env_path.empty()) {
            env_.clear();
            env_loaded_path_.clear();
            env_texture_ = nil;
            irradiance_texture_ = nil;
        }
        if (env_.valid) {
            if (env_texture_ == nil) env_texture_ = upload_environment(env_);
            if (std::getenv("SBP_DEBUG_ENV") != nullptr && env_texture_ != nil) {
                std::fprintf(stderr, "[env] levels=%zu max_lod=%.2f tex_mips=%lu",
                             env_.levels.size(), static_cast<double>(env_.max_lod()),
                             static_cast<unsigned long>(env_texture_.mipmapLevelCount));
                for (const auto& level : env_.levels)
                    std::fprintf(stderr, " %dx%d", level.width, level.height);
                std::fprintf(stderr, "\n");
            }
            if (irradiance_texture_ == nil) irradiance_texture_ = upload_irradiance(env_);
            if (env_texture_ == nil || irradiance_texture_ == nil) {
                return make_error(ErrorCode::RenderFailed, "environment upload failed", "metal");
            }
        }

        if (textures_.height.valid()) {
            slot_params_.height_texel_w = 1.0f / static_cast<float>(textures_.height.tex->width);
            slot_params_.height_texel_h = 1.0f / static_cast<float>(textures_.height.tex->height);
        } else {
            slot_params_.height_texel_w = 1.0f / 1024.0f;
            slot_params_.height_texel_h = 1.0f / 1024.0f;
        }
        return true;
    }

    [[nodiscard]] Result<PreviewResult> render(const RenderSettings& settings) override {
        @autoreleasepool {
            if (settings.width == 0 || settings.height == 0) {
                return make_error(ErrorCode::InvalidArgument, "zero-sized render target", "metal");
            }
            const std::uint32_t width = std::min<std::uint32_t>(settings.width, 8192);
            const std::uint32_t height = std::min<std::uint32_t>(settings.height, 8192);
            const std::uint32_t spp = std::clamp<std::uint32_t>(settings.spp, 1, 64);
            const int grid = std::max(1, static_cast<int>(std::lround(std::sqrt(static_cast<double>(spp)))));

            ScopedTimer timer;
            id<MTLTexture> target = ensure_target(width, height);
            if (target == nil) {
                return make_error(ErrorCode::RenderFailed, "cannot allocate Metal render target", "metal");
            }

            SbpPbrParams params = slot_params_;
            fill_params(params, settings, width, height, grid);

            id<MTLBuffer> buffer =
                [device_ newBufferWithBytes:&params
                                     length:sizeof(SbpPbrParams)
                                    options:MTLResourceStorageModeShared];
            if (buffer == nil) {
                return make_error(ErrorCode::OutOfMemory, "cannot allocate Metal parameter buffer", "metal");
            }

            id<MTLCommandBuffer> command = [queue_ commandBuffer];
            id<MTLComputeCommandEncoder> encoder = [command computeCommandEncoder];
            [encoder setComputePipelineState:pipeline_];
            [encoder setBuffer:buffer offset:0 atIndex:0];
            for (int i = 0; i < kSlotCount; ++i) {
                [encoder setTexture:slot_textures_[static_cast<std::size_t>(i)]
                       atIndex:static_cast<NSUInteger>(i)];
            }
            [encoder setTexture:target atIndex:static_cast<NSUInteger>(kSlotCount)];
            [encoder setTexture:(env_.valid ? env_texture_ : dummy_) atIndex:9];
            [encoder setTexture:(env_.valid ? irradiance_texture_ : dummy_) atIndex:10];

            const MTLSize threads = MTLSizeMake(width, height, 1);
            const MTLSize group = MTLSizeMake(16, 16, 1);
            [encoder dispatchThreads:threads threadsPerThreadgroup:group];
            [encoder endEncoding];

            [command commit];
            [command waitUntilCompleted];
            if (command.status == MTLCommandBufferStatusError) {
                return make_error(ErrorCode::RenderFailed,
                                  "Metal command buffer failed: " + ns_to_string(command.error), "metal");
            }

            ImageBuffer image;
            image.width = width;
            image.height = height;
            image.format = ImageBuffer::Format::Rgba8;
            image.pixels.resize(static_cast<std::size_t>(width) * height * 4u);
            [target getBytes:image.pixels.data()
                 bytesPerRow:static_cast<NSUInteger>(width) * 4u
              fromRegion:MTLRegionMake2D(0, 0, width, height)
             mipmapLevel:0];

            PreviewResult result;
            result.image = std::move(image);
            result.stats.backend = "metal";
            result.stats.device_name = device_info().value_or("Metal device");
            result.stats.cpu_ms = timer.elapsed_ms();
            const double gpu_start = command.GPUStartTime;
            const double gpu_end = command.GPUEndTime;
            result.stats.gpu_ms = gpu_end > gpu_start ? (gpu_end - gpu_start) * 1000.0 : 0.0;
            result.stats.samples_rendered = static_cast<std::uint32_t>(grid * grid);
            result.stats.vram_bytes =
                texture_bytes_ + static_cast<std::uint64_t>(width) *
                                     static_cast<std::uint64_t>(height) * 4u;
            result.stats.warnings = textures_.warnings;
            return result;
        }
    }

    void release_material() override {
        slot_textures_.fill(nil);
        textures_.clear();
        env_.clear();
        env_loaded_path_.clear();
        env_texture_ = nil;
        irradiance_texture_ = nil;
        texture_bytes_ = 0;
    }

private:
    id<MTLTexture> make_texture_1x1() {
        MTLTextureDescriptor* descriptor = [MTLTextureDescriptor
            texture2DDescriptorWithPixelFormat:MTLPixelFormatRGBA32Float
                                         width:1
                                        height:1
                                      mipmapped:NO];
        descriptor.usage = MTLTextureUsageShaderRead;
        descriptor.storageMode = MTLStorageModeShared;
        id<MTLTexture> texture = [device_ newTextureWithDescriptor:descriptor];
        const float white[4] = {0.0f, 0.0f, 0.0f, 1.0f};
        [texture replaceRegion:MTLRegionMake2D(0, 0, 1, 1)
                   mipmapLevel:0
                     withBytes:white
                   bytesPerRow:16];
        return texture;
    }

    id<MTLTexture> upload_texture(const Texture2D& source) {
        // half precision halves the texel footprint; the kernel is texture
        // bandwidth bound (8 bilinear fetches per sample), and half is ample for
        // 8/16-bit source maps. Parity is guarded by the PSNR test.
        MTLTextureDescriptor* descriptor = [MTLTextureDescriptor
            texture2DDescriptorWithPixelFormat:MTLPixelFormatRGBA16Float
                                         width:static_cast<NSUInteger>(source.width)
                                        height:static_cast<NSUInteger>(source.height)
                                      mipmapped:NO];
        descriptor.usage = MTLTextureUsageShaderRead;
        descriptor.storageMode = MTLStorageModeShared;
        id<MTLTexture> texture = [device_ newTextureWithDescriptor:descriptor];
        if (texture == nil) return nil;

        const std::size_t texels = static_cast<std::size_t>(source.width) *
                                   static_cast<std::size_t>(source.height) * 4u;
        std::vector<std::uint16_t> half_pixels(texels);
        for (std::size_t i = 0; i < texels; ++i) {
            half_pixels[i] = float_to_half_bits(source.data[i]);
        }
        [texture replaceRegion:MTLRegionMake2D(0, 0, static_cast<NSUInteger>(source.width),
                                               static_cast<NSUInteger>(source.height))
                   mipmapLevel:0
                     withBytes:half_pixels.data()
                   bytesPerRow:static_cast<NSUInteger>(source.width) * 4u * 2u];
        const auto texel_bytes = static_cast<std::uint64_t>(source.width) *
                                 static_cast<std::uint64_t>(source.height) * 4u * 2u;
        texture_bytes_ += texel_bytes;
        return texture;
    }

    id<MTLTexture> upload_environment(const Environment& environment) {
        const EnvLevel& base = environment.levels.front();
        MTLTextureDescriptor* descriptor = [MTLTextureDescriptor
            texture2DDescriptorWithPixelFormat:MTLPixelFormatRGBA16Float
                                         width:static_cast<NSUInteger>(base.width)
                                        height:static_cast<NSUInteger>(base.height)
                                     mipmapped:YES];
        descriptor.mipmapLevelCount = environment.levels.size();
        descriptor.usage = MTLTextureUsageShaderRead;
        descriptor.storageMode = MTLStorageModeShared;
        id<MTLTexture> texture = [device_ newTextureWithDescriptor:descriptor];
        if (texture == nil) return nil;

        for (std::size_t level = 0; level < environment.levels.size(); ++level) {
            const EnvLevel& source = environment.levels[level];
            const std::size_t texels = static_cast<std::size_t>(source.width) *
                                       static_cast<std::size_t>(source.height) * 4u;
            std::vector<std::uint16_t> half_pixels(texels);
            for (std::size_t i = 0; i < texels; ++i) {
                half_pixels[i] = float_to_half_bits(source.rgba[i]);
            }
            [texture replaceRegion:MTLRegionMake2D(0, 0, static_cast<NSUInteger>(source.width),
                                                   static_cast<NSUInteger>(source.height))
                       mipmapLevel:static_cast<NSUInteger>(level)
                         withBytes:half_pixels.data()
                       bytesPerRow:static_cast<NSUInteger>(source.width) * 4u * 2u];
        }
        texture_bytes_ += static_cast<std::uint64_t>(texture.width) * texture.height * 8u;
        return texture;
    }

    id<MTLTexture> upload_irradiance(const Environment& environment) {
        const EnvLevel& source = environment.irradiance;
        if (source.empty()) return nil;
        MTLTextureDescriptor* descriptor = [MTLTextureDescriptor
            texture2DDescriptorWithPixelFormat:MTLPixelFormatRGBA16Float
                                         width:static_cast<NSUInteger>(source.width)
                                        height:static_cast<NSUInteger>(source.height)
                                      mipmapped:NO];
        descriptor.usage = MTLTextureUsageShaderRead;
        descriptor.storageMode = MTLStorageModeShared;
        id<MTLTexture> texture = [device_ newTextureWithDescriptor:descriptor];
        if (texture == nil) return nil;

        const std::size_t texels = static_cast<std::size_t>(source.width) *
                                   static_cast<std::size_t>(source.height) * 4u;
        std::vector<std::uint16_t> half_pixels(texels);
        for (std::size_t i = 0; i < texels; ++i) {
            half_pixels[i] = float_to_half_bits(source.rgba[i]);
        }
        [texture replaceRegion:MTLRegionMake2D(0, 0, static_cast<NSUInteger>(source.width),
                                               static_cast<NSUInteger>(source.height))
                   mipmapLevel:0
                     withBytes:half_pixels.data()
                   bytesPerRow:static_cast<NSUInteger>(source.width) * 4u * 2u];
        return texture;
    }

    id<MTLTexture> ensure_target(std::uint32_t width, std::uint32_t height) {
        if (target_ != nil && target_width_ == width && target_height_ == height) return target_;
        MTLTextureDescriptor* descriptor = [MTLTextureDescriptor
            texture2DDescriptorWithPixelFormat:MTLPixelFormatRGBA8Unorm
                                         width:width
                                        height:height
                                      mipmapped:NO];
        descriptor.usage = MTLTextureUsageShaderWrite;
        descriptor.storageMode = MTLStorageModeShared;
        target_ = [device_ newTextureWithDescriptor:descriptor];
        target_width_ = width;
        target_height_ = height;
        return target_;
    }

    void fill_params(SbpPbrParams& p, const RenderSettings& settings, std::uint32_t width,
                     std::uint32_t height, int grid) {
        const float yaw = radians_of(settings.camera.yaw_deg);
        const float pitch = radians_of(settings.camera.pitch_deg);
        const float dist = 4.8f * std::max(settings.camera.distance_scale, 0.2f);
        const float ex = std::sin(yaw) * std::cos(pitch) * dist;
        const float ey = std::sin(pitch) * dist;
        const float ez = std::cos(yaw) * std::cos(pitch) * dist;

        float fx = -ex, fy = -ey, fz = -ez;
        const float fl = std::sqrt(fx * fx + fy * fy + fz * fz);
        fx /= fl;
        fy /= fl;
        fz /= fl;

        float rx = fy * 0.0f - fz * 1.0f;
        float ry = fz * 0.0f - fx * 0.0f;
        float rz = fx * 1.0f - fy * 0.0f;
        const float rl = std::sqrt(rx * rx + ry * ry + rz * rz);
        rx /= rl;
        ry /= rl;
        rz /= rl;

        const float ux = ry * fz - rz * fy;
        const float uy = rz * fx - rx * fz;
        const float uz = rx * fy - ry * fx;

        p.eye[0] = ex; p.eye[1] = ey; p.eye[2] = ez; p.eye[3] = 1.0f;
        p.forward[0] = fx; p.forward[1] = fy; p.forward[2] = fz; p.forward[3] = 0.0f;
        p.right[0] = rx; p.right[1] = ry; p.right[2] = rz; p.right[3] = 0.0f;
        p.up[0] = ux; p.up[1] = uy; p.up[2] = uz; p.up[3] = 0.0f;

        const float el = radians_of(settings.lighting.key_elevation_deg);
        const float az = radians_of(settings.lighting.key_azimuth_deg);
        const float kx = std::cos(el) * std::cos(az);
        const float ky = std::sin(el);
        const float kz = std::cos(el) * std::sin(az);
        p.key_dir[0] = kx; p.key_dir[1] = ky; p.key_dir[2] = kz; p.key_dir[3] = 0.0f;

        float fdx = -kx * 0.75f, fdy = 0.25f, fdz = -kz * 0.75f;
        const float fdl = std::sqrt(fdx * fdx + fdy * fdy + fdz * fdz);
        p.fill_dir[0] = fdx / fdl; p.fill_dir[1] = fdy / fdl; p.fill_dir[2] = fdz / fdl; p.fill_dir[3] = 0.0f;

        float mrx = kz, mry = 0.45f, mrz = -kx;
        const float mrl = std::sqrt(mrx * mrx + mry * mry + mrz * mrz);
        p.rim_dir[0] = mrx / mrl; p.rim_dir[1] = mry / mrl; p.rim_dir[2] = mrz / mrl; p.rim_dir[3] = 0.0f;

        p.bg_color[0] = settings.bg_color[0];
        p.bg_color[1] = settings.bg_color[1];
        p.bg_color[2] = settings.bg_color[2];
        p.bg_color[3] = 1.0f;

        p.tan_half_fov = std::tan(radians_of(settings.camera.fov_y_deg) * 0.5f);
        p.aspect = static_cast<float>(width) / static_cast<float>(height);
        p.tiling = settings.tiling;
        p.normal_strength = settings.normal_strength;
        p.height_strength = settings.height_strength;
        p.exposure = settings.exposure;
        p.env_rotation = radians_of(settings.lighting.env_rotation_deg);
        p.key_intensity = settings.lighting.key_intensity;
        p.fill_intensity = settings.lighting.fill_intensity;
        p.env_intensity = settings.lighting.env_intensity;
        p.floor_y = -1.0f;
        p.env_mode = env_.valid ? 1 : 0;
        p.env_levels = static_cast<int>(env_.levels.size());
        p.env_lod_scale = env_.max_lod();
        p.ambient = settings.lighting.ambient;
        p.key_size = radians_of(settings.lighting.key_size_deg);
        p.rim_intensity = settings.lighting.rim_intensity;
        p.key_color[0] = settings.lighting.key_color[0];
        p.key_color[1] = settings.lighting.key_color[1];
        p.key_color[2] = settings.lighting.key_color[2];
        p.key_color[3] = 1.0f;
        p.fill_color[0] = settings.lighting.fill_color[0];
        p.fill_color[1] = settings.lighting.fill_color[1];
        p.fill_color[2] = settings.lighting.fill_color[2];
        p.fill_color[3] = 1.0f;

        {
            const char* dbg = std::getenv("SBP_DEBUG_ROUGH");
            p.debug_rough = dbg != nullptr ? static_cast<float>(std::atof(dbg)) : -1.0f;
        }
        p.width = static_cast<int>(width);
        p.height = static_cast<int>(height);
        p.grid = grid;
        p.tonemap = static_cast<int>(settings.tonemap);
        p.background = static_cast<int>(settings.background);
        p.floor_on = settings.lighting.ground_plane ? 1 : 0;
        p.spec_gloss = textures_.spec_glossiness ? 1 : 0;
    }

    id<MTLDevice> device_ = nil;
    id<MTLCommandQueue> queue_ = nil;
    id<MTLLibrary> library_ = nil;
    id<MTLComputePipelineState> pipeline_ = nil;
    id<MTLTexture> dummy_ = nil;
    id<MTLTexture> target_ = nil;
    std::uint32_t target_width_ = 0;
    std::uint32_t target_height_ = 0;

    MaterialSet material_;
    MaterialTextures textures_;
    Environment env_;
    std::string env_loaded_path_;
    id<MTLTexture> env_texture_ = nil;
    id<MTLTexture> irradiance_texture_ = nil;
    SbpPbrParams slot_params_{};
    std::array<id<MTLTexture>, kSlotCount> slot_textures_{};
    std::uint64_t texture_bytes_ = 0;
};

bool metal_backend_available() {
    @autoreleasepool {
        id<MTLDevice> device = MTLCreateSystemDefaultDevice();
        return device != nil;
    }
}

Result<std::unique_ptr<IRenderBackend>> make_metal_backend() {
    @autoreleasepool {
        id<MTLDevice> device = MTLCreateSystemDefaultDevice();
        if (device == nil) {
            return make_error(ErrorCode::GpuUnavailable, "no Metal device on this machine", "metal");
        }
        auto backend = std::unique_ptr<MetalBackend>(new MetalBackend(device));
        auto initialised = backend->init();
        if (!initialised.ok()) return initialised.error();
        return std::unique_ptr<IRenderBackend>(std::move(backend));
    }
}

}  // namespace sbp
