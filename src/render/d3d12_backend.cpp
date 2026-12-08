// SPDX-License-Identifier: MIT
//
// Direct3D 12 compute backend.
//
// Structure mirrors the Metal backend: one embedded HLSL kernel compiled at
// runtime by D3DCompile (no fxc.exe at build time, no .cso to ship), a single
// shared device/queue/PSO, and per-instance command lists so a batch run can
// drive several backends from several threads. The shader is a term-for-term
// port of src/render/cpu_backend.cpp, which is the PSNR reference.
//
// Everything a render needs lives in three places:
//   * a 336-byte parameter block (shaders/metal/pbr_params.h) uploaded into a
//     persistent buffer each frame and bound as a structured buffer (a constant
//     buffer would repack its scalar arrays to 16-byte strides);
//   * eight material textures plus the environment chain and its irradiance
//     map, bound as one SRV table;
//   * an R32G32B32A32_FLOAT target written through a typed UAV, then copied to a
//     readback buffer so the byte conversion happens in C++ with exactly the
//     same rounding as the CPU resolve step.
//
// Timestamps are not queried: gpu_ms is the queue round-trip (execute -> fence
// signalled), which is what a preview caller actually waits for.

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif

#include <windows.h>

#include <d3d12.h>
#include <d3dcompiler.h>
#include <dxgi1_4.h>
#include <wrl/client.h>

#include <algorithm>
#include <cfloat>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

#include "pbr_params.h"

#include "d3d12_backend.hpp"

#include "environment.hpp"
#include "material_textures.hpp"
#include "pbr_preview_hlsl.h"

#include "sbp/core/log.hpp"
#include "sbp/render/image_io.hpp"

#ifndef SBP_HAVE_D3D12
#error "This translation unit only builds when SBP_ENABLE_D3D12 is on."
#endif

