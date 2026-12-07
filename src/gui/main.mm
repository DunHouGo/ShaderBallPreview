// SPDX-License-Identifier: MIT
//
// sbp-gui: interactive lighting editor for ShaderBallPreview.
//
// Design notes
//   - Dear ImGui + Metal (native window via MTKView + imgui_impl_osx): one extra
//     binary, no runtime dependency, no Qt/web server (see ADR 0003 §4).
//   - Rendering never blocks the UI: a worker thread owns a render backend, keeps
//     the prepared material alive, and only re-prepares when the material or the
//     environment map changes. Slider drags therefore cost one kernel dispatch.
//   - Two quality tiers: while dragging, a 640px/4spp draft; 300 ms after the last
//     edit, a full-quality render with the current width/height/spp.
//   - The preview texture is RGBA8 with straight (non-premultiplied) sRGB values,
//     exactly what write_image() would put in a PNG, so what you see is the file.

#import <Cocoa/Cocoa.h>
#import <Metal/Metal.h>
#import <MetalKit/MetalKit.h>

#include <mach-o/dyld.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <vector>

#include "imgui.h"
#include "imgui_impl_metal.h"
#include "imgui_impl_osx.h"

#include "sbp/api.hpp"
#include "sbp/render/settings_io.hpp"

namespace fs = std::filesystem;

// ---------------------------------------------------------------- small helpers

namespace {

using Clock = std::chrono::steady_clock;

bool g_cjk = false;   // true when a CJK-capable font was loaded

// --capture <png>: renders the UI offscreen and exits. Used to verify layout and
// text rendering in environments where taking a screen shot is not permitted.
std::string g_capture_path;
int g_capture_frames = 0;
bool g_trace = false;
int g_drag_test_frames = 0;
std::string g_initial_library;
std::string g_initial_backend;
std::string g_initial_settings;

const char* L(const char* chinese, const char* english) { return g_cjk ? chinese : english; }

float srgb_to_linear(float c) {
    return c <= 0.04045f ? c / 12.92f : std::pow((c + 0.055f) / 1.055f, 2.4f);
}

float linear_to_srgb(float c) {
    return c <= 0.0031308f ? c * 12.92f : 1.055f * std::pow(c, 1.0f / 2.4f) - 0.055f;
}

std::string to_std(NSString* text) {
    if (text == nil) return {};
    const char* utf8 = [text UTF8String];
    return utf8 != nullptr ? std::string(utf8) : std::string();
}

NSString* to_ns(const std::string& text) {
    return [NSString stringWithUTF8String:text.c_str()];
}

bool same_settings(const sbp::RenderSettings& a, const sbp::RenderSettings& b) {
    if (a.width != b.width || a.height != b.height || a.spp != b.spp ||
        a.tonemap != b.tonemap || a.background != b.background ||
        a.wireframe_overlay != b.wireframe_overlay) {
        return false;
    }
    if (a.exposure != b.exposure || a.tiling != b.tiling ||
        a.normal_strength != b.normal_strength || a.height_strength != b.height_strength) {
        return false;
    }
    for (int i = 0; i < 3; ++i) {
        if (a.bg_color[i] != b.bg_color[i]) return false;
    }
    const sbp::CameraSettings& ca = a.camera;
    const sbp::CameraSettings& cb = b.camera;
    if (ca.yaw_deg != cb.yaw_deg || ca.pitch_deg != cb.pitch_deg ||
        ca.distance_scale != cb.distance_scale || ca.fov_y_deg != cb.fov_y_deg) {
        return false;
    }
    const sbp::LightingSettings& la = a.lighting;
    const sbp::LightingSettings& lb = b.lighting;
    if (la.envmap_path != lb.envmap_path || la.env_intensity != lb.env_intensity ||
        la.env_rotation_deg != lb.env_rotation_deg || la.key_intensity != lb.key_intensity ||
        la.key_azimuth_deg != lb.key_azimuth_deg ||
        la.key_elevation_deg != lb.key_elevation_deg || la.key_size_deg != lb.key_size_deg ||
        la.fill_intensity != lb.fill_intensity || la.rim_intensity != lb.rim_intensity ||
        la.ambient != lb.ambient || la.ground_plane != lb.ground_plane) {
        return false;
    }
    for (int i = 0; i < 3; ++i) {
        if (la.key_color[i] != lb.key_color[i]) return false;
        if (la.fill_color[i] != lb.fill_color[i]) return false;
    }
    return true;
}

/// Cache key for prepare(): the decoded texture set plus the environment map.
std::string material_key(const sbp::MaterialSet& material, const std::string& envmap) {
    std::string key = material.id + "|" + material.name + "|" + material.source_dir + "|";
    for (const auto& map : material.maps) {
        key += map.path;
        key += ",";
        key += std::to_string(static_cast<int>(map.role));
        key += ",";
        key += std::to_string(map.channel_mask);
        key += ";";
    }
    key += "|env=" + envmap;
    return key;
}

std::string presets_dir() {
    const char* home = std::getenv("HOME");
    const fs::path base = home != nullptr ? fs::path(home) : fs::temp_directory_path();
    return (base / "Library" / "Application Support" / "ShaderBallPreview" / "presets").string();
}

// ---------------------------------------------------------------- render worker

struct RenderJob {
    std::uint64_t id = 0;
    Clock::time_point submitted = Clock::now();
    sbp::MaterialSet material;
    sbp::RenderSettings settings;
    std::string prepare_key;
    std::string backend_name = "metal";
    std::string export_path;
    bool draft = false;
};

struct RenderFrame {
    std::uint64_t id = 0;
    bool ok = false;
    bool draft = false;
    std::string error;
    std::string export_message;
    sbp::ImageBuffer image;
    sbp::RenderStats stats;
    double wall_ms = 0.0;      // render only
    double queue_ms = 0.0;     // submit -> picked up by the worker
    double latency_ms = 0.0;   // submit -> frame ready
};

class RenderWorker {
public:
    ~RenderWorker() { stop(); }

    void start() {
        if (running_) return;
        running_ = true;
        thread_ = std::thread([this] { run(); });
    }

    void stop() {
        if (!running_) return;
        {
            std::lock_guard<std::mutex> lock(mutex_);
            quit_ = true;
        }
        wake_.notify_all();
        if (thread_.joinable()) thread_.join();
        running_ = false;
    }

    void submit(RenderJob job) {
        {
            std::lock_guard<std::mutex> lock(mutex_);
            pending_ = std::move(job);
        }
        wake_.notify_one();
    }

    [[nodiscard]] bool busy() {
        std::lock_guard<std::mutex> lock(mutex_);
        return busy_;
    }

    bool poll(RenderFrame& out) {
        std::lock_guard<std::mutex> lock(mutex_);
        if (!done_.has_value()) return false;
        out = std::move(*done_);
        done_.reset();
        return true;
    }

private:
    void run();

    std::mutex mutex_;
    std::condition_variable wake_;
    std::optional<RenderJob> pending_;
    std::optional<RenderFrame> done_;
    bool busy_ = false;
    bool quit_ = false;
    bool running_ = false;
    std::thread thread_;