namespace sbp {
namespace {

using Microsoft::WRL::ComPtr;

constexpr std::uint32_t kSlotCount = SBP_SLOT_COUNT;   // 8 material slots
constexpr std::uint32_t kSrvCount = 12;                // t0..t11 in the kernel
constexpr std::uint32_t kDummyLowSrv = 8;              // t8: unused by the kernel
constexpr std::uint32_t kEnvSrv = 9;                   // t9: environment chain
constexpr std::uint32_t kIrradianceSrv = 10;           // t10: irradiance map
constexpr std::uint32_t kDummyHighSrv = 11;            // t11: unused by the kernel
constexpr std::uint32_t kParamSrv = 12;                // t12: parameter block (structured buffer)
constexpr int kUnusedSlot = -999;                      // matches pbr_params.h
constexpr std::uint32_t kThreadsX = 8;
constexpr std::uint32_t kThreadsY = 8;
constexpr std::uint32_t kParamBufferBytes = 512;       // >= sizeof(SbpPbrParams)
constexpr std::uint32_t kMaxDimension = 8192;
constexpr float kFloorY = -1.0f;                       // mirrors cpu_backend.cpp

/// Same proof as the C++ side: the struct is all 4-byte scalars and scalar
/// arrays, so the sum of the field sizes is 336 and any HLSL padding would show
/// up as a reflected cbuffer size larger than this. create_pipeline_state()
/// verifies that at runtime through shader reflection.
static_assert(sizeof(SbpPbrParams) == 336, "parameter block must stay 336 bytes");

std::string hr_text(HRESULT hr) {
    char* buffer = nullptr;
    const DWORD length = ::FormatMessageA(
        FORMAT_MESSAGE_ALLOCATE_BUFFER | FORMAT_MESSAGE_FROM_SYSTEM |
            FORMAT_MESSAGE_IGNORE_INSERTS,
        nullptr, static_cast<DWORD>(hr), MAKELANGID(LANG_NEUTRAL, SUBLANG_DEFAULT),
        reinterpret_cast<char*>(&buffer), 0, nullptr);
    std::string text;
    if (length != 0 && buffer != nullptr) {
        text.assign(buffer, static_cast<std::size_t>(length));
        while (!text.empty() && (text.back() == '\n' || text.back() == '\r')) text.pop_back();
    }
    if (buffer != nullptr) ::LocalFree(buffer);

    char code[24];
    std::snprintf(code, sizeof code, " (0x%08lX)", static_cast<unsigned long>(hr));
    return text.empty() ? std::string(code + 1) : text + code;
}

std::string wide_to_utf8(const wchar_t* text) {
    if (text == nullptr || text[0] == L'\0') return std::string();
    const int needed = ::WideCharToMultiByte(CP_UTF8, 0, text, -1, nullptr, 0, nullptr, nullptr);
    if (needed <= 1) return std::string();
    std::string out(static_cast<std::size_t>(needed - 1), '\0');
    ::WideCharToMultiByte(CP_UTF8, 0, text, -1, out.data(), needed, nullptr, nullptr);
    return out;
}

[[nodiscard]] Error gpu_error(std::string message, std::string context) {
    return make_error(ErrorCode::GpuUnavailable, std::move(message), std::move(context));
}

[[nodiscard]] Error render_error(std::string message, std::string context) {
    return make_error(ErrorCode::RenderFailed, std::move(message), std::move(context));
}

D3D12_HEAP_PROPERTIES heap_properties(D3D12_HEAP_TYPE type) {
    D3D12_HEAP_PROPERTIES props{};
    props.Type = type;
    props.CPUPageProperty = D3D12_CPU_PAGE_PROPERTY_UNKNOWN;
    props.MemoryPoolPreference = D3D12_MEMORY_POOL_UNKNOWN;
    props.CreationNodeMask = 1;
    props.VisibleNodeMask = 1;
    return props;
}

D3D12_RESOURCE_BARRIER transition(ID3D12Resource* resource, D3D12_RESOURCE_STATES before,
                                  D3D12_RESOURCE_STATES after) {
    D3D12_RESOURCE_BARRIER barrier{};
    barrier.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
    barrier.Flags = D3D12_RESOURCE_BARRIER_FLAG_NONE;
    barrier.Transition.pResource = resource;
    barrier.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
    barrier.Transition.StateBefore = before;
    barrier.Transition.StateAfter = after;
    return barrier;
}

/// One mip level of float RGBA data, tightly packed (4 floats per texel).
struct LevelView {
    std::uint32_t width = 0;
    std::uint32_t height = 0;
    const float* data = nullptr;
};

/// Device, queue and pipeline shared by every backend instance. Creating a D3D12
/// device costs milliseconds, and batch runs build one backend per thread, so
/// the context is created once and reused; only queue submissions are serialised.
struct GpuContext {
    ComPtr<ID3D12Device> device;
    ComPtr<ID3D12CommandQueue> queue;
    ComPtr<ID3D12RootSignature> root_signature;
    ComPtr<ID3D12PipelineState> pipeline_state;
    std::mutex submit_mutex;
    std::string device_name;
    std::uint64_t vram_bytes = 0;
    std::uint32_t cbuffer_size = 0;
};

struct ContextSlot {
    std::mutex mutex;
    bool tried = false;
    std::shared_ptr<GpuContext> context;
    std::string error;
};

ContextSlot& context_slot() {
    static ContextSlot slot;
    return slot;
}

/// Picks the first D3D12-capable hardware adapter with the most dedicated
/// memory. Software adapters (WARP, virtual display drivers) are skipped: they
/// report DXGI_ADAPTER_FLAG_SOFTWARE and render the preview on the CPU anyway.
Result<ComPtr<ID3D12Device>> create_device(ComPtr<IDXGIFactory4>& factory, std::string& name,
                                           std::uint64_t& vram) {
    HRESULT hr = ::CreateDXGIFactory1(__uuidof(IDXGIFactory4), reinterpret_cast<void**>(
                                                                  factory.GetAddressOf()));
    if (FAILED(hr)) {
        return gpu_error("DXGI factory creation failed: " + hr_text(hr), "d3d12");
    }

    // Hardware adapters only, most dedicated memory first. Software adapters
    // (WARP, virtual display drivers) report DXGI_ADAPTER_FLAG_SOFTWARE and
    // would render the preview on the CPU through a GPU-shaped interface.
    struct Candidate {
        ComPtr<IDXGIAdapter1> adapter;
        std::wstring name;
        std::uint64_t vram = 0;
    };
    std::vector<Candidate> candidates;

    for (UINT index = 0;; ++index) {
        ComPtr<IDXGIAdapter1> adapter;
        if (factory->EnumAdapters1(index, adapter.GetAddressOf()) == DXGI_ERROR_NOT_FOUND) break;
        if (adapter == nullptr) break;

        DXGI_ADAPTER_DESC1 desc{};
        if (FAILED(adapter->GetDesc1(&desc))) continue;
        if ((desc.Flags & DXGI_ADAPTER_FLAG_SOFTWARE) != 0) continue;

        candidates.push_back(Candidate{adapter, desc.Description,
                                       static_cast<std::uint64_t>(desc.DedicatedVideoMemory)});
    }

    std::sort(candidates.begin(), candidates.end(),
              [](const Candidate& a, const Candidate& b) { return a.vram > b.vram; });

    // Capability is decided by actually creating the device: the documented
    // "null device" query returns S_FALSE for supported adapters, not S_OK, so
    // it cannot be used as a filter.
    for (const Candidate& candidate : candidates) {
        ComPtr<ID3D12Device> device;
        hr = ::D3D12CreateDevice(candidate.adapter.Get(), D3D_FEATURE_LEVEL_11_0,
                                 __uuidof(ID3D12Device), reinterpret_cast<void**>(
                                                            device.GetAddressOf()));
        if (SUCCEEDED(hr)) {
            name = wide_to_utf8(candidate.name.c_str());
            vram = candidate.vram;
            return device;
        }
    }

    return gpu_error(candidates.empty()
                         ? "no Direct3D 12 capable hardware adapter found"
                         : "no Direct3D 12 device could be created on the "
                           + std::to_string(candidates.size()) + " hardware adapter(s) present",
                     "d3d12");
}

Result<ComPtr<ID3D12RootSignature>> create_root_signature(ID3D12Device* device) {
    D3D12_DESCRIPTOR_RANGE srv_range{};
    srv_range.RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_SRV;
    srv_range.NumDescriptors = kSrvCount;
    srv_range.BaseShaderRegister = 0;   // t0..t11
    srv_range.RegisterSpace = 0;
    srv_range.OffsetInDescriptorsFromTableStart = 0;

    D3D12_ROOT_PARAMETER params[3]{};
    params[0].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
    params[0].DescriptorTable.NumDescriptorRanges = 1;
    params[0].DescriptorTable.pDescriptorRanges = &srv_range;
    params[0].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;

    // The parameter block is a structured buffer, not a constant buffer: cbuffer
    // arrays of scalars stride a whole 16-byte register, which would break the
    // shared 336-byte layout that Metal and the host also use.
    params[1].ParameterType = D3D12_ROOT_PARAMETER_TYPE_SRV;   // t12: SbpPbrParams
    params[1].Descriptor.ShaderRegister = 12;
    params[1].Descriptor.RegisterSpace = 0;
    params[1].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;

    params[2].ParameterType = D3D12_ROOT_PARAMETER_TYPE_UAV;   // u0: colour target
    params[2].Descriptor.ShaderRegister = 0;
    params[2].Descriptor.RegisterSpace = 0;
    params[2].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;

    // Static samplers keep the sampler heap out of the picture: the kernel only
    // needs the two modes below.
    D3D12_STATIC_SAMPLER_DESC samplers[2]{};
    samplers[0].Filter = D3D12_FILTER_MIN_MAG_LINEAR_MIP_POINT;   // material: bilinear, wrap
    samplers[0].AddressU = D3D12_TEXTURE_ADDRESS_MODE_WRAP;
    samplers[0].AddressV = D3D12_TEXTURE_ADDRESS_MODE_WRAP;
    samplers[0].AddressW = D3D12_TEXTURE_ADDRESS_MODE_WRAP;
    samplers[0].MipLODBias = 0.0f;
    samplers[0].MaxAnisotropy = 1;
    samplers[0].ComparisonFunc = D3D12_COMPARISON_FUNC_ALWAYS;
    samplers[0].BorderColor = D3D12_STATIC_BORDER_COLOR_OPAQUE_BLACK;
    samplers[0].MinLOD = 0.0f;
    samplers[0].MaxLOD = FLT_MAX;
    samplers[0].ShaderRegister = 0;   // s0
    samplers[0].RegisterSpace = 0;
    samplers[0].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;

    // The equirect map repeats along longitude and clamps at the poles, and its
    // lookup is trilinear across the prefiltered chain.
    samplers[1].Filter = D3D12_FILTER_MIN_MAG_MIP_LINEAR;
    samplers[1].AddressU = D3D12_TEXTURE_ADDRESS_MODE_WRAP;
    samplers[1].AddressV = D3D12_TEXTURE_ADDRESS_MODE_CLAMP;
    samplers[1].AddressW = D3D12_TEXTURE_ADDRESS_MODE_WRAP;
    samplers[1].MipLODBias = 0.0f;
    samplers[1].MaxAnisotropy = 1;
    samplers[1].ComparisonFunc = D3D12_COMPARISON_FUNC_ALWAYS;
    samplers[1].BorderColor = D3D12_STATIC_BORDER_COLOR_OPAQUE_BLACK;
    samplers[1].MinLOD = 0.0f;
    samplers[1].MaxLOD = FLT_MAX;
    samplers[1].ShaderRegister = 1;   // s1
    samplers[1].RegisterSpace = 0;
    samplers[1].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;

    D3D12_ROOT_SIGNATURE_DESC desc{};
    desc.NumParameters = 3;
    desc.pParameters = params;
    desc.NumStaticSamplers = 2;
    desc.pStaticSamplers = samplers;
    desc.Flags = D3D12_ROOT_SIGNATURE_FLAG_NONE;

    ComPtr<ID3DBlob> blob;
    ComPtr<ID3DBlob> errors;
    const HRESULT hr = ::D3D12SerializeRootSignature(&desc, D3D_ROOT_SIGNATURE_VERSION_1,
                                                      blob.GetAddressOf(), errors.GetAddressOf());
    if (FAILED(hr)) {
        std::string message = "root signature serialisation failed: " + hr_text(hr);
        if (errors != nullptr) {
            message += " - ";
            message.append(static_cast<const char*>(errors->GetBufferPointer()),
                           errors->GetBufferSize());
        }
        return gpu_error(message, "d3d12");
    }

    ComPtr<ID3D12RootSignature> signature;
    if (FAILED(device->CreateRootSignature(0, blob->GetBufferPointer(), blob->GetBufferSize(),
                                           IID_PPV_ARGS(&signature)))) {
        return gpu_error("CreateRootSignature failed", "d3d12");
    }
    return signature;
}

Result<ComPtr<ID3D12PipelineState>> create_pipeline_state(ID3D12Device* device,
                                                          ID3D12RootSignature* root_signature,
                                                          std::uint32_t& cbuffer_size) {
    const char* source = sbp::dx12::kPbrPreviewHLSL;
    UINT flags = D3DCOMPILE_ENABLE_STRICTNESS | D3DCOMPILE_OPTIMIZATION_LEVEL3;
#if defined(_DEBUG)
    flags |= D3DCOMPILE_DEBUG | D3DCOMPILE_SKIP_OPTIMIZATION;
#endif

    ComPtr<ID3DBlob> code;
    ComPtr<ID3DBlob> errors;
    const HRESULT hr = ::D3DCompile(source, std::strlen(source), "pbr_preview.hlsl", nullptr,
                                    nullptr, "pbr_preview", "cs_5_0", flags, 0,
                                    code.GetAddressOf(), errors.GetAddressOf());
    if (FAILED(hr)) {
        std::string message = "HLSL compilation failed: " + hr_text(hr);
        if (errors != nullptr) {
            message += "\n";
            message.append(static_cast<const char*>(errors->GetBufferPointer()),
                           errors->GetBufferSize());
        }
        return gpu_error(message, "d3d12");
    }

    // The parameter block travels as a structured buffer, whose element layout is
    // plain C (no constant-buffer register packing), so the shared header's
    // 336 bytes apply unchanged. Reflection only confirms the shader declares it
    // where the root signature expects it; the CPU parity test is what proves the
    // bytes really line up.
    ComPtr<ID3D12ShaderReflection> reflection;
    if (FAILED(::D3DReflect(code->GetBufferPointer(), code->GetBufferSize(),
                            IID_PPV_ARGS(&reflection)))) {
        return gpu_error("shader reflection failed", "d3d12");
    }
    static_assert(sizeof(SbpPbrParams) == 336, "the shared parameter block must stay 336 bytes");
    // Only the register is checked: fxc reports a structured buffer of a struct
    // element with an unstable D3D_SRV_DIMENSION value, so the dimension is not a
    // trustworthy gate, and the CPU parity test proves the bytes actually line up.
    D3D12_SHADER_INPUT_BIND_DESC bind_desc{};
    const HRESULT bind_hr = reflection->GetResourceBindingDescByName("g_params", &bind_desc);
    if (FAILED(bind_hr) || bind_desc.BindPoint != kParamSrv) {
        return gpu_error("shader does not bind the parameter block at t" +
                             std::to_string(kParamSrv) + " (reflection: " + hr_text(bind_hr) +
                             ", register " + std::to_string(bind_desc.BindPoint) + ")",
                         "d3d12");
    }
    cbuffer_size = sizeof(SbpPbrParams);

    D3D12_COMPUTE_PIPELINE_STATE_DESC desc{};
    desc.pRootSignature = root_signature;
    desc.CS.pShaderBytecode = code->GetBufferPointer();
    desc.CS.BytecodeLength = code->GetBufferSize();
    desc.NodeMask = 0;
    desc.Flags = D3D12_PIPELINE_STATE_FLAG_NONE;

    ComPtr<ID3D12PipelineState> pipeline;
    const HRESULT pso_hr = device->CreateComputePipelineState(&desc, IID_PPV_ARGS(&pipeline));
    if (FAILED(pso_hr)) {
        return gpu_error("CreateComputePipelineState failed: " + hr_text(pso_hr), "d3d12");
    }
    return pipeline;
}

Result<std::shared_ptr<GpuContext>> obtain_context() {
    ContextSlot& slot = context_slot();
    std::lock_guard<std::mutex> lock(slot.mutex);
    if (slot.tried) {
        if (slot.context != nullptr) return slot.context;
        return gpu_error(slot.error, "d3d12");
    }
    slot.tried = true;

    auto context = std::make_shared<GpuContext>();

    // Opt-in validation: SBP_D3D12_DEBUG=1 enables the debug layer before the
    // device exists, which is the only window in which that is possible. It stays
    // off by default because the layer costs real time in a preview loop.
    if (const char* debug = std::getenv("SBP_D3D12_DEBUG");
        debug != nullptr && debug[0] != '\0' && std::strcmp(debug, "0") != 0) {
        ComPtr<ID3D12Debug> debug_controller;
        if (SUCCEEDED(::D3D12GetDebugInterface(IID_PPV_ARGS(&debug_controller)))) {
            debug_controller->EnableDebugLayer();
        }
    }
    ComPtr<IDXGIFactory4> factory;
    auto device = create_device(factory, context->device_name, context->vram_bytes);
    if (!device.ok()) {
        slot.error = device.error().message;
        return device.error();
    }
    context->device = device.value();

    D3D12_COMMAND_QUEUE_DESC queue_desc{};
    queue_desc.Type = D3D12_COMMAND_LIST_TYPE_DIRECT;
    queue_desc.Priority = D3D12_COMMAND_QUEUE_PRIORITY_NORMAL;
    queue_desc.Flags = D3D12_COMMAND_QUEUE_FLAG_NONE;
    queue_desc.NodeMask = 0;
    if (FAILED(context->device->CreateCommandQueue(&queue_desc, IID_PPV_ARGS(&context->queue)))) {
        slot.error = "CreateCommandQueue failed";
        return gpu_error(slot.error, "d3d12");
    }

    auto signature = create_root_signature(context->device.Get());
    if (!signature.ok()) {
        slot.error = signature.error().message;
        return signature.error();
    }
    context->root_signature = signature.value();

    auto pipeline = create_pipeline_state(context->device.Get(), context->root_signature.Get(),
                                          context->cbuffer_size);
    if (!pipeline.ok()) {
        slot.error = pipeline.error().message;
        return pipeline.error();
    }
    context->pipeline_state = pipeline.value();

    slot.context = context;
    SBP_DEBUG("d3d12: device = " + context->device_name + ", vram = " +
              std::to_string(context->vram_bytes >> 20) + " MiB");
    return context;
}

}  // namespace

// ---------------------------------------------------------------------- backend

class D3d12Backend final : public IRenderBackend {
public:
    explicit D3d12Backend(std::shared_ptr<GpuContext> context) : context_(std::move(context)) {}