    // Worker-owned state: never touched from the UI thread.
    std::unique_ptr<sbp::IRenderBackend> backend_;
    std::string backend_name_;
    std::string prepared_key_;
    std::string fallback_reason_;
};

void RenderWorker::run() {
    for (;;) {
        RenderJob job;
        {
            std::unique_lock<std::mutex> lock(mutex_);
            wake_.wait(lock, [this] { return quit_ || pending_.has_value(); });
            if (quit_) return;
            job = std::move(*pending_);
            pending_.reset();
            busy_ = true;
        }

        RenderFrame frame;
        frame.id = job.id;
        frame.draft = job.draft;
        const Clock::time_point started = Clock::now();
        frame.queue_ms =
            std::chrono::duration<double, std::milli>(started - job.submitted).count();

        if (backend_name_ != job.backend_name || !backend_) {
            sbp::BackendSelection selection;
            selection.preference = {job.backend_name, "cpu"};
            selection.allow_cpu_fallback = true;
            fallback_reason_.clear();
            auto created = sbp::create_backend(selection, &fallback_reason_);
            if (!created.ok()) {
                frame.error = created.error().message;
                backend_.reset();
                backend_name_ = job.backend_name;
                prepared_key_.clear();
            } else {
                backend_ = std::move(created.value());
                backend_name_ = job.backend_name;
                prepared_key_.clear();
            }
        }

        if (backend_ && prepared_key_ != job.prepare_key) {
            auto prepared = backend_->prepare(job.material, job.settings);
            if (!prepared.ok()) {
                frame.error = prepared.error().message;
            } else {
                prepared_key_ = job.prepare_key;
            }
        }

        if (backend_ && frame.error.empty()) {
            auto rendered = backend_->render(job.settings);
            if (!rendered.ok()) {
                frame.error = rendered.error().message;
            } else {
                frame.ok = true;
                frame.stats = rendered.value().stats;
                if (!backend_->is_gpu() && !fallback_reason_.empty()) {
                    frame.stats.fell_back = true;
                    frame.stats.fallback_reason = fallback_reason_;
                }
                if (!job.export_path.empty()) {
                    auto written = sbp::write_image(rendered.value().image, job.export_path);
                    frame.export_message =
                        written.ok() ? "saved: " + job.export_path
                                     : "export failed: " + written.error().message;
                }
                frame.image = std::move(rendered.value().image);
            }
        }

        const Clock::time_point finished = Clock::now();
        frame.wall_ms = std::chrono::duration<double, std::milli>(finished - started).count();
        frame.latency_ms =
            std::chrono::duration<double, std::milli>(finished - job.submitted).count();
        {
            std::lock_guard<std::mutex> lock(mutex_);
            done_ = std::move(frame);
            busy_ = false;
        }
    }
}

// ---------------------------------------------------------------- app state

struct AppState {
    sbp::RenderSettings settings;
    sbp::RenderSettings last_seen;   // for change detection

    std::vector<sbp::MaterialSet> sets;
    int set_index = 0;
    sbp::MaterialSet material;
    bool has_material = false;

    std::string library_path = "examples/plank_flooring_04";
    char path_buffer[1024] = {};
    std::string scan_status;
    std::vector<std::string> map_summary;
    std::vector<std::string> warnings;
    bool show_bindings = false;

    int backend_index = 0;   // 0 = metal, 1 = cpu
    const char* backends[2] = {"metal", "cpu"};

    RenderWorker worker;
    bool worker_started = false;

    void* device = nullptr;          // __bridge id<MTLDevice>
    void* texture = nullptr;         // __bridge id<MTLTexture>
    int texture_width = 0;
    int texture_height = 0;
    std::uint64_t shown_frame_id = 0;
    bool have_image = false;
    bool shown_draft = false;

    sbp::RenderStats stats;
    std::string render_error;
    std::string export_message;
    double last_wall_ms = 0.0;

    std::uint64_t next_job_id = 1;
    bool dirty = true;
    bool force_render = false;
    bool last_was_draft = false;
    Clock::time_point last_change = Clock::now();
    Clock::time_point last_submit = Clock::now();
    std::uint64_t latest_id = 0;

    std::string presets_directory;
    std::vector<std::string> preset_names;
    int preset_index = -1;
    char preset_buffer[64] = "studio";
    std::string preset_status;

    bool show_help = false;
};

AppState& app() {
    static AppState state;
    return state;
}

// ---------------------------------------------------------------- UI helpers

void apply_style() {
    ImGuiStyle& style = ImGui::GetStyle();
    ImGui::StyleColorsDark();
    style.WindowPadding = ImVec2(10, 8);
    style.FramePadding = ImVec2(7, 4);
    style.ItemSpacing = ImVec2(8, 6);
    style.ScrollbarSize = 12.0f;
    style.WindowRounding = 6.0f;
    style.ChildRounding = 6.0f;
    style.FrameRounding = 4.0f;
    style.GrabRounding = 4.0f;
    style.Colors[ImGuiCol_WindowBg] = ImVec4(0.07f, 0.075f, 0.09f, 1.00f);
    style.Colors[ImGuiCol_ChildBg] = ImVec4(0.10f, 0.105f, 0.125f, 1.00f);
    style.Colors[ImGuiCol_FrameBg] = ImVec4(0.16f, 0.17f, 0.20f, 1.00f);
    style.Colors[ImGuiCol_Header] = ImVec4(0.22f, 0.26f, 0.34f, 1.00f);
    style.Colors[ImGuiCol_SliderGrab] = ImVec4(0.55f, 0.65f, 0.88f, 1.00f);
    style.Colors[ImGuiCol_SliderGrabActive] = ImVec4(0.68f, 0.78f, 0.98f, 1.00f);
    style.Colors[ImGuiCol_Button] = ImVec4(0.22f, 0.26f, 0.34f, 1.00f);
    style.Colors[ImGuiCol_ButtonHovered] = ImVec4(0.30f, 0.36f, 0.46f, 1.00f);
    style.Colors[ImGuiCol_ButtonActive] = ImVec4(0.36f, 0.44f, 0.58f, 1.00f);
}

void load_fonts() {
    ImGuiIO& io = ImGui::GetIO();
    static ImVector<ImWchar> ranges;
    {
        ImFontGlyphRangesBuilder builder;
        builder.AddRanges(io.Fonts->GetGlyphRangesDefault());
        static const ImWchar cjk[] = {0x2000, 0x206F,   // general punctuation (…, ‘’)
                                     0x3000, 0x303F,   // CJK punctuation
                                     0x4E00, 0x9FFF,   // CJK unified ideographs
                                     0xFF00, 0xFFEF,   // fullwidth forms
                                     0};
        builder.AddRanges(cjk);
        builder.BuildRanges(&ranges);
    }
    // CJK glyphs come from the system font at runtime: no font file is shipped,
    // so the binary stays small and Chinese asset names render correctly.
    struct Candidate {
        const char* path;
        int index;
    };
    const Candidate candidates[] = {
        {"/System/Library/Fonts/PingFang.ttc", 0},
        {"/System/Library/Fonts/PingFang.ttc", 1},
        {"/System/Library/Fonts/Hiragino Sans GB.ttc", 0},
        {"/System/Library/Fonts/STHeiti Light.ttc", 0},
        {"/System/Library/Fonts/Supplemental/Songti.ttc", 0},
        {"/Library/Fonts/Arial Unicode.ttf", 0},
    };
    for (const auto& candidate : candidates) {
        if (!fs::exists(candidate.path)) continue;
        ImFontConfig config;
        config.FontNo = candidate.index;
        config.OversampleH = 2;
        config.OversampleV = 2;
        ImFont* font =
            io.Fonts->AddFontFromFileTTF(candidate.path, 16.0f, &config, ranges.Data);
        if (font != nullptr) {
            g_cjk = true;
            return;
        }
    }
    io.Fonts->AddFontDefault();
    g_cjk = false;
}

void refresh_presets(AppState& state) {
    state.preset_names.clear();
    std::error_code ec;
    if (!fs::is_directory(state.presets_directory, ec)) {
        fs::create_directories(state.presets_directory, ec);
    }
    if (fs::is_directory(state.presets_directory, ec)) {
        for (const auto& entry : fs::directory_iterator(state.presets_directory, ec)) {
            if (!entry.is_regular_file(ec)) continue;
            if (entry.path().extension() != ".json") continue;
            state.preset_names.push_back(entry.path().stem().string());
        }
    }
    std::sort(state.preset_names.begin(), state.preset_names.end());
    if (state.preset_names.empty()) state.preset_index = -1;
}

void select_set(AppState& state, int index) {
    if (state.sets.empty()) return;
    index = std::clamp(index, 0, static_cast<int>(state.sets.size()) - 1);
    state.set_index = index;
    state.material = state.sets[static_cast<std::size_t>(index)];
    state.has_material = true;
    state.map_summary.clear();
    for (const auto& map : state.material.maps) {
        std::string line = std::string(sbp::to_string(map.role)) + "  " +
                           fs::path(map.relative_path).filename().string();
        if (map.channel_mask != 0xF) {
            line += "  [";
            if (map.channel_mask & 1u) line += "R";
            if (map.channel_mask & 2u) line += "G";
            if (map.channel_mask & 4u) line += "B";
            if (map.channel_mask & 8u) line += "A";
            line += "]";
        }
        state.map_summary.push_back(std::move(line));
    }
    state.warnings = state.material.warnings;
    state.dirty = true;
    state.force_render = true;
    state.last_change = Clock::now() - std::chrono::seconds(1);
}

void scan_library(AppState& state) {
    state.sets.clear();
    state.has_material = false;
    state.scan_status.clear();
    const std::string path = state.path_buffer;
    if (path.empty()) {
        state.scan_status = L("请先填写目录", "Folder is empty");
        return;
    }
    std::error_code ec;
    if (!fs::exists(path, ec)) {
        state.scan_status = L("目录不存在: ", "Folder not found: ") + path;
        return;
    }
    auto report = sbp::detect_folder(path);
    if (!report.ok()) {
        state.scan_status =
            std::string(L("识别失败: ", "Detection failed: ")) + report.error().message;
        return;
    }
    if (report.value().sets.empty()) {
        state.scan_status = L("没有识别到材质套图", "No material sets detected");
        return;
    }
    state.sets = std::move(report.value().sets);
    const std::string folder_name = fs::path(path).filename().string();
    int chosen = 0;
    for (std::size_t i = 0; i < state.sets.size(); ++i) {
        if (state.sets[i].name == folder_name || state.sets[i].source_dir == path) {
            chosen = static_cast<int>(i);
            break;
        }
    }
    select_set(state, chosen);
    char buffer[160];
    std::snprintf(buffer, sizeof(buffer), "%zu %s, %.2f ms", state.sets.size(),
                  L("套", "set(s)"), report.value().stats.elapsed_ms);
    state.scan_status = buffer;
}

void submit_render(AppState& state, bool draft, std::string export_path = {}) {
    if (!state.has_material) return;
    RenderJob job;
    job.id = state.next_job_id++;
    job.material = state.material;
    job.settings = state.settings;
    job.draft = draft;
    if (draft) {
        const float longest =
            static_cast<float>(std::max(state.settings.width, state.settings.height));
        const float scale = longest > 640.0f ? 640.0f / longest : 1.0f;
        job.settings.width = static_cast<std::uint32_t>(
            std::max(16.0f, static_cast<float>(state.settings.width) * scale));
        job.settings.height = static_cast<std::uint32_t>(
            std::max(16.0f, static_cast<float>(state.settings.height) * scale));
        job.settings.spp = std::min<std::uint32_t>(state.settings.spp, 4);
    }
    job.prepare_key = material_key(state.material, state.settings.lighting.envmap_path);
    job.backend_name = state.backends[state.backend_index];
    job.export_path = std::move(export_path);
    job.submitted = Clock::now();
    state.latest_id = job.id;
    state.last_submit = job.submitted;
    state.force_render = false;
    state.worker.submit(std::move(job));
}

void upload_frame(AppState& state, const sbp::ImageBuffer& image) {
    id<MTLDevice> device = (__bridge id<MTLDevice>)state.device;
    if (device == nil || image.width == 0 || image.height == 0) return;

    const int width = static_cast<int>(image.width);
    const int height = static_cast<int>(image.height);
    if (state.texture == nullptr || state.texture_width != width ||
        state.texture_height != height) {
        MTLTextureDescriptor* descriptor = [MTLTextureDescriptor
            texture2DDescriptorWithPixelFormat:MTLPixelFormatRGBA8Unorm
                                         width:static_cast<NSUInteger>(width)
                                        height:static_cast<NSUInteger>(height)
                                     mipmapped:NO];
        descriptor.usage = MTLTextureUsageShaderRead;
        descriptor.storageMode = MTLStorageModeShared;
        id<MTLTexture> created = [device newTextureWithDescriptor:descriptor];
        if (state.texture != nullptr) CFRelease(state.texture);
        state.texture = (void*)CFBridgingRetain(created);
        state.texture_width = width;
        state.texture_height = height;
    }
    id<MTLTexture> texture = (__bridge id<MTLTexture>)state.texture;
    if (texture == nil) return;
    [texture replaceRegion:MTLRegionMake2D(0, 0, static_cast<NSUInteger>(width),
                                          static_cast<NSUInteger>(height))
               mipmapLevel:0
                 withBytes:image.pixels.data()
               bytesPerRow:static_cast<NSUInteger>(width) * 4u];
}

std::string pick_folder() {
    NSOpenPanel* panel = [NSOpenPanel openPanel];
    panel.canChooseFiles = NO;
    panel.canChooseDirectories = YES;
    panel.allowsMultipleSelection = NO;
    panel.message = to_ns(L("选择包含 PBR 贴图的目录", "Choose a folder with PBR textures"));
    if ([panel runModal] != NSModalResponseOK) return {};
    NSURL* url = panel.URL;
    return url != nil ? to_std(url.path) : std::string();
}

std::string pick_save_path(const std::string& suggested_name) {
    NSSavePanel* panel = [NSSavePanel savePanel];
    panel.nameFieldStringValue = to_ns(suggested_name);
    panel.canCreateDirectories = YES;
    if ([panel runModal] != NSModalResponseOK) return {};
    NSURL* url = panel.URL;
    return url != nil ? to_std(url.path) : std::string();
}

// ---------------------------------------------------------------- UI sections

void draw_material_section(AppState& state) {
    if (!ImGui::CollapsingHeader(L("材质套图", "Material set"),
                                 ImGuiTreeNodeFlags_DefaultOpen)) {
        return;
    }
    ImGui::PushItemWidth(-70);
    ImGui::InputText(L("##folder", ""), state.path_buffer, sizeof(state.path_buffer));
    ImGui::PopItemWidth();
    ImGui::SameLine();
    if (ImGui::Button(L("扫描", "Scan"))) scan_library(state);
    if (ImGui::Button(L("浏览…", "Browse…"))) {
        const std::string picked = pick_folder();
        if (!picked.empty()) {
            std::snprintf(state.path_buffer, sizeof(state.path_buffer), "%s", picked.c_str());
            scan_library(state);
        }
    }
    if (!state.sets.empty()) {
        ImGui::SameLine();
        ImGui::SetNextItemWidth(-1);
        std::string current = state.sets[static_cast<std::size_t>(state.set_index)].name;
        if (ImGui::BeginCombo(L("##set", ""), current.c_str())) {
            for (int i = 0; i < static_cast<int>(state.sets.size()); ++i) {
                const bool selected = i == state.set_index;
                const std::string label = state.sets[static_cast<std::size_t>(i)].name +
                                          "  (" +
                                          std::to_string(state.sets[static_cast<std::size_t>(i)]
                                                             .maps.size()) +
                                          ")";
                if (ImGui::Selectable(label.c_str(), selected)) select_set(state, i);
                if (selected) ImGui::SetItemDefaultFocus();
            }
            ImGui::EndCombo();
        }
        ImGui::Text("%zu %s · %s %.2f", state.material.maps.size(),
                    L("条绑定", "bindings"), state.material.profile_id.c_str(),
                    static_cast<double>(state.material.confidence));
        if (ImGui::Checkbox(L("显示绑定明细", "Show bindings"), &state.show_bindings)) {}
        if (state.show_bindings) {
            ImGui::BeginChild("bindings", ImVec2(0, 90), true);
            for (const auto& line : state.map_summary) ImGui::TextUnformatted(line.c_str());
            ImGui::EndChild();
        }
    }
    if (!state.scan_status.empty()) {
        ImGui::TextDisabled("%s", state.scan_status.c_str());
    }
}

void draw_lighting_section(AppState& state) {
    sbp::LightingSettings& light = state.settings.lighting;
    if (!ImGui::CollapsingHeader(L("灯光", "Lighting"), ImGuiTreeNodeFlags_DefaultOpen)) return;

    ImGui::SliderFloat(L("主光方位", "Key azimuth"), &light.key_azimuth_deg, -180.0f, 180.0f,
                       "%.1f°");
    ImGui::SliderFloat(L("主光仰角", "Key elevation"), &light.key_elevation_deg, -90.0f, 90.0f,
                       "%.1f°");
    ImGui::SliderFloat(L("主光强度", "Key intensity"), &light.key_intensity, 0.0f, 6.0f, "%.2f");
    ImGui::SliderFloat(L("主光尺寸", "Key size"), &light.key_size_deg, 0.2f, 20.0f, "%.2f°");

    // Colours are edited in display sRGB (what a hex picker shows) and stored linear.
    float key_srgb[3] = {linear_to_srgb(light.key_color[0]), linear_to_srgb(light.key_color[1]),
                         linear_to_srgb(light.key_color[2])};
    if (ImGui::ColorEdit3(L("主光颜色", "Key color"), key_srgb,
                          ImGuiColorEditFlags_DisplayHex)) {
        for (int i = 0; i < 3; ++i) light.key_color[i] = srgb_to_linear(key_srgb[i]);
    }

    ImGui::SliderFloat(L("补光强度", "Fill intensity"), &light.fill_intensity, 0.0f, 4.0f, "%.2f");
    float fill_srgb[3] = {linear_to_srgb(light.fill_color[0]), linear_to_srgb(light.fill_color[1]),
                          linear_to_srgb(light.fill_color[2])};
    if (ImGui::ColorEdit3(L("补光颜色", "Fill color"), fill_srgb,
                          ImGuiColorEditFlags_DisplayHex)) {
        for (int i = 0; i < 3; ++i) light.fill_color[i] = srgb_to_linear(fill_srgb[i]);
    }

    ImGui::SliderFloat(L("轮廓光", "Rim"), &light.rim_intensity, 0.0f, 4.0f, "%.2f");
    ImGui::SliderFloat(L("平坦环境", "Ambient"), &light.ambient, 0.0f, 2.0f, "%.3f");
    ImGui::Checkbox(L("影棚地面", "Studio floor"), &light.ground_plane);
}

void draw_environment_section(AppState& state) {
    sbp::LightingSettings& light = state.settings.lighting;
    if (!ImGui::CollapsingHeader(L("环境", "Environment"))) return;
    ImGui::TextDisabled("%s", light.envmap_path.empty()
                                  ? L("解析式影棚（无贴图）", "Analytic studio rig (no map)")
                                  : light.envmap_path.c_str());
    if (ImGui::Button(L("选择 HDR/EXR…", "Choose HDR/EXR…"))) {
        NSOpenPanel* panel = [NSOpenPanel openPanel];
        panel.canChooseFiles = YES;
        panel.canChooseDirectories = NO;
        panel.allowsMultipleSelection = NO;
        if ([panel runModal] == NSModalResponseOK && panel.URL != nil) {
            light.envmap_path = to_std(panel.URL.path);
        }
    }
    ImGui::SameLine();
    if (ImGui::Button(L("清除", "Clear"))) light.envmap_path.clear();
    ImGui::SliderFloat(L("环境强度", "Env intensity"), &light.env_intensity, 0.0f, 4.0f, "%.2f");
    ImGui::SliderFloat(L("环境旋转", "Env rotation"), &light.env_rotation_deg, -180.0f, 180.0f,
                       "%.1f°");
}

void draw_background_section(AppState& state) {
    if (!ImGui::CollapsingHeader(L("背景与相机", "Background & camera"))) return;
    int mode = static_cast<int>(state.settings.background);
    const char* modes[] = {L("透明", "Transparent"), L("渐变", "Gradient"), L("纯色", "Solid")};
    // BgMode: Transparent = 0, Gradient = 1, Solid = 2
    if (ImGui::Combo(L("背景模式", "Background"), &mode, modes, IM_ARRAYSIZE(modes))) {
        state.settings.background = static_cast<sbp::BgMode>(mode);
    }
    if (state.settings.background == sbp::BgMode::Solid) {
        ImGui::ColorEdit3(L("背景色", "Backdrop"), state.settings.bg_color,
                          ImGuiColorEditFlags_DisplayHex);
    }
    ImGui::SliderFloat(L("曝光", "Exposure"), &state.settings.exposure, -3.0f, 3.0f, "%.2f");

    int tonemap = static_cast<int>(state.settings.tonemap);
    const char* tonemaps[] = {"ACES", "AgX", "Reinhard", "Linear"};
    if (ImGui::Combo(L("色调映射", "Tonemap"), &tonemap, tonemaps, IM_ARRAYSIZE(tonemaps))) {
        state.settings.tonemap = static_cast<sbp::Tonemap>(tonemap);
    }

    ImGui::SliderFloat(L("相机方位", "Camera yaw"), &state.settings.camera.yaw_deg, -180.0f,
                       180.0f, "%.1f°");
    ImGui::SliderFloat(L("相机俯仰", "Camera pitch"), &state.settings.camera.pitch_deg, -60.0f,
                       60.0f, "%.1f°");
    ImGui::SliderFloat(L("相机距离", "Distance"), &state.settings.camera.distance_scale, 0.5f,
                       2.0f, "%.2f");
    ImGui::SliderFloat(L("视野", "Field of view"), &state.settings.camera.fov_y_deg, 10.0f, 80.0f,
                       "%.1f°");
}

void draw_material_response_section(AppState& state) {
    if (!ImGui::CollapsingHeader(L("材质响应", "Material response"))) return;
    ImGui::SliderFloat(L("平铺", "Tiling"), &state.settings.tiling, 0.25f, 8.0f, "%.2f");
    ImGui::SliderFloat(L("法线强度", "Normal strength"), &state.settings.normal_strength, 0.0f,
                       3.0f, "%.2f");
    ImGui::SliderFloat(L("置换强度", "Height strength"), &state.settings.height_strength, 0.0f,
                       2.0f, "%.2f");
}

void draw_output_section(AppState& state) {
    if (!ImGui::CollapsingHeader(L("输出与后端", "Output & backend"),
                                 ImGuiTreeNodeFlags_DefaultOpen)) {
        return;
    }
    int width = static_cast<int>(state.settings.width);
    int height = static_cast<int>(state.settings.height);
    ImGui::SetNextItemWidth(120);
    if (ImGui::InputInt(L("宽", "Width"), &width, 64, 256)) {
        state.settings.width = static_cast<std::uint32_t>(std::clamp(width, 64, 2048));
    }
    ImGui::SameLine();
    ImGui::SetNextItemWidth(120);
    if (ImGui::InputInt(L("高", "Height"), &height, 64, 256)) {
        state.settings.height = static_cast<std::uint32_t>(std::clamp(height, 64, 2048));
    }
    int spp = static_cast<int>(state.settings.spp);
    if (ImGui::SliderInt(L("采样", "SPP"), &spp, 1, 64)) {
        state.settings.spp = static_cast<std::uint32_t>(std::clamp(spp, 1, 64));
    }
    ImGui::TextDisabled("%s", L("采样按网格量化：1/4/9/16…64",
                                "Grid quantised: 1/4/9/16…64"));

    if (ImGui::Combo(L("后端", "Backend"), &state.backend_index, state.backends, 2)) {
        state.dirty = true;
        state.force_render = true;
        state.last_change = Clock::now() - std::chrono::seconds(1);
    }

    const std::string base = state.has_material ? state.material.name : std::string("preview");
    if (ImGui::Button(L("导出 PNG", "Export PNG"))) {
        std::string path = pick_save_path(base + ".png");
        if (!path.empty() && fs::path(path).extension().empty()) path += ".png";
        if (!path.empty()) {
            state.export_message = L("正在导出…", "Exporting…");
            submit_render(state, false, path);
        }
    }
    ImGui::SameLine();
    if (ImGui::Button(L("导出 EXR", "Export EXR"))) {
        std::string path = pick_save_path(base + ".exr");
        if (!path.empty() && fs::path(path).extension().empty()) path += ".exr";
        if (!path.empty()) {
            state.export_message = L("正在导出…", "Exporting…");
            submit_render(state, false, path);
        }
    }
    if (!state.export_message.empty()) ImGui::TextDisabled("%s", state.export_message.c_str());
}

void draw_preset_section(AppState& state) {
    if (!ImGui::CollapsingHeader(L("预设", "Presets"))) return;
    const char* current = state.preset_index >= 0 &&
                                  state.preset_index < static_cast<int>(state.preset_names.size())
                              ? state.preset_names[static_cast<std::size_t>(state.preset_index)]
                                    .c_str()
                              : L("（未选择）", "(none)");
    ImGui::SetNextItemWidth(-1);
    if (ImGui::BeginCombo(L("##preset", ""), current)) {
        for (int i = 0; i < static_cast<int>(state.preset_names.size()); ++i) {
            if (ImGui::Selectable(state.preset_names[static_cast<std::size_t>(i)].c_str(),
                                  i == state.preset_index)) {
                state.preset_index = i;
                std::snprintf(state.preset_buffer, sizeof(state.preset_buffer), "%s",
                              state.preset_names[static_cast<std::size_t>(i)].c_str());
            }
        }
        ImGui::EndCombo();
    }
    ImGui::SetNextItemWidth(-1);
    ImGui::InputText(L("##presetname", ""), state.preset_buffer, sizeof(state.preset_buffer));

    if (ImGui::Button(L("保存", "Save"))) {
        const std::string name = state.preset_buffer;
        if (name.empty()) {
            state.preset_status = L("预设名不能为空", "Preset name is empty");
        } else {
            const fs::path path = fs::path(state.presets_directory) / (name + ".json");
            auto saved = sbp::save_settings_file(state.settings, path.string());
            state.preset_status =
                saved.ok() ? std::string(L("已保存: ", "Saved: ")) + path.string()
                           : saved.error().message;
            refresh_presets(state);
            for (std::size_t i = 0; i < state.preset_names.size(); ++i) {
                if (state.preset_names[i] == name) state.preset_index = static_cast<int>(i);
            }
        }
    }
    ImGui::SameLine();
    if (ImGui::Button(L("应用", "Apply")) && state.preset_index >= 0) {
        const fs::path path = fs::path(state.presets_directory) /
                              (state.preset_names[static_cast<std::size_t>(state.preset_index)] +
                               ".json");
        auto loaded = sbp::load_settings_file(path.string());
        if (loaded.ok()) {
            state.settings = loaded.value();
            state.dirty = true;
            state.force_render = true;
            state.last_change = Clock::now() - std::chrono::seconds(1);
            state.preset_status = std::string(L("已应用: ", "Applied: ")) + path.string();
        } else {
            state.preset_status = loaded.error().message;
        }
    }
    ImGui::SameLine();
    if (ImGui::Button(L("删除", "Delete")) && state.preset_index >= 0) {
        const fs::path path = fs::path(state.presets_directory) /
                              (state.preset_names[static_cast<std::size_t>(state.preset_index)] +
                               ".json");
        std::error_code ec;
        fs::remove(path, ec);
        state.preset_status = ec ? ec.message() : std::string(L("已删除", "Deleted"));
        state.preset_index = -1;
        refresh_presets(state);
    }
    ImGui::SameLine();
    if (ImGui::Button(L("恢复默认", "Reset"))) {
        state.settings = sbp::RenderSettings{};
        state.dirty = true;
        state.force_render = true;
        state.last_change = Clock::now() - std::chrono::seconds(1);
    }
    if (!state.preset_status.empty()) ImGui::TextDisabled("%s", state.preset_status.c_str());
}

void draw_controls(AppState& state) {
    ImGui::BeginChild("controls", ImVec2(400.0f, 0.0f), true);
    draw_material_section(state);
    draw_lighting_section(state);
    draw_environment_section(state);
    draw_background_section(state);
    draw_material_response_section(state);
    draw_output_section(state);
    draw_preset_section(state);
    ImGui::Separator();
    ImGui::TextDisabled("%s", L("拖动=草稿；松手 0.3s 后全质量", "Drag = draft; release = full"));
    if (ImGui::Button(L("说明", "About"))) state.show_help = true;
    ImGui::EndChild();
}

void draw_status_bar(AppState& state) {
    const char* backend = state.stats.backend.empty() ? "-" : state.stats.backend.c_str();
    if (state.have_image) {
        ImGui::Text("%s: %s   %s: %dx%d   %s: %u   %s: %.1f ms", L("后端", "Backend"), backend,
                    L("尺寸", "Size"), state.texture_width, state.texture_height,
                    L("采样", "Samples"), state.stats.samples_rendered,
                    L("耗时", "Render"), state.last_wall_ms);
    } else {
        ImGui::TextDisabled("%s %s", L("等待首帧…", "Waiting for the first frame…"), backend);
    }
    if (!state.render_error.empty()) {
        ImGui::SameLine();
        ImGui::TextColored(ImVec4(0.95f, 0.45f, 0.40f, 1.0f), "  %s", state.render_error.c_str());
    }
    if (state.stats.fell_back) {
        ImGui::SameLine();
        ImGui::TextColored(ImVec4(0.95f, 0.75f, 0.35f, 1.0f), "%s",
                           state.stats.fallback_reason.c_str());
    }
}

void draw_preview(AppState& state) {
    ImGui::BeginChild("preview", ImVec2(0.0f, 0.0f), false, ImGuiWindowFlags_NoScrollbar);
    const ImVec2 available = ImGui::GetContentRegionAvail();
    const float footer = ImGui::GetTextLineHeightWithSpacing() + 8.0f;
    const ImVec2 canvas(available.x, std::max(32.0f, available.y - footer));

    ImDrawList* draw = ImGui::GetWindowDrawList();
    const ImVec2 origin = ImGui::GetCursorScreenPos();
    draw->AddRectFilled(origin, ImVec2(origin.x + canvas.x, origin.y + canvas.y),
                        IM_COL32(16, 17, 20, 255));

    if (state.texture != nullptr && state.texture_width > 0 && state.texture_height > 0) {
        const float aspect = static_cast<float>(state.texture_width) /
                             static_cast<float>(state.texture_height);
        float draw_w = canvas.x - 16.0f;
        float draw_h = draw_w / aspect;
        if (draw_h > canvas.y - 16.0f) {
            draw_h = canvas.y - 16.0f;
            draw_w = draw_h * aspect;
        }
        const ImVec2 image_pos(origin.x + (canvas.x - draw_w) * 0.5f,
                               origin.y + (canvas.y - draw_h) * 0.5f);

        // Checkerboard so transparent previews read as transparent, not black.
        if (state.settings.background == sbp::BgMode::Transparent) {
            const float cell = 12.0f;
            for (float y = image_pos.y; y < image_pos.y + draw_h; y += cell) {
                for (float x = image_pos.x; x < image_pos.x + draw_w; x += cell) {
                    const int col = static_cast<int>((x - image_pos.x) / cell) +
                                    static_cast<int>((y - image_pos.y) / cell);
                    const ImU32 colour = (col % 2 == 0) ? IM_COL32(58, 60, 66, 255)
                                                        : IM_COL32(46, 48, 54, 255);
                    draw->AddRectFilled(ImVec2(x, y),
                                        ImVec2(std::min(x + cell, image_pos.x + draw_w),
                                               std::min(y + cell, image_pos.y + draw_h)),
                                        colour);
                }
            }
        }

        ImGui::SetCursorScreenPos(image_pos);
        ImGui::Image((ImTextureID)(intptr_t)(state.texture), ImVec2(draw_w, draw_h));
        draw->AddRect(image_pos, ImVec2(image_pos.x + draw_w, image_pos.y + draw_h),
                      IM_COL32(120, 126, 140, 90));
    } else {
        ImGui::SetCursorScreenPos(origin);
        ImGui::Dummy(canvas);
        const char* text = L("没有预览：先选择材质套图", "No preview yet: pick a material set");
        const ImVec2 size = ImGui::CalcTextSize(text);
        draw->AddText(ImVec2(origin.x + (canvas.x - size.x) * 0.5f,
                             origin.y + (canvas.y - size.y) * 0.5f),
                      IM_COL32(150, 155, 165, 255), text);
    }

    ImGui::SetCursorScreenPos(ImVec2(origin.x, origin.y + canvas.y + 4.0f));
    draw_status_bar(state);
    ImGui::EndChild();
}

void log_frame_summary(const AppState& state) {
    std::fprintf(stderr,
                 "[sbp-gui] frame=%llu backend=%s size=%dx%d samples=%u draft=%d %.1f ms\n",
                 static_cast<unsigned long long>(state.shown_frame_id),
                 state.stats.backend.c_str(), state.texture_width, state.texture_height,
                 state.stats.samples_rendered, state.shown_draft ? 1 : 0, state.last_wall_ms);
}

void process_frames(AppState& state) {
    RenderFrame frame;
    while (state.worker.poll(frame)) {
        if (g_trace) {
            std::fprintf(stderr,
                         "[trace] id=%llu draft=%d queue=%.1f render=%.1f latency=%.1f\n",
                         static_cast<unsigned long long>(frame.id), frame.draft ? 1 : 0,
                         frame.queue_ms, frame.wall_ms, frame.latency_ms);
        }
        state.render_error = frame.error;
        state.last_wall_ms = frame.wall_ms;
        if (!frame.export_message.empty()) state.export_message = frame.export_message;
        // Frames arrive in submission order; ignoring older ones keeps a stale
        // full-quality frame from flashing over a newer draft.
        if (frame.ok && frame.id > state.shown_frame_id) {
            upload_frame(state, frame.image);
            state.stats = frame.stats;
            state.shown_frame_id = frame.id;
            state.have_image = true;
            state.shown_draft = frame.draft;
        }
    }
}

// Pacing rules (why the editor feels responsive):
//   - A draft is submitted at most every kDraftInterval, measured from the last
//     *submission*, not from the last edit. Throttling on "time since last edit"
//     would starve continuous slider drags: the image would only refresh after
//     the user stopped moving for 60 ms.
//   - Drafts may be submitted while the worker is busy; the worker keeps only the
//     newest request, so latency is bounded by one render instead of accumulating.
//   - The full-quality pass happens only after the user has been idle for
//     kIdleForFinal and the worker is not already rendering something stale.
void schedule_renders(AppState& state) {
    const Clock::time_point now = Clock::now();
    if (!state.has_material) return;
    if (!same_settings(state.settings, state.last_seen)) {
        state.last_seen = state.settings;
        state.dirty = true;
        state.last_change = now;
    }

    constexpr std::chrono::milliseconds kDraftInterval{16};
    constexpr std::chrono::milliseconds kIdleForFinal{260};

    if (state.force_render) {
        submit_render(state, true);
        state.last_was_draft = true;
        state.dirty = false;
        return;
    }

    if (state.dirty && now - state.last_submit >= kDraftInterval) {
        submit_render(state, true);
        state.last_was_draft = true;
        state.dirty = false;
        return;
    }

    if (!state.dirty && state.last_was_draft && !state.worker.busy() &&
        now - state.last_change >= kIdleForFinal && now - state.last_submit >= kIdleForFinal) {
        submit_render(state, false);
        state.last_was_draft = false;
    }
}

void draw_menu(AppState& state) {
    if (!ImGui::BeginMenuBar()) return;
    if (ImGui::BeginMenu(L("文件", "File"))) {
        if (ImGui::MenuItem(L("打开套图目录…", "Open texture folder…"))) {
            const std::string picked = pick_folder();
            if (!picked.empty()) {
                std::snprintf(state.path_buffer, sizeof(state.path_buffer), "%s", picked.c_str());
                scan_library(state);
            }
        }
        if (ImGui::MenuItem(L("重新扫描", "Rescan"), nullptr, false,
                            state.path_buffer[0] != '\0')) {
            scan_library(state);
        }
        ImGui::Separator();
        if (ImGui::MenuItem(L("退出", "Quit"))) {
            [NSApp terminate:nil];
        }
        ImGui::EndMenu();
    }
    if (ImGui::BeginMenu(L("视图", "View"))) {
        if (ImGui::MenuItem(L("重置为默认参数", "Reset settings"))) {
            state.settings = sbp::RenderSettings{};
            state.dirty = true;
            state.force_render = true;
            state.last_change = Clock::now() - std::chrono::seconds(1);
        }
        ImGui::EndMenu();
    }
    if (ImGui::BeginMenu(L("帮助", "Help"))) {
        if (ImGui::MenuItem(L("说明 / 快捷键", "About / shortcuts"))) state.show_help = true;
        ImGui::EndMenu();
    }
    ImGui::EndMenuBar();
}

void draw_help(AppState& state) {
    if (!state.show_help) return;
    ImGui::SetNextWindowSize(ImVec2(520, 300), ImGuiCond_FirstUseEver);
    if (ImGui::Begin(L("关于 ShaderBallPreview", "About ShaderBallPreview"), &state.show_help)) {
        ImGui::Text("%s %s (%s)", sbp::kProjectName, sbp::kVersion, SBP_GIT_SHA);
        ImGui::Separator();
        ImGui::TextWrapped(
            "%s",
            L("拖动滑杆时按 640px/4spp 草稿实时预览，停止操作约 0.3 秒后用当前宽高与采样数出全质量图。"
              "预览图与导出 PNG 使用同一条渲染与编码路径，所见即所得。",
              "Dragging renders a 640px/4spp draft; 0.3 s after you stop, the full-resolution image "
              "is rendered. The preview and the exported PNG share one render + encode path."));
        ImGui::Separator();
        ImGui::TextUnformatted(L("鼠标", "Mouse"));
        ImGui::BulletText("%s", L("左键拖动滑杆 / 输入框可直接键入数值", "Drag sliders; double-click to type"));
        ImGui::TextUnformatted(L("提示", "Tips"));
        ImGui::BulletText("%s", L("导出 EXR 适合后续合成，PNG 适合目录缩略图",
                                  "EXR for compositing, PNG for catalogue thumbnails"));
        ImGui::BulletText("%s", L("后端切到 CPU 可对比参考实现，速度约慢 5-10 倍",
                                  "Switch to CPU to compare with the reference renderer"));
    }
    ImGui::End();
}

void draw_app(AppState& state) {
    const ImGuiViewport* viewport = ImGui::GetMainViewport();
    ImGui::SetNextWindowPos(viewport->WorkPos);
    ImGui::SetNextWindowSize(viewport->WorkSize);
    ImGui::Begin("##root", nullptr,
                 ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove |
                     ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoBringToFrontOnFocus |
                     ImGuiWindowFlags_MenuBar);
    draw_menu(state);
    draw_controls(state);
    ImGui::SameLine();
    draw_preview(state);
    ImGui::End();
    draw_help(state);
}

/// Directory that holds the running executable, so a copied/packaged build can
/// find its bundled samples without relying on the current working directory.
std::string executable_directory() {
    char raw[4096];
    std::uint32_t size = sizeof(raw);
    if (_NSGetExecutablePath(raw, &size) == 0) {
        std::error_code ec;
        const fs::path resolved = fs::weakly_canonical(fs::path(raw), ec);
        return (ec ? fs::path(raw) : resolved).parent_path().string();
    }
    std::error_code ec;
    return fs::current_path(ec).string();
}

std::string resolve_default_library() {
    std::error_code ec;
    const fs::path exe = executable_directory();
    const std::vector<fs::path> candidates = {
        fs::current_path(ec) / "examples" / "plank_flooring_04",
        exe / "Samples" / "plank_flooring_04",
        exe / ".." / "Samples" / "plank_flooring_04",
        exe / ".." / ".." / "Samples" / "plank_flooring_04",
        fs::current_path(ec) / "Samples" / "plank_flooring_04",
    };
    for (const auto& candidate : candidates) {
        if (fs::is_directory(candidate / "textures", ec)) {
            const fs::path canonical = fs::weakly_canonical(candidate, ec);
            return (ec ? candidate : canonical).string();
        }
    }
    return {};
}

void init_app(AppState& state) {
    state.settings.width = 768;
    state.settings.height = 768;
    state.settings.spp = 16;
    if (!g_initial_library.empty()) {
        state.library_path = g_initial_library;
    } else {
        const std::string bundled = resolve_default_library();
        if (!bundled.empty()) state.library_path = bundled;
    }
    if (!g_initial_settings.empty()) {
        auto loaded = sbp::load_settings_file(g_initial_settings);
        if (loaded.ok()) state.settings = loaded.value();
        else std::fprintf(stderr, "[sbp-gui] settings: %s\n", loaded.error().message.c_str());
    }
    if (g_initial_backend == "cpu") state.backend_index = 1;
    else if (g_initial_backend == "metal") state.backend_index = 0;
    std::snprintf(state.path_buffer, sizeof(state.path_buffer), "%s",
                  state.library_path.c_str());
    state.presets_directory = presets_dir();
    refresh_presets(state);
    state.worker.start();
    state.worker_started = true;
    std::error_code ec;
    if (fs::exists(state.library_path, ec)) scan_library(state);
    else state.scan_status = L("把示例目录填进来，或点“浏览…”",
                               "Point the folder field at a texture library");
}

void shutdown_app(AppState& state) {
    if (state.worker_started) state.worker.stop();
    state.worker_started = false;
}

/// The window delegate and the capture path can both reach shutdown (capture
/// calls terminate, which closes the window and fires windowWillClose), so the
/// teardown must be idempotent.
void shutdown_gui(AppState& state) {
    if (ImGui::GetCurrentContext() != nullptr) {
        ImGui_ImplMetal_Shutdown();
        ImGui_ImplOSX_Shutdown();
        ImGui::DestroyContext();
    }
    shutdown_app(state);
}

}  // namespace