    ~D3d12Backend() override {
        wait_for_gpu();
        if (fence_event_ != nullptr) ::CloseHandle(fence_event_);
        if (param_mapped_ != nullptr && param_buffer_ != nullptr) {
            param_buffer_->Unmap(0, nullptr);
        }
        if (readback_mapped_ != nullptr && readback_buffer_ != nullptr) {
            readback_buffer_->Unmap(0, nullptr);
        }
    }

    D3d12Backend(const D3d12Backend&) = delete;
    D3d12Backend& operator=(const D3d12Backend&) = delete;

    [[nodiscard]] const char* name() const noexcept override { return "d3d12"; }
    [[nodiscard]] bool is_gpu() const noexcept override { return true; }

    [[nodiscard]] Result<std::string> device_info() const override {
        return context_->device_name;
    }

    [[nodiscard]] Result<bool> prepare(const MaterialSet& material,
                                      const RenderSettings& settings) override {
        if (auto ready = init_instance(); !ready.ok()) return ready.error();

        material_ = material;
        textures_.clear();
        std::string error;
        if (!resolve_material_textures(material_, textures_, error)) {
            return make_error(ErrorCode::IoError, error, material_.name);
        }

        // Environments are per-render settings, not per material: reload only
        // when the path changes, and keep the previous map on decode failure.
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

        release_textures();
        if (auto uploaded = upload_material(); !uploaded.ok()) return uploaded.error();
        if (auto uploaded = upload_environment(); !uploaded.ok()) return uploaded.error();
        return true;
    }