// ---------------------------------------------------------------- AppKit shell

@interface AppViewController : NSViewController <MTKViewDelegate, NSWindowDelegate>
@end

@interface AppDelegate : NSObject <NSApplicationDelegate>
@property(nonatomic, strong) NSWindow* window;
@end

@implementation AppViewController {
    id<MTLDevice> _device;
    id<MTLCommandQueue> _queue;
    id<MTLTexture> _captureTexture;
    int _captureStep;
    bool _captureSaved;
}

- (instancetype)initWithNibName:(NSString*)name bundle:(NSBundle*)bundle {
    self = [super initWithNibName:name bundle:bundle];
    _device = MTLCreateSystemDefaultDevice();
    if (_device == nil) {
        NSLog(@"Metal is not available on this machine");
        return nil;
    }
    _queue = [_device newCommandQueue];
    app().device = (__bridge void*)_device;

    IMGUI_CHECKVERSION();
    ImGui::CreateContext();
    ImGuiIO& io = ImGui::GetIO();
    io.ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard;
    io.IniFilename = nullptr;   // no stray imgui.ini next to the binary
    apply_style();
    load_fonts();
    ImGui_ImplMetal_Init(_device);
    init_app(app());
    return self;
}

- (void)loadView {
    MTKView* view = [[MTKView alloc] initWithFrame:CGRectMake(0, 0, 1440, 900)];
    view.device = _device;
    view.delegate = self;
    view.paused = NO;
    view.enableSetNeedsDisplay = NO;
    view.preferredFramesPerSecond = 120;   // clamped to the display refresh rate
    view.colorPixelFormat = MTLPixelFormatBGRA8Unorm;
    view.clearColor = MTLClearColorMake(0.07, 0.075, 0.09, 1.0);
    self.view = view;
}

- (void)viewDidLoad {
    [super viewDidLoad];
    ImGui_ImplOSX_Init(self.view);
    [NSApp activateIgnoringOtherApps:YES];
    self.view.window.title = @"ShaderBallPreview — Lighting Editor";
    self.view.window.minSize = NSMakeSize(960, 600);

    if (!g_capture_path.empty()) {
        // Capture mode drives frames from a timer instead of the display link, so
        // it does not depend on the window being visible or on screen recording
        // permission.
        MTKView* view = (MTKView*)self.view;
        view.paused = YES;
        view.enableSetNeedsDisplay = NO;
        [NSTimer scheduledTimerWithTimeInterval:1.0 / 60.0
                                         target:self
                                       selector:@selector(captureStep:)
                                       userInfo:nil
                                        repeats:YES];
    }
}

- (void)captureStep:(NSTimer*)timer {
    MTKView* view = (MTKView*)self.view;
    AppState& state = app();

    constexpr int kWidth = 1440;
    constexpr int kHeight = 900;

    if (_captureTexture == nil) {
        MTLTextureDescriptor* descriptor = [MTLTextureDescriptor
            texture2DDescriptorWithPixelFormat:MTLPixelFormatRGBA8Unorm
                                         width:kWidth
                                        height:kHeight
                                     mipmapped:NO];
        descriptor.usage = MTLTextureUsageRenderTarget | MTLTextureUsageShaderRead;
        descriptor.storageMode = MTLStorageModeShared;
        _captureTexture = [_device newTextureWithDescriptor:descriptor];
    }

    MTLRenderPassDescriptor* pass = [MTLRenderPassDescriptor renderPassDescriptor];
    pass.colorAttachments[0].texture = _captureTexture;
    pass.colorAttachments[0].loadAction = MTLLoadActionClear;
    pass.colorAttachments[0].storeAction = MTLStoreActionStore;
    pass.colorAttachments[0].clearColor = MTLClearColorMake(0.07, 0.075, 0.09, 1.0);

    ImGuiIO& io = ImGui::GetIO();
    if (g_drag_test_frames > 0 && _captureStep >= 6 &&
        _captureStep < 6 + g_drag_test_frames) {
        // Simulated drag: one slider step per frame, like a real continuous drag.
        state.settings.lighting.key_azimuth_deg += 3.0f;
    }

    ImGui_ImplMetal_NewFrame(pass);
    // No ImGui_ImplOSX_NewFrame here: it overwrites DisplaySize with the view's
    // bounds, and the offscreen target has a fixed logical size.
    io.DisplaySize = ImVec2(static_cast<float>(kWidth), static_cast<float>(kHeight));
    io.DisplayFramebufferScale = ImVec2(1.0f, 1.0f);
    io.DeltaTime = 1.0f / 60.0f;
    ImGui::NewFrame();
    process_frames(state);
    schedule_renders(state);
    draw_app(state);
    ImGui::Render();

    id<MTLCommandBuffer> buffer = [_queue commandBuffer];
    id<MTLRenderCommandEncoder> encoder = [buffer renderCommandEncoderWithDescriptor:pass];
    ImGui_ImplMetal_RenderDrawData(ImGui::GetDrawData(), buffer, encoder);
    [encoder endEncoding];
    [buffer commit];
    [buffer waitUntilCompleted];

    ++_captureStep;
    if (!state.have_image && _captureStep < 900) return;      // wait for the first image
    if (_captureStep < g_capture_frames) return;              // give the final pass time

    if (!_captureSaved) {
        _captureSaved = true;
        std::vector<std::uint8_t> pixels(static_cast<std::size_t>(kWidth) *
                                         static_cast<std::size_t>(kHeight) * 4u);
        [_captureTexture getBytes:pixels.data()
                     bytesPerRow:static_cast<NSUInteger>(kWidth) * 4u
                      fromRegion:MTLRegionMake2D(0, 0, kWidth, kHeight)
                     mipmapLevel:0];
        sbp::ImageBuffer image;
        image.width = kWidth;
        image.height = kHeight;
        image.pixels = std::move(pixels);
        auto written = sbp::write_image(image, g_capture_path);
        log_frame_summary(state);
        std::fprintf(stderr, "[sbp-gui] capture %s: %s\n",
                     written.ok() ? "written" : "FAILED", g_capture_path.c_str());
        if (!written.ok()) std::fprintf(stderr, "[sbp-gui] %s\n", written.error().message.c_str());
        shutdown_gui(state);
        [timer invalidate];
        [NSApp terminate:nil];
    }
}