    [[nodiscard]] Result<PreviewResult> render(const RenderSettings& settings) override {
        if (settings.width == 0 || settings.height == 0) {
            return make_error(ErrorCode::InvalidArgument, "zero-sized render target", "render");
        }
        if (auto ready = init_instance(); !ready.ok()) return ready.error();

        const std::uint32_t width = std::min(settings.width, kMaxDimension);
        const std::uint32_t height = std::min(settings.height, kMaxDimension);
        const std::uint32_t spp = std::clamp<std::uint32_t>(settings.spp, 1, 64);
        const int grid = std::max(1, static_cast<int>(
                                         std::lround(std::sqrt(static_cast<double>(spp)))));

        ScopedTimer timer;

        if (auto target = ensure_target(width, height); !target.ok()) return target.error();

        fill_params(settings, width, height, grid);

        std::memcpy(param_mapped_, &params_, sizeof params_);

        if (auto begun = begin_commands(); !begun.ok()) return begun.error();

        ID3D12DescriptorHeap* heaps[1] = {srv_heap_.Get()};
        cmd_list_->SetDescriptorHeaps(1, heaps);
        cmd_list_->SetComputeRootSignature(context_->root_signature.Get());
        cmd_list_->SetPipelineState(context_->pipeline_state.Get());
        cmd_list_->SetComputeRootDescriptorTable(
            0, srv_heap_->GetGPUDescriptorHandleForHeapStart());
        cmd_list_->SetComputeRootShaderResourceView(1, param_buffer_->GetGPUVirtualAddress());
        cmd_list_->SetComputeRootUnorderedAccessView(
            2, target_resource_->GetGPUVirtualAddress());

        // The target is created in UNORDERED_ACCESS and left there at the end of
        // every frame, so the dispatch needs no entry barrier.
        cmd_list_->Dispatch((width + kThreadsX - 1) / kThreadsX,
                            (height + kThreadsY - 1) / kThreadsY, 1);

        const D3D12_RESOURCE_BARRIER to_copy =
            transition(target_resource_.Get(), D3D12_RESOURCE_STATE_UNORDERED_ACCESS,
                       D3D12_RESOURCE_STATE_COPY_SOURCE);
        cmd_list_->ResourceBarrier(1, &to_copy);

        cmd_list_->CopyBufferRegion(readback_buffer_.Get(), 0, target_resource_.Get(), 0,
                                    static_cast<UINT64>(width) * height * 4u * sizeof(float));

        const D3D12_RESOURCE_BARRIER to_uav =
            transition(target_resource_.Get(), D3D12_RESOURCE_STATE_COPY_SOURCE,
                       D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
        cmd_list_->ResourceBarrier(1, &to_uav);

        const HRESULT close = cmd_list_->Close();
        if (FAILED(close)) {
            return render_error("command list close failed: " + hr_text(close), "d3d12");
        }

        ScopedTimer gpu_timer;
        if (auto submitted = submit_and_wait(); !submitted.ok()) return submitted.error();

        // Byte conversion happens here rather than in the shader so the rounding
        // (clamp * 255 + 0.5) is identical to the CPU resolve step.
        ImageBuffer image;
        image.width = width;
        image.height = height;
        image.format = ImageBuffer::Format::Rgba8;
        image.pixels.assign(static_cast<std::size_t>(width) * height * 4u, 0u);

        // The target is a tightly packed row-major float4 buffer, so pixel n of the
        // readback starts at exactly n * 4 floats.
        const auto* pixels = static_cast<const float*>(readback_mapped_);
        for (std::uint32_t y = 0; y < height; ++y) {
            const float* row = pixels + static_cast<std::size_t>(y) * width * 4u;
            unsigned char* out = image.pixels.data() + static_cast<std::size_t>(y) * width * 4u;
            for (std::uint32_t x = 0; x < width; ++x) {
                const float* texel = row + static_cast<std::size_t>(x) * 4u;
                for (std::uint32_t c = 0; c < 4u; ++c) {
                    const float value = std::clamp(texel[c], 0.0f, 1.0f);
                    out[x * 4u + c] = static_cast<unsigned char>(value * 255.0f + 0.5f);
                }
            }
        }

        PreviewResult result;
        result.image = std::move(image);
        result.stats.backend = name();
        result.stats.device_name = context_->device_name;
        result.stats.cpu_ms = timer.elapsed_ms();
        result.stats.gpu_ms = gpu_timer.elapsed_ms();
        result.stats.vram_bytes = context_->vram_bytes;
        result.stats.samples_rendered = static_cast<std::uint32_t>(grid * grid);
        result.stats.fell_back = false;
        result.stats.warnings = textures_.warnings;
        return result;
    }

    void release_material() override {
        wait_for_gpu();
        release_textures();
        env_.clear();
        env_loaded_path_.clear();
        textures_.clear();
    }

private:
    /// Per-instance D3D12 objects: a command allocator/list pair, a fence, the
    /// SRV heap and the two persistently mapped upload resources.
    Result<bool> init_instance() {
        if (cmd_list_ != nullptr) return true;

        HRESULT list_hr = context_->device->CreateCommandAllocator(
            D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&allocator_));
        if (FAILED(list_hr)) {
            return gpu_error("CreateCommandAllocator failed: " + hr_text(list_hr), "d3d12");
        }
        list_hr = context_->device->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT,
                                                     allocator_.Get(), nullptr,
                                                     IID_PPV_ARGS(&cmd_list_));
        if (FAILED(list_hr)) {
            return gpu_error("CreateCommandList failed: " + hr_text(list_hr), "d3d12");
        }
        // A freshly created list is open; close it so begin_commands() can reset.
        cmd_list_->Close();

        if (FAILED(context_->device->CreateFence(0, D3D12_FENCE_FLAG_NONE,
                                                 IID_PPV_ARGS(&fence_)))) {
            return gpu_error("CreateFence failed", "d3d12");
        }
        fence_event_ = ::CreateEventA(nullptr, FALSE, FALSE, nullptr);
        if (fence_event_ == nullptr) return gpu_error("CreateEvent failed", "d3d12");

        D3D12_DESCRIPTOR_HEAP_DESC heap_desc{};
        heap_desc.Type = D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV;
        heap_desc.NumDescriptors = kSrvCount;
        heap_desc.Flags = D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE;
        heap_desc.NodeMask = 0;
        if (FAILED(context_->device->CreateDescriptorHeap(&heap_desc, IID_PPV_ARGS(&srv_heap_)))) {
            return gpu_error("CreateDescriptorHeap failed", "d3d12");
        }
        srv_stride_ = context_->device->GetDescriptorHandleIncrementSize(
            D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);

        D3D12_RESOURCE_DESC param_desc{};
        param_desc.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
        param_desc.Alignment = 0;
        param_desc.Width = kParamBufferBytes;
        param_desc.Height = 1;
        param_desc.DepthOrArraySize = 1;
        param_desc.MipLevels = 1;
        param_desc.Format = DXGI_FORMAT_UNKNOWN;
        param_desc.SampleDesc = {1, 0};
        param_desc.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
        param_desc.Flags = D3D12_RESOURCE_FLAG_NONE;

        const D3D12_HEAP_PROPERTIES upload = heap_properties(D3D12_HEAP_TYPE_UPLOAD);
        if (FAILED(context_->device->CreateCommittedResource(
                &upload, D3D12_HEAP_FLAG_NONE, &param_desc, D3D12_RESOURCE_STATE_GENERIC_READ,
                nullptr, IID_PPV_ARGS(&param_buffer_)))) {
            return gpu_error("parameter buffer creation failed", "d3d12");
        }
        if (FAILED(param_buffer_->Map(0, nullptr, &param_mapped_))) {
            return gpu_error("parameter buffer map failed", "d3d12");
        }

        // Unused SRV slots point at a 1x1 white texture: the kernel never samples
        // them, but a bound descriptor table must not contain null descriptors.
        const std::vector<float> white{1.0f, 1.0f, 1.0f, 1.0f};
        const LevelView view{1, 1, white.data()};
        auto dummy = upload_texture(std::vector<LevelView>{view});
        if (!dummy.ok()) return dummy.error();
        dummy_white_ = dummy.value();
        return true;
    }

    Result<bool> begin_commands() {
        if (auto waited = wait_for_gpu(); !waited.ok()) return waited.error();
        if (FAILED(allocator_->Reset())) {
            return render_error("command allocator reset failed", "d3d12");
        }
        if (FAILED(cmd_list_->Reset(allocator_.Get(), nullptr))) {
            return render_error("command list reset failed", "d3d12");
        }
        return true;
    }

    Result<bool> submit_and_wait() {
        ID3D12CommandList* lists[1] = {cmd_list_.Get()};
        {
            // A queue accepts submissions from any thread, but serialising them
            // here keeps fence bookkeeping simple and costs nothing in practice.
            std::lock_guard<std::mutex> lock(context_->submit_mutex);
            context_->queue->ExecuteCommandLists(1, lists);
        }
        return wait_for_gpu();
    }

    Result<bool> wait_for_gpu() {
        if (fence_ == nullptr || context_ == nullptr || context_->queue == nullptr) return true;
        const std::uint64_t value = ++fence_value_;
        if (FAILED(context_->queue->Signal(fence_.Get(), value))) {
            return render_error("queue signal failed", "d3d12");
        }
        if (fence_->GetCompletedValue() < value) {
            if (FAILED(fence_->SetEventOnCompletion(value, fence_event_))) {
                return render_error("fence wait setup failed", "d3d12");
            }
            ::WaitForSingleObject(fence_event_, INFINITE);
        }
        return true;
    }