- (void)drawInMTKView:(MTKView*)view {
    ImGuiIO& io = ImGui::GetIO();
    io.DisplaySize.x = view.bounds.size.width;
    io.DisplaySize.y = view.bounds.size.height;
    const CGFloat scale = view.window.screen.backingScaleFactor
                              ?: NSScreen.mainScreen.backingScaleFactor;
    io.DisplayFramebufferScale = ImVec2(static_cast<float>(scale), static_cast<float>(scale));

    id<MTLCommandBuffer> buffer = [_queue commandBuffer];
    MTLRenderPassDescriptor* pass = view.currentRenderPassDescriptor;
    if (pass == nil) {
        [buffer commit];
        return;
    }

    ImGui_ImplMetal_NewFrame(pass);
    ImGui_ImplOSX_NewFrame(view);
    ImGui::NewFrame();

    AppState& state = app();
    process_frames(state);
    schedule_renders(state);
    draw_app(state);

    ImGui::Render();
    ImDrawData* draw_data = ImGui::GetDrawData();
    id<MTLRenderCommandEncoder> encoder = [buffer renderCommandEncoderWithDescriptor:pass];
    [encoder pushDebugGroup:@"sbp-gui"];
    ImGui_ImplMetal_RenderDrawData(draw_data, buffer, encoder);
    [encoder popDebugGroup];
    [encoder endEncoding];
    [buffer presentDrawable:view.currentDrawable];
    [buffer commit];
}