    /// Uploads a (possibly mipped) RGBA32F texture and leaves it readable by the
    /// shader. Row pitch of the source is assumed tightly packed (width * 16).
    Result<ComPtr<ID3D12Resource>> upload_texture(const std::vector<LevelView>& levels) {
        if (levels.empty() || levels[0].data == nullptr) {
            return render_error("empty texture upload", "d3d12");
        }

        D3D12_RESOURCE_DESC desc{};
        desc.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
        desc.Alignment = 0;
        desc.Width = levels[0].width;
        desc.Height = levels[0].height;
        desc.DepthOrArraySize = 1;
        desc.MipLevels = static_cast<UINT16>(levels.size());
        desc.Format = DXGI_FORMAT_R32G32B32A32_FLOAT;
        desc.SampleDesc = {1, 0};
        desc.Layout = D3D12_TEXTURE_LAYOUT_UNKNOWN;
        desc.Flags = D3D12_RESOURCE_FLAG_NONE;

        const UINT subresources = static_cast<UINT>(levels.size());
        std::vector<D3D12_PLACED_SUBRESOURCE_FOOTPRINT> footprints(subresources);
        std::vector<UINT> rows(subresources);
        std::vector<UINT64> row_bytes(subresources);
        UINT64 total = 0;
        context_->device->GetCopyableFootprints(&desc, 0, subresources, 0, footprints.data(),
                                                rows.data(), row_bytes.data(), &total);

        // pTotalBytes comes back smaller than the last row-pitch-aligned slice on
        // some drivers (a 1x1 RGBA32F texture reports 16 bytes although the copy
        // needs the full 256-byte row pitch), so the staging buffer is sized from the
        // footprints themselves.
        UINT64 staging_bytes = 0;
        for (UINT level = 0; level < subresources; ++level) {
            const UINT64 need =
                footprints[level].Offset +
                static_cast<UINT64>(footprints[level].Footprint.RowPitch) *
                    footprints[level].Footprint.Height;
            staging_bytes = std::max(staging_bytes, need);
        }
        staging_bytes = std::max(staging_bytes, total);

        const D3D12_HEAP_PROPERTIES default_heap = heap_properties(D3D12_HEAP_TYPE_DEFAULT);
        ComPtr<ID3D12Resource> texture;
        HRESULT hr = context_->device->CreateCommittedResource(
            &default_heap, D3D12_HEAP_FLAG_NONE, &desc, D3D12_RESOURCE_STATE_COPY_DEST, nullptr,
            IID_PPV_ARGS(&texture));
        if (FAILED(hr)) return render_error("texture creation failed: " + hr_text(hr), "d3d12");

        D3D12_RESOURCE_DESC staging_desc = desc;
        staging_desc.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
        staging_desc.Alignment = 0;
        staging_desc.Width = staging_bytes;
        staging_desc.Height = 1;
        staging_desc.DepthOrArraySize = 1;
        staging_desc.MipLevels = 1;
        staging_desc.Format = DXGI_FORMAT_UNKNOWN;
        staging_desc.SampleDesc = {1, 0};
        staging_desc.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
        staging_desc.Flags = D3D12_RESOURCE_FLAG_NONE;

        const D3D12_HEAP_PROPERTIES upload_heap = heap_properties(D3D12_HEAP_TYPE_UPLOAD);
        ComPtr<ID3D12Resource> staging;
        hr = context_->device->CreateCommittedResource(&upload_heap, D3D12_HEAP_FLAG_NONE,
                                                        &staging_desc,
                                                        D3D12_RESOURCE_STATE_GENERIC_READ, nullptr,
                                                        IID_PPV_ARGS(&staging));
        if (FAILED(hr)) return render_error("upload buffer creation failed: " + hr_text(hr), "d3d12");

        void* mapped = nullptr;
        if (FAILED(staging->Map(0, nullptr, &mapped))) {
            return render_error("upload buffer map failed", "d3d12");
        }
        for (UINT level = 0; level < subresources; ++level) {
            const std::uint32_t width = levels[level].width;
            const std::size_t source_row = static_cast<std::size_t>(width) * 4u * sizeof(float);
            const std::size_t row_count =
                std::min<std::size_t>(rows[level], static_cast<std::size_t>(levels[level].height));
            auto* base = static_cast<unsigned char*>(mapped) + footprints[level].Offset;
            for (std::size_t row = 0; row < row_count; ++row) {
                const float* source = levels[level].data + row * width * 4u;
                std::memcpy(base + row * footprints[level].Footprint.RowPitch, source, source_row);
            }
        }
        staging->Unmap(0, nullptr);


        if (auto begun = begin_commands(); !begun.ok()) return begun.error();
        for (UINT level = 0; level < subresources; ++level) {
            D3D12_TEXTURE_COPY_LOCATION dst{};
            dst.pResource = texture.Get();
            dst.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
            dst.SubresourceIndex = level;

            D3D12_TEXTURE_COPY_LOCATION src{};
            src.pResource = staging.Get();
            src.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
            src.PlacedFootprint = footprints[level];
            cmd_list_->CopyTextureRegion(&dst, 0, 0, 0, &src, nullptr);
        }

        const D3D12_RESOURCE_BARRIER barrier =
            transition(texture.Get(), D3D12_RESOURCE_STATE_COPY_DEST,
                       D3D12_RESOURCE_STATE_GENERIC_READ);
        cmd_list_->ResourceBarrier(1, &barrier);

        const HRESULT close = cmd_list_->Close();
        if (FAILED(close)) {
            return render_error("upload close failed: " + hr_text(close), "d3d12");
        }
        if (auto submitted = submit_and_wait(); !submitted.ok()) return submitted.error();
        return texture;
    }

    Result<bool> upload_material() {
        for (std::uint32_t index = 0; index < kSlotCount; ++index) {
            slot_textures_[index].Reset();
        }

        const TextureSlot* slots[kSlotCount] = {
            &textures_.base,   &textures_.normal, &textures_.height,  &textures_.roughness,
            &textures_.metallic, &textures_.ao,   &textures_.emissive, &textures_.specular};

        for (std::uint32_t index = 0; index < kSlotCount; ++index) {
            const TextureSlot& slot = *slots[index];
            ComPtr<ID3D12Resource> resource;
            if (slot.valid()) {
                LevelView view{static_cast<std::uint32_t>(slot.tex->width),
                               static_cast<std::uint32_t>(slot.tex->height), slot.tex->data.data()};
                auto uploaded = upload_texture(std::vector<LevelView>{view});
                if (!uploaded.ok()) {
                    slot_views_[index] = nullptr;
                    return uploaded.error();
                }
                resource = uploaded.value();
            } else {
                resource = dummy_white_;
            }
            slot_textures_[index] = resource;
            slot_views_[index] = slot.valid() ? slot.tex : nullptr;
        }

        if (auto bound = bind_srv_table(); !bound.ok()) return bound.error();
        return true;
    }

    Result<bool> upload_environment() {
        env_texture_.Reset();
        irradiance_texture_.Reset();

        if (env_.valid && !env_.levels.empty()) {
            std::vector<LevelView> views;
            views.reserve(env_.levels.size());
            for (const EnvLevel& level : env_.levels) {
                views.push_back(LevelView{static_cast<std::uint32_t>(level.width),
                                          static_cast<std::uint32_t>(level.height),
                                          level.rgba.data()});
            }
            auto texture = upload_texture(views);
            if (!texture.ok()) return texture.error();
            env_texture_ = texture.value();
        }
        if (env_.valid && !env_.irradiance.empty()) {
            const LevelView view{static_cast<std::uint32_t>(env_.irradiance.width),
                                 static_cast<std::uint32_t>(env_.irradiance.height),
                                 env_.irradiance.rgba.data()};
            auto texture = upload_texture(std::vector<LevelView>{view});
            if (!texture.ok()) return texture.error();
            irradiance_texture_ = texture.value();
        }
        return bind_srv_table();
    }