- (void)mtkView:(MTKView*)view drawableSizeWillChange:(CGSize)size {
}

- (void)windowWillClose:(NSNotification*)notification {
    shutdown_gui(app());
}

@end

@implementation AppDelegate

- (BOOL)applicationShouldTerminateAfterLastWindowClosed:(NSApplication*)sender {
    return YES;
}

- (instancetype)init {
    self = [super init];
    if (self != nil) {
        AppViewController* controller = [[AppViewController alloc] initWithNibName:nil bundle:nil];
        self.window = [[NSWindow alloc]
            initWithContentRect:NSMakeRect(0, 0, 1440, 900)
                      styleMask:NSWindowStyleMaskTitled | NSWindowStyleMaskClosable |
                                NSWindowStyleMaskResizable | NSWindowStyleMaskMiniaturizable
                        backing:NSBackingStoreBuffered
                          defer:NO];
        self.window.contentViewController = controller;
        self.window.delegate = controller;
        [self.window center];
        [self.window makeKeyAndOrderFront:self];
    }
    return self;
}

@end

int main(int argc, const char* argv[]) {
    for (int i = 1; i < argc; ++i) {
        const std::string arg = argv[i];
        if (arg == "--capture" && i + 1 < argc) {
            g_capture_path = argv[++i];
            if (g_capture_frames == 0) g_capture_frames = 8;
        } else if (arg == "--frames" && i + 1 < argc) {
            g_capture_frames = std::atoi(argv[++i]);
        } else if (arg == "--library" && i + 1 < argc) {
            g_initial_library = argv[++i];
        } else if (arg == "--backend" && i + 1 < argc) {
            g_initial_backend = argv[++i];
        } else if (arg == "--settings" && i + 1 < argc) {
            g_initial_settings = argv[++i];
        } else if (arg == "--drag-test" && i + 1 < argc) {
            g_drag_test_frames = std::atoi(argv[++i]);
        } else if (arg == "--trace") {
            g_trace = true;
        } else if (arg == "--help" || arg == "-h") {
            std::printf(
                "sbp-gui — interactive lighting editor\n"
                "  sbp-gui [--library <dir>] [--backend metal|cpu]\n"
                "      open the editor on a texture library\n"
                "  sbp-gui --capture <a.png> [--frames N] [--library <dir>]\n"
                "      render the UI offscreen, save a PNG, exit (layout smoke test)\n");
            return 0;
        }
    }
    @autoreleasepool {
        [NSApplication sharedApplication];
        [NSApp setActivationPolicy:NSApplicationActivationPolicyRegular];
        AppDelegate* delegate = [[AppDelegate alloc] init];
        [NSApp setDelegate:delegate];
        [NSApp run];
    }
    return 0;
}