    /// (Re)writes all twelve SRV descriptors: eight material slots, the two
    /// unused slots (dummy white), the environment chain and its irradiance map.
    Result<bool> bind_srv_table() {
        if (srv_heap_ == nullptr) return render_error("SRV heap missing", "d3d12");

        const D3D12_CPU_DESCRIPTOR_HANDLE start = srv_heap_->GetCPUDescriptorHandleForHeapStart();
        auto write = [&](std::uint32_t index, ID3D12Resource* resource, std::uint32_t mips) {
            D3D12_CPU_DESCRIPTOR_HANDLE handle = start;
            handle.ptr += static_cast<SIZE_T>(index) * srv_stride_;
            D3D12_SHADER_RESOURCE_VIEW_DESC desc{};
            desc.Format = DXGI_FORMAT_R32G32B32A32_FLOAT;
            desc.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
            desc.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
            desc.Texture2D.MostDetailedMip = 0;
            desc.Texture2D.MipLevels = mips;
            desc.Texture2D.PlaneSlice = 0;
            desc.Texture2D.ResourceMinLODClamp = 0.0f;
            context_->device->CreateShaderResourceView(resource, &desc, handle);
        };

        for (std::uint32_t index = 0; index < kSlotCount; ++index) {
            ID3D12Resource* resource = slot_textures_[index] != nullptr
                                            ? slot_textures_[index].Get()
                                            : dummy_white_.Get();
            write(index, resource, 1);
        }
        write(kDummyLowSrv, dummy_white_.Get(), 1);

        const std::uint32_t env_mips = env_texture_ != nullptr
                                           ? static_cast<std::uint32_t>(env_.levels.size())
                                           : 1u;
        write(kEnvSrv, env_texture_ != nullptr ? env_texture_.Get() : dummy_white_.Get(),
              env_mips);
        write(kIrradianceSrv,
              irradiance_texture_ != nullptr ? irradiance_texture_.Get() : dummy_white_.Get(), 1);
        write(kDummyHighSrv, dummy_white_.Get(), 1);
        return true;
    }

    /// Creates (or reuses) the flat float4 target and its readback buffer.
    Result<bool> ensure_target(std::uint32_t width, std::uint32_t height) {
        if (target_resource_ != nullptr && target_width_ == width && target_height_ == height) {
            return true;
        }
        if (auto waited = wait_for_gpu(); !waited.ok()) return waited.error();

        if (readback_mapped_ != nullptr && readback_buffer_ != nullptr) {
            readback_buffer_->Unmap(0, nullptr);
            readback_mapped_ = nullptr;
        }
        target_resource_.Reset();
        readback_buffer_.Reset();

        // The target is a structured buffer of float4, not a texture: a root UAV
        // descriptor only accepts raw or structured buffers (the debug layer
        // rejects a typed UAV outright), and a flat buffer turns the readback into
        // one block copy with no row-pitch arithmetic.
        const UINT64 target_bytes = static_cast<UINT64>(width) * height * 4u * sizeof(float);

        D3D12_RESOURCE_DESC desc{};
        desc.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
        desc.Alignment = 0;
        desc.Width = target_bytes;
        desc.Height = 1;
        desc.DepthOrArraySize = 1;
        desc.MipLevels = 1;
        desc.Format = DXGI_FORMAT_UNKNOWN;
        desc.SampleDesc = {1, 0};
        desc.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
        desc.Flags = D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS;

        const D3D12_HEAP_PROPERTIES default_heap = heap_properties(D3D12_HEAP_TYPE_DEFAULT);
        HRESULT hr = context_->device->CreateCommittedResource(
            &default_heap, D3D12_HEAP_FLAG_NONE, &desc,
            D3D12_RESOURCE_STATE_UNORDERED_ACCESS, nullptr, IID_PPV_ARGS(&target_resource_));
        if (FAILED(hr)) return render_error("render target creation failed: " + hr_text(hr), "d3d12");

        // The colour target is bound as a root UAV (u0), so no UAV descriptor
        // heap is needed: the root parameter carries the GPU address directly.

        D3D12_RESOURCE_DESC readback_desc{};
        readback_desc.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
        readback_desc.Alignment = 0;
        readback_desc.Width = target_bytes;
        readback_desc.Height = 1;
        readback_desc.DepthOrArraySize = 1;
        readback_desc.MipLevels = 1;
        readback_desc.Format = DXGI_FORMAT_UNKNOWN;
        readback_desc.SampleDesc = {1, 0};
        readback_desc.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
        readback_desc.Flags = D3D12_RESOURCE_FLAG_NONE;

        const D3D12_HEAP_PROPERTIES readback_heap = heap_properties(D3D12_HEAP_TYPE_READBACK);
        hr = context_->device->CreateCommittedResource(
            &readback_heap, D3D12_HEAP_FLAG_NONE, &readback_desc,
            D3D12_RESOURCE_STATE_COPY_DEST, nullptr, IID_PPV_ARGS(&readback_buffer_));
        if (FAILED(hr)) return render_error("readback buffer creation failed: " + hr_text(hr), "d3d12");
        if (FAILED(readback_buffer_->Map(0, nullptr, &readback_mapped_))) {
            return render_error("readback buffer map failed", "d3d12");
        }

        target_width_ = width;
        target_height_ = height;
        return true;
    }

    void release_textures() {
        for (auto& texture : slot_textures_) texture.Reset();
        for (auto& view : slot_views_) view = nullptr;
        env_texture_.Reset();
        irradiance_texture_.Reset();
    }

    /// Mirrors the CPU render preamble exactly; any divergence here shows up as a
    /// PSNR regression in the pipeline test.
    void fill_params(const RenderSettings& settings, std::uint32_t width, std::uint32_t height,
                     int grid) {
        std::memset(&params_, 0, sizeof params_);

        constexpr float kPi = 3.14159265358979f;
        const auto radians = [](float deg) { return deg * (kPi / 180.0f); };

        const float yaw = radians(settings.camera.yaw_deg);
        const float pitch = radians(settings.camera.pitch_deg);
        const float dist = 4.8f * std::max(settings.camera.distance_scale, 0.2f);
        const float eye[3] = {std::sin(yaw) * std::cos(pitch) * dist, std::sin(pitch) * dist,
                              std::cos(yaw) * std::cos(pitch) * dist};
        params_.eye[0] = eye[0];
        params_.eye[1] = eye[1];
        params_.eye[2] = eye[2];

        // forward = normalize(-eye) etc. The CPU uses the same three-vector basis,
        // so the camera cannot drift between backends.
        const float length = std::sqrt(eye[0] * eye[0] + eye[1] * eye[1] + eye[2] * eye[2]);
        const float inv_length = length > 1e-8f ? 1.0f / length : 1.0f;
        const float forward[3] = {-eye[0] * inv_length, -eye[1] * inv_length, -eye[2] * inv_length};
        // right = normalize(cross(forward, world_up)) with world_up = (0,1,0),
        // i.e. (-f.z, 0, f.x): the same basis the CPU reference builds.
        float right[3] = {-forward[2], 0.0f, forward[0]};
        const float right_len = std::sqrt(right[0] * right[0] + right[1] * right[1] + right[2] * right[2]);
        const float inv_right = right_len > 1e-8f ? 1.0f / right_len : 1.0f;
        right[0] *= inv_right;
        right[1] *= inv_right;
        right[2] *= inv_right;
        // up = cross(right, forward)
        const float up[3] = {right[1] * forward[2] - right[2] * forward[1],
                             right[2] * forward[0] - right[0] * forward[2],
                             right[0] * forward[1] - right[1] * forward[0]};

        for (std::uint32_t axis = 0; axis < 3; ++axis) {
            params_.forward[axis] = forward[axis];
            params_.right[axis] = right[axis];
            params_.up[axis] = up[axis];
            params_.bg_color[axis] = settings.bg_color[axis];
            params_.key_color[axis] = settings.lighting.key_color[axis];
            params_.fill_color[axis] = settings.lighting.fill_color[axis];
        }

        const float key_elevation = radians(settings.lighting.key_elevation_deg);
        const float key_azimuth = radians(settings.lighting.key_azimuth_deg);
        float key_dir[3] = {std::cos(key_elevation) * std::cos(key_azimuth), std::sin(key_elevation),
                            std::cos(key_elevation) * std::sin(key_azimuth)};
        const float key_len = std::sqrt(key_dir[0] * key_dir[0] + key_dir[1] * key_dir[1] +
                                        key_dir[2] * key_dir[2]);
        const float inv_key = key_len > 1e-8f ? 1.0f / key_len : 1.0f;
        for (std::uint32_t axis = 0; axis < 3; ++axis) key_dir[axis] *= inv_key;

        float fill_dir[3] = {-key_dir[0] * 0.75f, 0.25f, -key_dir[2] * 0.75f};
        const float fill_len = std::sqrt(fill_dir[0] * fill_dir[0] + fill_dir[1] * fill_dir[1] +
                                         fill_dir[2] * fill_dir[2]);
        const float inv_fill = fill_len > 1e-8f ? 1.0f / fill_len : 1.0f;
        for (std::uint32_t axis = 0; axis < 3; ++axis) fill_dir[axis] *= inv_fill;

        float rim_dir[3] = {key_dir[2], 0.45f, -key_dir[0]};
        const float rim_len = std::sqrt(rim_dir[0] * rim_dir[0] + rim_dir[1] * rim_dir[1] +
                                        rim_dir[2] * rim_dir[2]);
        const float inv_rim = rim_len > 1e-8f ? 1.0f / rim_len : 1.0f;
        for (std::uint32_t axis = 0; axis < 3; ++axis) rim_dir[axis] *= inv_rim;

        for (std::uint32_t axis = 0; axis < 3; ++axis) {
            params_.key_dir[axis] = key_dir[axis];
            params_.fill_dir[axis] = fill_dir[axis];
            params_.rim_dir[axis] = rim_dir[axis];
        }

        params_.tan_half_fov = std::tan(radians(settings.camera.fov_y_deg) * 0.5f);
        params_.aspect = static_cast<float>(width) / static_cast<float>(height);
        params_.tiling = std::max(settings.tiling, 0.05f);
        params_.normal_strength = settings.normal_strength;
        params_.height_strength = settings.height_strength;
        params_.exposure = settings.exposure;
        params_.env_rotation = radians(settings.lighting.env_rotation_deg);
        params_.key_intensity = settings.lighting.key_intensity;
        params_.fill_intensity = settings.lighting.fill_intensity;
        params_.env_intensity = settings.lighting.env_intensity;
        params_.floor_y = kFloorY;
        params_.height_texel_w = slot_views_[2] != nullptr
                                     ? 1.0f / static_cast<float>(slot_views_[2]->width)
                                     : 0.0f;
        params_.height_texel_h = slot_views_[2] != nullptr
                                     ? 1.0f / static_cast<float>(slot_views_[2]->height)
                                     : 0.0f;

        params_.width = static_cast<int>(width);
        params_.height = static_cast<int>(height);
        params_.grid = grid;
        params_.tonemap = static_cast<int>(settings.tonemap);
        params_.background = static_cast<int>(settings.background);
        params_.floor_on = settings.lighting.ground_plane ? 1 : 0;
        params_.spec_gloss = textures_.spec_glossiness ? 1 : 0;
        params_.share_arm = (textures_.roughness.valid() && textures_.metallic.valid() &&
                             textures_.roughness.tex == textures_.metallic.tex)
                                ? 1
                                : 0;

        const TextureSlot* slots[kSlotCount] = {
            &textures_.base,     &textures_.normal, &textures_.height,  &textures_.roughness,
            &textures_.metallic, &textures_.ao,     &textures_.emissive, &textures_.specular};
        for (std::uint32_t index = 0; index < kSlotCount; ++index) {
            const TextureSlot& slot = *slots[index];
            params_.slot_chan[index] = slot.valid() ? slot.channel : static_cast<int>(kUnusedSlot);
            params_.slot_flags[index] = slot.flip_green ? 1 : 0;
        }

        params_.env_mode = (env_.valid && !env_loaded_path_.empty()) ? 1 : 0;
        params_.env_levels = static_cast<int>(env_.levels.size());
        params_.env_lod_scale = env_.max_lod();
        params_.ambient = settings.lighting.ambient;
        params_.key_size = radians(std::max(settings.lighting.key_size_deg, 0.0f));
        params_.rim_intensity = settings.lighting.rim_intensity;
        params_.debug_rough = -1.0f;
    }

    std::shared_ptr<GpuContext> context_;

    ComPtr<ID3D12CommandAllocator> allocator_;
    ComPtr<ID3D12GraphicsCommandList> cmd_list_;
    ComPtr<ID3D12Fence> fence_;
    HANDLE fence_event_ = nullptr;
    std::uint64_t fence_value_ = 0;

    ComPtr<ID3D12DescriptorHeap> srv_heap_;
    std::uint32_t srv_stride_ = 0;

    ComPtr<ID3D12Resource> param_buffer_;
    void* param_mapped_ = nullptr;
    SbpPbrParams params_{};

    ComPtr<ID3D12Resource> dummy_white_;
    ComPtr<ID3D12Resource> slot_textures_[kSlotCount];
    const Texture2D* slot_views_[kSlotCount] = {};
    ComPtr<ID3D12Resource> env_texture_;
    ComPtr<ID3D12Resource> irradiance_texture_;

    ComPtr<ID3D12Resource> target_resource_;
    ComPtr<ID3D12Resource> readback_buffer_;
    void* readback_mapped_ = nullptr;
    std::uint32_t target_width_ = 0;
    std::uint32_t target_height_ = 0;

    MaterialSet material_;
    MaterialTextures textures_;
    Environment env_;
    std::string env_loaded_path_;
};

bool d3d12_backend_available() {
    auto context = obtain_context();
    if (!context.ok()) {
        // Warn rather than debug: the only reason this probe runs is that
        // somebody wants the GPU, and a silent false hides driver problems.
        SBP_WARN("d3d12 unavailable: " + context.error().message);
        return false;
    }
    return true;
}

Result<std::unique_ptr<IRenderBackend>> make_d3d12_backend() {
    auto context = obtain_context();
    if (!context.ok()) return context.error();
    auto backend = std::make_unique<D3d12Backend>(context.value());
    return std::unique_ptr<IRenderBackend>(std::move(backend));
}

}  // namespace sbp
