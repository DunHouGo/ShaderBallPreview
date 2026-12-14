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

#include <execinfo.h>
#include <mach-o/dyld.h>
#include <csignal>

#include <algorithm>
#include <atomic>
#include <cctype>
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

#include "theme.hpp"
#include "language.hpp"

#include "sbp/api.hpp"
#include "sbp/core/paths.hpp"
#include "sbp/render/preset.hpp"
#include "sbp/render/settings_io.hpp"

namespace fs = std::filesystem;

// ---------------------------------------------------------------- small helpers

namespace {

using Clock = std::chrono::steady_clock;

std::atomic<ui::Language> g_language{ui::Language::English};

// --capture <png>: renders the UI offscreen and exits. Used to verify layout and
// text rendering in environments where taking a screen shot is not permitted.
// Set as soon as AppKit starts closing the window. The display link keeps calling
// drawInMTKView afterwards, and drawing after ImGui::DestroyContext() is a null
// dereference - the crash on quit that this flag exists to prevent.
bool g_tearing_down = false;

/// SBP_BACKTRACE=1 turns a segfault into a stack trace on stderr; without a
/// crash reporter (unsigned dev builds) this is the only way to see where it died.
void install_crash_handler() {
    if (std::getenv("SBP_BACKTRACE") == nullptr) return;
    static const int signals[] = {SIGSEGV, SIGBUS, SIGABRT, SIGILL};
    for (int sig : signals) std::signal(sig, [](int code) {
        void* frames[64];
        const int count = backtrace(frames, 64);
        std::fprintf(stderr, "\n[sbp-gui] fatal signal %d, slide=%p\n", code,
                     reinterpret_cast<void*>(_dyld_get_image_vmaddr_slide(0)));
        backtrace_symbols_fd(frames, count, 2);
        std::signal(code, SIG_DFL);
        std::raise(code);
    });
}
std::string g_capture_path;
int g_capture_frames = 0;
int g_capture_width = 1440;    // --capture-size WxH
int g_capture_height = 900;
double g_exit_after_seconds = 0.0;  // --exit-after: close the window, for teardown tests
bool g_trace = false;
int g_drag_test_frames = 0;
std::string g_initial_library;
std::string g_initial_backend;
std::string g_initial_settings;
std::string g_initial_preset;

const char* L(const char* chinese, const char* english) {
    return g_language.load(std::memory_order_relaxed) == ui::Language::Chinese ? chinese
                                                                               : english;
}

void set_language(ui::Language language) {
    g_language.store(language, std::memory_order_relaxed);
    ui::save_language(language);
    NSWindow* window = NSApp.mainWindow;
    if (window != nil) {
        window.title = [NSString stringWithFormat:@"ShaderBallPreview — %@",
                                                [NSString stringWithUTF8String:L(
                                                    "灯光编辑器", "Lighting Editor")]];
    }
}

void init_language() {
    NSArray<NSString*>* languages = [NSLocale preferredLanguages];
    NSString* preferred = languages.count > 0 ? languages[0] : @"";
    g_language.store(ui::load_language([preferred hasPrefix:@"zh"]),
                     std::memory_order_relaxed);
}

using sbp::executable_directory;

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
                    written.ok() ? std::string(L("已保存: ", "saved: ")) + job.export_path
                                 : std::string(L("导出失败: ", "export failed: ")) +
                                       written.error().message;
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

    std::string envmap_directory;                // assets/envmaps beside the build or app
    std::vector<std::string> envmap_files;       // absolute paths, listed in the combo

    std::string presets_directory;              // user scope, where Save writes
    std::vector<sbp::PresetInfo> preset_entries; // bundled + user + material folder
    int preset_index = -1;
    char preset_name[96] = "studio";
    char preset_description[192] = {};
    std::string preset_status;
    std::string preset_loaded_path;              // preset the sliders came from
    sbp::RenderSettings preset_snapshot;         // ...and its values, for dirty state
    std::string preset_pending_name;             // overwrite confirmation target
    bool preset_confirm_overwrite = false;
    bool preset_confirm_delete = false;
    bool preset_refresh_pending = false;         // rescan after the frame (no dangling pointers)
    bool preset_auto_folder = true;              // apply <folder>/preset.json on scan

    bool show_help = false;
};

void clear_language_specific_status(AppState& state) {
    state.scan_status.clear();
    state.export_message.clear();
    state.preset_status.clear();
}

void select_language(AppState& state, ui::Language language) {
    if (g_language.load(std::memory_order_relaxed) == language) return;
    set_language(language);
    clear_language_specific_status(state);
}

AppState& app() {
    static AppState state;
    return state;
}

// ------------------------------------------------------------------- theme

/// SBP_UI_THEME=light|dark pins the *initial* theme (docs screenshots, CI);
/// unset follows the macOS appearance. The View menu can still override it.
ui::ThemeMode theme_mode_from_env() {
    const char* raw = std::getenv("SBP_UI_THEME");
    if (raw == nullptr) return ui::ThemeMode::Auto;
    const std::string value(raw);
    if (value == "light") return ui::ThemeMode::Light;
    if (value == "dark") return ui::ThemeMode::Dark;
    return ui::ThemeMode::Auto;
}

ui::ThemeMode g_theme_mode = theme_mode_from_env();

bool system_is_dark() {
    if (@available(macOS 10.14, *)) {
        NSAppearance* appearance = NSApp.effectiveAppearance;
        if (appearance != nil) {
            NSString* best = [appearance
                bestMatchFromAppearancesWithNames:@[ NSAppearanceNameAqua, NSAppearanceNameDarkAqua ]];
            return [best isEqualToString:NSAppearanceNameDarkAqua];
        }
    }
    return false;
}

bool theme_is_dark() {
    switch (g_theme_mode) {
        case ui::ThemeMode::Light: return false;
        case ui::ThemeMode::Dark: return true;
        case ui::ThemeMode::Auto: break;
    }
    return system_is_dark();
}

/// Re-applies the palette only when the resolved theme actually changed, so a
/// macOS appearance switch restyles the window without a restart.
void sync_theme() {
    static int applied = -1;
    const int dark = theme_is_dark() ? 1 : 0;
    if (applied == dark) return;
    applied = dark;
    ui::apply_style(dark != 0);
}

/// Section header: full-width hover target and one consistent style, so a long
/// panel scrolls in readable chunks instead of one undifferentiated column.
bool section_header(const char* label, bool open_by_default = false) {
    ImGui::Spacing();
    ImGuiTreeNodeFlags flags = ImGuiTreeNodeFlags_SpanAvailWidth;
    if (open_by_default) flags |= ImGuiTreeNodeFlags_DefaultOpen;
    return ImGui::CollapsingHeader(label, flags);
}

// ---------------------------------------------------------------- UI helpers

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
            return;
        }
    }
    io.Fonts->AddFontDefault();
}

const char* scope_label(sbp::PresetScope scope) {
    switch (scope) {
        case sbp::PresetScope::Bundled: return L("内置", "bundled");
        case sbp::PresetScope::MaterialFolder: return L("材质目录", "folder");
        case sbp::PresetScope::User: break;
    }
    return L("用户", "user");
}

bool same_file(const std::string& a, const std::string& b) {
    if (a.empty() || b.empty()) return false;
    std::error_code ec;
    return fs::weakly_canonical(a, ec) == fs::weakly_canonical(b, ec) && !ec;
}

/// Rebuilds the preset list from every scope. Selection and the loaded preset are
/// preserved across refreshes by path, then by name.
void refresh_presets(AppState& state) {
    const std::string keep_path = state.preset_loaded_path;
    std::string keep_name;
    if (state.preset_index >= 0 &&
        state.preset_index < static_cast<int>(state.preset_entries.size())) {
        keep_name = state.preset_entries[static_cast<std::size_t>(state.preset_index)].name;
    }
    std::vector<std::string> material_dirs;
    if (state.has_material && !state.material.source_dir.empty()) {
        material_dirs.push_back(state.material.source_dir);
    }
    if (state.path_buffer[0] != '\0') material_dirs.emplace_back(state.path_buffer);
    state.preset_entries =
        sbp::list_presets(sbp::preset_roots(executable_directory(), material_dirs));

    state.preset_index = -1;
    for (int i = 0; i < static_cast<int>(state.preset_entries.size()); ++i) {
        if (same_file(state.preset_entries[static_cast<std::size_t>(i)].path, keep_path)) {
            state.preset_index = i;
            break;
        }
    }
    if (state.preset_index < 0 && !keep_name.empty()) {
        for (int i = 0; i < static_cast<int>(state.preset_entries.size()); ++i) {
            if (state.preset_entries[static_cast<std::size_t>(i)].name == keep_name) {
                state.preset_index = i;
                break;
            }
        }
    }
    if (g_trace) {
        std::fprintf(stderr, "[trace] presets=%zu index=%d loaded=%s\n",
                     state.preset_entries.size(), state.preset_index, keep_path.c_str());
        for (const auto& info : state.preset_entries) {
            std::fprintf(stderr, "[trace]   %-20s %-8s %s\n", info.name.c_str(),
                         sbp::to_string(info.scope), info.path.c_str());
        }
    }
}

/// Recognises a look that travels with the textures: `<dir>/preset.json` wins,
/// otherwise the first `*.preset.json` in the folder.
std::string folder_preset_file(const std::string& directory) {
    std::error_code ec;
    if (directory.empty() || !fs::is_directory(directory, ec)) return {};
    const fs::path canonical = fs::path(directory) / "preset.json";
    if (fs::is_regular_file(canonical, ec)) return canonical.string();

    static const std::string kSuffix = ".preset.json";
    std::vector<std::string> found;
    for (const auto& entry : fs::directory_iterator(directory, ec)) {
        if (ec) break;
        if (!entry.is_regular_file(ec)) continue;
        const std::string filename = entry.path().filename().string();
        if (filename.size() > kSuffix.size() &&
            filename.compare(filename.size() - kSuffix.size(), kSuffix.size(), kSuffix) == 0) {
            found.push_back(entry.path().string());
        }
    }
    if (found.empty()) return {};
    std::sort(found.begin(), found.end());
    return found.front();
}

/// Presets authored on another machine carry that machine's absolute environment
/// path. Try the preset's own folder and the texture folder for the same file
/// name, and fall back to the analytic rig rather than a path that cannot open.
std::string resolve_environment_path(AppState& state, const std::string& preset_path) {
    std::string& env = state.settings.lighting.envmap_path;
    if (env.empty()) return {};
    std::error_code ec;
    if (fs::is_regular_file(env, ec)) return {};

    const std::string filename = fs::path(env).filename().string();
    std::vector<fs::path> candidates;
    candidates.push_back(fs::path(preset_path).parent_path() / filename);
    if (state.has_material) {
        candidates.push_back(fs::path(state.material.source_dir) / filename);
        candidates.push_back(fs::path(state.material.source_dir) / "textures" / filename);
    }
    for (const auto& candidate : candidates) {
        if (candidate.empty()) continue;
        if (fs::is_regular_file(candidate, ec)) {
            env = candidate.string();
            return L("环境贴图按预设同目录解析", "environment resolved next to the preset");
        }
    }
    env.clear();
    return std::string(L("环境贴图缺失（", "environment missing (")) + filename +
           L("），已改用解析式影棚", "), using the analytic rig");
}

void apply_preset_document(AppState& state, const sbp::PresetDocument& document,
                           const std::string& path) {
    state.settings = document.settings;
    std::snprintf(state.preset_name, sizeof(state.preset_name), "%s", document.name.c_str());
    std::snprintf(state.preset_description, sizeof(state.preset_description), "%s",
                  document.description.c_str());
    const std::string note = resolve_environment_path(state, path);
    state.preset_snapshot = state.settings;
    state.preset_loaded_path = path;
    state.preset_refresh_pending = true;   // re-select the entry that was applied
    state.preset_confirm_overwrite = false;
    state.preset_confirm_delete = false;
    state.dirty = true;
    state.force_render = true;
    state.last_change = Clock::now() - std::chrono::seconds(1);
    state.preset_status = std::string(L("已应用: ", "Applied: ")) + document.name;
    if (!note.empty()) state.preset_status += "  ·  " + note;
}

void apply_preset_file(AppState& state, const std::string& path) {
    auto loaded = sbp::load_preset_file(path);
    if (!loaded.ok()) {
        state.preset_status = loaded.error().message;
        return;
    }
    apply_preset_document(state, loaded.value(), path);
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
    refresh_presets(state);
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
    // A look shipped with the textures wins over the session defaults, so the
    // same folder opens the same way on every machine.
    if (state.preset_auto_folder) {
        const std::string candidate = folder_preset_file(path);
        if (!candidate.empty()) {
            apply_preset_file(state, candidate);
            state.preset_status = std::string(L("已识别同目录预设: ", "Folder preset applied: ")) +
                                  fs::path(candidate).filename().string();
        }
    }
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
    if (!section_header(L("材质套图###material", "Material set###material"), true)) return;
    ImGui::PushItemWidth(-70);
    ImGui::InputText("##folder", state.path_buffer, sizeof(state.path_buffer));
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
        if (ImGui::BeginCombo("##set", current.c_str())) {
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

// Slider + exact-value input box. The slider handles quick sweeps; the box
// takes a typed number (the Cmd-click-on-slider trick, now always visible).
// Both edit the same variable; typed values clamp to the slider range so
// downstream guarantees (shader params, preset round-trips) keep holding.
bool slider_with_input(const char* label, float* v, float min_v, float max_v, const char* fmt) {
    ImGui::PushID(v);
    const ImGuiStyle& style = ImGui::GetStyle();
    const float input_width = ImGui::GetFontSize() * 5.0f;
    const float slider_width =
        std::max(60.0f, ImGui::GetContentRegionAvail().x - input_width -
                            ImGui::CalcTextSize(label).x - style.ItemInnerSpacing.x * 2.0f);
    ImGui::SetNextItemWidth(slider_width);
    bool changed = ImGui::SliderFloat("##slider", v, min_v, max_v, fmt,
                                      ImGuiSliderFlags_AlwaysClamp);
    ImGui::SameLine(0, style.ItemInnerSpacing.x);
    ImGui::SetNextItemWidth(input_width);
    if (ImGui::InputFloat("##input", v, 0.0f, 0.0f, fmt)) {
        *v = std::clamp(*v, min_v, max_v);
        changed = true;
    }
    // SameLine leaves the cursor at the line's top (window-local); centre the
    // label within the frame height so it lines up with the slider and box.
    ImGui::SameLine(0, style.ItemInnerSpacing.x);
    ImGui::SetCursorPosY(ImGui::GetCursorPosY() +
                         (ImGui::GetFrameHeight() - ImGui::GetTextLineHeight()) * 0.5f);
    ImGui::TextUnformatted(label);
    ImGui::PopID();
    return changed;
}

bool slider_with_input(const char* label, int* v, int min_v, int max_v) {
    ImGui::PushID(v);
    const ImGuiStyle& style = ImGui::GetStyle();
    const float input_width = ImGui::GetFontSize() * 3.4f;
    const float slider_width =
        std::max(60.0f, ImGui::GetContentRegionAvail().x - input_width -
                            ImGui::CalcTextSize(label).x - style.ItemInnerSpacing.x * 2.0f);
    ImGui::SetNextItemWidth(slider_width);
    bool changed = ImGui::SliderInt("##slider", v, min_v, max_v, "%d",
                                    ImGuiSliderFlags_AlwaysClamp);
    ImGui::SameLine(0, style.ItemInnerSpacing.x);
    ImGui::SetNextItemWidth(input_width);
    if (ImGui::InputInt("##input", v, 0, 0)) {
        *v = std::clamp(*v, min_v, max_v);
        changed = true;
    }
    ImGui::SameLine(0, style.ItemInnerSpacing.x);
    ImGui::SetCursorPosY(ImGui::GetCursorPosY() +
                         (ImGui::GetFrameHeight() - ImGui::GetTextLineHeight()) * 0.5f);
    ImGui::TextUnformatted(label);
    ImGui::PopID();
    return changed;
}

void draw_lighting_section(AppState& state) {
    sbp::LightingSettings& light = state.settings.lighting;
    if (!section_header(L("灯光###lighting", "Lighting###lighting"), true)) return;

    slider_with_input(L("主光方位", "Key azimuth"), &light.key_azimuth_deg, -180.0f, 180.0f,
                      "%.1f°");
    slider_with_input(L("主光仰角", "Key elevation"), &light.key_elevation_deg, -90.0f, 90.0f,
                      "%.1f°");
    slider_with_input(L("主光强度", "Key intensity"), &light.key_intensity, 0.0f, 6.0f, "%.2f");
    slider_with_input(L("主光尺寸", "Key size"), &light.key_size_deg, 0.2f, 20.0f, "%.2f°");

    // Colours are edited in display sRGB (what a hex picker shows) and stored linear.
    float key_srgb[3] = {linear_to_srgb(light.key_color[0]), linear_to_srgb(light.key_color[1]),
                         linear_to_srgb(light.key_color[2])};
    if (ImGui::ColorEdit3(L("主光颜色", "Key color"), key_srgb,
                          ImGuiColorEditFlags_DisplayHex)) {
        for (int i = 0; i < 3; ++i) light.key_color[i] = srgb_to_linear(key_srgb[i]);
    }

    slider_with_input(L("补光强度", "Fill intensity"), &light.fill_intensity, 0.0f, 4.0f, "%.2f");
    float fill_srgb[3] = {linear_to_srgb(light.fill_color[0]), linear_to_srgb(light.fill_color[1]),
                          linear_to_srgb(light.fill_color[2])};
    if (ImGui::ColorEdit3(L("补光颜色", "Fill color"), fill_srgb,
                          ImGuiColorEditFlags_DisplayHex)) {
        for (int i = 0; i < 3; ++i) light.fill_color[i] = srgb_to_linear(fill_srgb[i]);
    }

    slider_with_input(L("轮廓光", "Rim"), &light.rim_intensity, 0.0f, 4.0f, "%.2f");
    slider_with_input(L("平坦环境", "Ambient"), &light.ambient, 0.0f, 2.0f, "%.3f");
}

void draw_environment_section(AppState& state) {
    sbp::LightingSettings& light = state.settings.lighting;
    if (!section_header(L("环境###environment", "Environment###environment"), true)) return;

    // Every map in assets/envmaps is one click away; the rig stays the explicit
    // "no map" entry, so the field can never be in an ambiguous empty state.
    const std::string current =
        light.envmap_path.empty() ? std::string()
                                  : fs::path(light.envmap_path).filename().string();
    ImGui::SetNextItemWidth(-1);
    if (ImGui::BeginCombo("##envmap",
                          current.empty() ? L("解析式影棚（无贴图）", "Analytic studio rig")
                                          : current.c_str())) {
        if (ImGui::Selectable(L("解析式影棚（无贴图）", "Analytic studio rig"),
                              light.envmap_path.empty())) {
            light.envmap_path.clear();
        }
        for (const std::string& file : state.envmap_files) {
            const std::string name = fs::path(file).filename().string();
            if (ImGui::Selectable(name.c_str(), same_file(file, light.envmap_path))) {
                light.envmap_path = file;
            }
            if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", file.c_str());
        }
        if (state.envmap_files.empty()) {
            ImGui::TextDisabled("%s", L("没有找到环境贴图", "No HDRI in the assets folder"));
        }
        ImGui::EndCombo();
    }
    if (ImGui::Button(L("选择 HDR/EXR…", "Choose HDR/EXR…"))) {
        NSOpenPanel* panel = [NSOpenPanel openPanel];
        panel.canChooseFiles = YES;
        panel.canChooseDirectories = NO;
        panel.allowsMultipleSelection = NO;
        // A stray AppKit exception here used to abort the whole app; a failed
        // picker should only cost the user one click.
        @try {
            if ([panel runModal] == NSModalResponseOK && panel.URL != nil) {
                light.envmap_path = to_std(panel.URL.path);
            }
        } @catch (NSException* exception) {
            std::fprintf(stderr, "[sbp-gui] open panel: %s\n",
                         exception.reason != nil ? exception.reason.UTF8String : "unknown");
        }
    }
    slider_with_input(L("环境强度", "Env intensity"), &light.env_intensity, 0.0f, 4.0f, "%.2f");
    slider_with_input(L("环境旋转", "Env rotation"), &light.env_rotation_deg, -180.0f, 180.0f,
                      "%.1f°");
}

void draw_background_section(AppState& state) {
    if (!section_header(L("背景与相机###camera", "Background & camera###camera"))) return;
    int mode = static_cast<int>(state.settings.background);
    const char* modes[] = {L("透明", "Transparent"), L("纯色", "Solid")};
    // BgMode: Transparent = 0, Solid = 1
    if (ImGui::Combo(L("背景模式", "Background"), &mode, modes, IM_ARRAYSIZE(modes))) {
        state.settings.background = static_cast<sbp::BgMode>(mode);
    }
    if (state.settings.background == sbp::BgMode::Solid) {
        ImGui::ColorEdit3(L("背景色", "Backdrop"), state.settings.bg_color,
                          ImGuiColorEditFlags_DisplayHex);
    }
    slider_with_input(L("曝光", "Exposure"), &state.settings.exposure, -3.0f, 3.0f, "%.2f");

    int tonemap = static_cast<int>(state.settings.tonemap);
    const char* tonemaps[] = {"ACES", "AgX", "Reinhard", "Linear"};
    if (ImGui::Combo(L("色调映射", "Tonemap"), &tonemap, tonemaps, IM_ARRAYSIZE(tonemaps))) {
        state.settings.tonemap = static_cast<sbp::Tonemap>(tonemap);
    }

    slider_with_input(L("相机方位", "Camera yaw"), &state.settings.camera.yaw_deg, -180.0f,
                      180.0f, "%.1f°");
    slider_with_input(L("相机俯仰", "Camera pitch"), &state.settings.camera.pitch_deg, -60.0f,
                      60.0f, "%.1f°");
    slider_with_input(L("相机距离", "Distance"), &state.settings.camera.distance_scale, 0.5f,
                      2.0f, "%.2f");
    slider_with_input(L("视野", "Field of view"), &state.settings.camera.fov_y_deg, 10.0f, 80.0f,
                      "%.1f°");
}

void draw_material_response_section(AppState& state) {
    if (!section_header(L("材质响应###material-response", "Material response###material-response")))
        return;
    slider_with_input(L("平铺", "Tiling"), &state.settings.tiling, 0.25f, 8.0f, "%.2f");
    slider_with_input(L("法线强度", "Normal strength"), &state.settings.normal_strength, 0.0f,
                      3.0f, "%.2f");
    slider_with_input(L("置换强度", "Height strength"), &state.settings.height_strength, 0.0f,
                      2.0f, "%.2f");
}

void draw_output_section(AppState& state) {
    if (!section_header(L("输出与后端###output", "Output & backend###output"), true)) return;
    int width = static_cast<int>(state.settings.width);
    int height = static_cast<int>(state.settings.height);
    // Drag fields, not steppers: two numbers separated by a x read as one value,
    // and dragging is how every other number in the panel behaves.
    ImGui::SetNextItemWidth(96);
    bool resized = ImGui::DragInt("##width", &width, 3.0f, 64, 2048, "%d",
                                  ImGuiSliderFlags_AlwaysClamp);
    ImGui::SameLine(0, 6);
    ImGui::TextUnformatted("x");
    ImGui::SameLine(0, 6);
    ImGui::SetNextItemWidth(96);
    resized |= ImGui::DragInt("##height", &height, 3.0f, 64, 2048, "%d",
                              ImGuiSliderFlags_AlwaysClamp);
    if (resized) {
        state.settings.width = static_cast<std::uint32_t>(std::clamp(width, 64, 2048));
        state.settings.height = static_cast<std::uint32_t>(std::clamp(height, 64, 2048));
    }
    ImGui::SameLine();
    ImGui::TextUnformatted(L("尺寸", "Size"));
    int spp = static_cast<int>(state.settings.spp);
    if (slider_with_input(L("采样", "SPP"), &spp, 1, 64)) {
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

void import_preset_dialog(AppState& state) {
    NSOpenPanel* panel = [NSOpenPanel openPanel];
    panel.canChooseFiles = YES;
    panel.canChooseDirectories = NO;
    panel.allowsMultipleSelection = NO;
    panel.message = to_ns(L("选择预设 JSON 文件", "Choose a preset JSON file"));
    if ([panel runModal] != NSModalResponseOK || panel.URL == nil) return;

    const std::string source = to_std(panel.URL.path);
    auto imported = sbp::import_preset_file(source, state.presets_directory);
    if (imported.ok()) {
        state.preset_loaded_path = imported.value();
        state.preset_refresh_pending = true;
        state.preset_status = std::string(L("已导入: ", "Imported: ")) + imported.value();
    } else {
        state.preset_status = imported.error().message + ": " + imported.error().context;
    }
}

void export_preset_dialog(AppState& state) {
    const std::string stem = sbp::sanitise_preset_name(state.preset_name);
    std::string path = pick_save_path(stem + ".json");
    if (path.empty()) return;
    if (fs::path(path).extension().empty()) path += ".json";

    sbp::PresetDocument document;
    document.name = stem;
    document.description = state.preset_description;
    document.settings = state.settings;
    auto saved = sbp::save_preset_file(document, path);
    state.preset_status = saved.ok() ? std::string(L("已导出: ", "Exported: ")) + path
                                     : saved.error().message;
}

void reveal_presets_folder(AppState& state) {
    std::error_code ec;
    fs::create_directories(state.presets_directory, ec);
    NSURL* url = [NSURL fileURLWithPath:to_ns(state.presets_directory)];
    if (url != nil) [[NSWorkspace sharedWorkspace] openURL:url];
}

void draw_preset_section(AppState& state) {
    // Rebuild the list first (after a save / import / delete last frame) so the
    // combo and the buttons read a stable vector for the whole frame.
    if (state.preset_refresh_pending) {
        state.preset_refresh_pending = false;
        refresh_presets(state);
    }
    if (!section_header(L("预设###presets", "Presets###presets"), true)) return;

    const sbp::PresetInfo* selected =
        state.preset_index >= 0 &&
                state.preset_index < static_cast<int>(state.preset_entries.size())
            ? &state.preset_entries[static_cast<std::size_t>(state.preset_index)]
            : nullptr;

    // ---- selector: name + scope, so a shared preset is never confused with a
    // local one of the same name
    char current[160];
    if (selected != nullptr) {
        std::snprintf(current, sizeof(current), "%s  ·  %s", selected->name.c_str(),
                      scope_label(selected->scope));
    } else {
        std::snprintf(current, sizeof(current), "%s", L("（未选择）", "(none)"));
    }
    ImGui::SetNextItemWidth(-1);
    if (ImGui::BeginCombo("##preset", current)) {
        for (int i = 0; i < static_cast<int>(state.preset_entries.size()); ++i) {
            const sbp::PresetInfo& info = state.preset_entries[static_cast<std::size_t>(i)];
            std::string label = info.name + "  ·  " + scope_label(info.scope);
            if (!info.error.empty()) label += L("  (无法读取)", "  (unreadable)");
            if (ImGui::Selectable(label.c_str(), i == state.preset_index)) {
                state.preset_index = i;
                state.preset_confirm_delete = false;
                state.preset_confirm_overwrite = false;
                std::snprintf(state.preset_name, sizeof(state.preset_name), "%s",
                              info.name.c_str());
                std::snprintf(state.preset_description, sizeof(state.preset_description), "%s",
                              info.description.c_str());
            }
            if (!info.path.empty() && ImGui::IsItemHovered()) ImGui::SetTooltip("%s", info.path.c_str());
        }
        if (state.preset_entries.empty()) {
            ImGui::TextDisabled("%s", L("没有找到预设文件", "No preset files found"));
        }
        ImGui::EndCombo();
    }
    if (selected != nullptr) {
        if (!selected->error.empty()) {
            ui::text_danger("%s", selected->error.c_str());
        } else {
            // The description is edited below, so only provenance is echoed here.
            std::string meta;
            if (!selected->author.empty()) meta = std::string(L("作者 ", "by ")) + selected->author;
            if (!selected->created.empty()) {
                if (!meta.empty()) meta += " · ";
                meta += selected->created.substr(0, std::min<std::size_t>(10, selected->created.size()));
            }
            if (selected->legacy) {
                if (!meta.empty()) meta += " · ";
                meta += L("旧格式文件", "legacy file");
            }
            if (!meta.empty()) ImGui::TextDisabled("%s", meta.c_str());
        }
    }

    const bool modified = !state.preset_loaded_path.empty() &&
                          !sbp::settings_equal(state.settings, state.preset_snapshot);
    if (modified) {
        ui::text_warn("%s", L("参数已改动，尚未保存到预设", "Modified — not saved to the preset"));
    }

    ImGui::SetNextItemWidth(-1);
    ImGui::InputTextWithHint("##presetname", L("预设名称", "Preset name"), state.preset_name,
                             sizeof(state.preset_name));
    ImGui::SetNextItemWidth(-1);
    ImGui::InputTextWithHint("##presetdesc", L("一句描述（可选）", "One-line note (optional)"),
                             state.preset_description, sizeof(state.preset_description));
    // A single-line field clips whatever does not fit; the tooltip is how the
    // whole note stays readable without growing the panel.
    if (state.preset_description[0] != '\0' && ImGui::IsItemHovered()) {
        ImGui::SetTooltip("%s", state.preset_description);
    }

    const std::string stem = sbp::sanitise_preset_name(state.preset_name);
    const fs::path save_path = fs::path(state.presets_directory) / (stem + ".json");
    std::error_code ec;
    const bool save_exists = fs::is_regular_file(save_path, ec);
    // Saving under a name that already exists in another scope (bundled or
    // material folder) does not hit save_exists - it writes a user-scope copy
    // that silently shadows the other preset on every later apply. Require the
    // same double-click confirmation as a direct overwrite.
    bool shadows_other_scope = false;
    for (const sbp::PresetInfo& info : state.preset_entries) {
        if (info.name == stem && info.scope != sbp::PresetScope::User) {
            shadows_other_scope = true;
            break;
        }
    }
    const bool confirm_overwrite =
        state.preset_confirm_overwrite && state.preset_pending_name == stem;

    ui::push_accent_button();
    const bool save_clicked =
        ImGui::Button(confirm_overwrite ? L("确认覆盖", "Confirm overwrite") : L("保存", "Save"));
    ui::pop_accent_button();
    if (save_clicked) {
        if ((save_exists || shadows_other_scope) && !confirm_overwrite) {
            state.preset_confirm_overwrite = true;
            state.preset_pending_name = stem;
            state.preset_status =
                shadows_other_scope
                    ? std::string(L("同名预设已存在于内置/材质目录，再点一次将以用户副本遮蔽它: ",
                                    "Same name exists as bundled/material preset; click again to shadow it with a user copy: ")) +
                          stem
                    : std::string(L("已存在同名预设，再点一次覆盖: ", "Exists, click again to overwrite: ")) +
                          stem;
        } else {
            sbp::PresetDocument document;
            document.name = stem;
            document.description = state.preset_description;
            document.settings = state.settings;
            auto saved = sbp::save_preset_file(document, save_path.string());
            state.preset_confirm_overwrite = false;
            state.preset_pending_name.clear();
            if (saved.ok()) {
                state.preset_loaded_path = save_path.string();
                state.preset_snapshot = state.settings;
                state.preset_refresh_pending = true;
                state.preset_status =
                    std::string(L("已保存: ", "Saved: ")) + save_path.string();
            } else {
                state.preset_status = saved.error().message;
            }
        }
    }
    ImGui::SameLine();
    ImGui::BeginDisabled(selected == nullptr || !selected->error.empty());
    if (ImGui::Button(L("应用", "Apply"))) {
        const std::string path = selected->path;
        apply_preset_file(state, path);
    }
    ImGui::EndDisabled();

    ImGui::SameLine();
    const bool deletable = selected != nullptr && selected->scope == sbp::PresetScope::User;
    ImGui::BeginDisabled(!deletable);
    if (ImGui::Button(state.preset_confirm_delete ? L("确认删除", "Confirm delete")
                                                  : L("删除", "Delete"))) {
        if (!state.preset_confirm_delete) {
            state.preset_confirm_delete = true;
            state.preset_pending_name = selected->name;
            state.preset_status =
                std::string(L("再点一次删除: ", "Click again to delete: ")) + selected->name;
        } else {
            const std::string path = selected->path;
            fs::remove(path, ec);
            state.preset_confirm_delete = false;
            state.preset_pending_name.clear();
            state.preset_loaded_path.clear();
            state.preset_entries.clear();
            state.preset_index = -1;
            state.preset_refresh_pending = true;
            state.preset_status = ec ? ec.message() : std::string(L("已删除", "Deleted"));
        }
    }
    ImGui::EndDisabled();

    if (ImGui::Button(L("导入…", "Import…"))) {
        import_preset_dialog(state);
    }
    ImGui::SameLine();
    if (ImGui::Button(L("导出…", "Export…"))) {
        export_preset_dialog(state);
    }
    ImGui::SameLine();
    if (ImGui::Button(L("目录", "Folder"))) {
        reveal_presets_folder(state);
    }

    ImGui::Checkbox(L("自动应用同目录 preset.json", "Auto-apply folder preset.json"),
                    &state.preset_auto_folder);
    ImGui::SameLine();
    if (ImGui::Button(L("恢复默认", "Reset"))) {
        state.settings = sbp::RenderSettings{};
        state.preset_loaded_path.clear();
        state.dirty = true;
        state.force_render = true;
        state.last_change = Clock::now() - std::chrono::seconds(1);
    }
    if (!state.preset_status.empty()) ImGui::TextWrapped("%s", state.preset_status.c_str());
}

void draw_controls(AppState& state) {
    ImGui::BeginChild("controls", ImVec2(400.0f, 0.0f), true);
    draw_material_section(state);
    draw_lighting_section(state);
    draw_environment_section(state);
    draw_background_section(state);
    draw_material_response_section(state);
    draw_preset_section(state);
    draw_output_section(state);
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
        ui::text_danger("  %s", state.render_error.c_str());
    }
    if (state.stats.fell_back) {
        ImGui::SameLine();
        ui::text_warn("%s", state.stats.fallback_reason.c_str());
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
                        ImGui::GetColorU32(ui::palette().stage), 10.0f);

    if (state.texture != nullptr && state.texture_width > 0 && state.texture_height > 0) {
        const float aspect = static_cast<float>(state.texture_width) /
                             static_cast<float>(state.texture_height);
        float draw_w = canvas.x - 28.0f;
        float draw_h = draw_w / aspect;
        if (draw_h > canvas.y - 28.0f) {
            draw_h = canvas.y - 28.0f;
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
                    const ImU32 colour = (col % 2 == 0)
                                             ? ImGui::GetColorU32(ui::palette().checker_a)
                                             : ImGui::GetColorU32(ui::palette().checker_b);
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
                      ImGui::GetColorU32(ui::palette().image_border));
    } else {
        ImGui::SetCursorScreenPos(origin);
        ImGui::Dummy(canvas);
        const char* text = L("没有预览：先选择材质套图", "No preview yet: pick a material set");
        const ImVec2 size = ImGui::CalcTextSize(text);
        draw->AddText(ImVec2(origin.x + (canvas.x - size.x) * 0.5f,
                             origin.y + (canvas.y - size.y) * 0.5f),
                      ImGui::GetColorU32(ui::palette().text_muted), text);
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
    if (!sbp::settings_equal(state.settings, state.last_seen)) {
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
    ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(11, 6));
    if (!ImGui::BeginMenuBar()) {
        ImGui::PopStyleVar();
        return;
    }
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
        if (ImGui::MenuItem(L("导入预设…", "Import preset…"))) import_preset_dialog(state);
        if (ImGui::MenuItem(L("导出当前参数为预设…", "Export settings as preset…"))) {
            export_preset_dialog(state);
        }
        if (ImGui::MenuItem(L("打开预设目录", "Show presets folder"))) {
            reveal_presets_folder(state);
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
        ImGui::Separator();
        if (ImGui::BeginMenu(L("外观", "Appearance"))) {
            if (ImGui::MenuItem(L("跟随系统", "Follow system"), nullptr,
                                g_theme_mode == ui::ThemeMode::Auto)) {
                g_theme_mode = ui::ThemeMode::Auto;
            }
            if (ImGui::MenuItem(L("浅色", "Light"), nullptr,
                                g_theme_mode == ui::ThemeMode::Light)) {
                g_theme_mode = ui::ThemeMode::Light;
            }
            if (ImGui::MenuItem(L("深色", "Dark"), nullptr,
                                g_theme_mode == ui::ThemeMode::Dark)) {
                g_theme_mode = ui::ThemeMode::Dark;
            }
            ImGui::EndMenu();
        }
        ImGui::EndMenu();
    }
    if (ImGui::BeginMenu(L("语言", "Language"))) {
        if (ImGui::MenuItem("简体中文", nullptr,
                            g_language.load(std::memory_order_relaxed) == ui::Language::Chinese)) {
            select_language(state, ui::Language::Chinese);
        }
        if (ImGui::MenuItem("English", nullptr,
                            g_language.load(std::memory_order_relaxed) == ui::Language::English)) {
            select_language(state, ui::Language::English);
        }
        ImGui::EndMenu();
    }
    if (ImGui::BeginMenu(L("帮助", "Help"))) {
        if (ImGui::MenuItem(L("说明 / 快捷键", "About / shortcuts"))) state.show_help = true;
        ImGui::EndMenu();
    }
    ImGui::EndMenuBar();
    ImGui::PopStyleVar();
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
        ImGui::BulletText(
            "%s", L("调好效果后「保存」写入预设目录，「导出…」得到一个可发给别人的 JSON，"
                    "对方「导入…」即可复现；把同名 preset.json 放进贴图目录，扫描时自动套用。",
                    "Save writes to the preset folder; Export produces a JSON you can hand to "
                    "someone else (Import restores it). A preset.json inside a texture folder is "
                    "applied automatically on scan."));
    }
    ImGui::End();
}

void draw_app(AppState& state) {
    sync_theme();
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

std::string resolve_default_library() {
    std::error_code ec;
    const fs::path exe = executable_directory();
    const std::vector<fs::path> candidates = {
        exe / "examples" / "plank_flooring_04",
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

/// Directory that may hold environment maps. Same lookup order as the sample
/// material set: run from the repo, or beside a packaged executable.
std::string envmap_directory() {
    std::error_code ec;
    const fs::path exe = executable_directory();
    const std::vector<fs::path> candidates = {
        exe / "assets" / "envmaps",
        fs::current_path(ec) / "assets" / "envmaps",
        exe / "envmaps",
        exe / ".." / "assets" / "envmaps",
        exe / ".." / ".." / "assets" / "envmaps",
    };
    for (const auto& dir : candidates) {
        if (fs::is_directory(dir, ec)) return dir.string();
    }
    return {};
}

void collect_envmaps(AppState& state) {
    state.envmap_directory = envmap_directory();
    state.envmap_files.clear();
    if (state.envmap_directory.empty()) return;
    std::error_code ec;
    for (const auto& entry : fs::directory_iterator(state.envmap_directory, ec)) {
        if (!entry.is_regular_file(ec)) continue;
        std::string ext = entry.path().extension().string();
        std::transform(ext.begin(), ext.end(), ext.begin(),
                       [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
        if (ext == ".hdr" || ext == ".exr" || ext == ".png") {
            state.envmap_files.push_back(entry.path().string());
        }
    }
    std::sort(state.envmap_files.begin(), state.envmap_files.end());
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
    state.presets_directory = sbp::user_presets_dir();
    {
        std::error_code ec;
        fs::create_directories(state.presets_directory, ec);
    }
    refresh_presets(state);
    state.worker.start();
    state.worker_started = true;
    std::error_code ec;
    if (fs::exists(state.library_path, ec)) scan_library(state);
    else state.scan_status = L("把示例目录填进来，或点“浏览…”",
                               "Point the folder field at a texture library");

    // --preset <name|file> is resolved after the scan so it can also name a preset
    // that sits next to the textures, and then overrides the folder's own
    // preset.json — an explicit flag beats the recognised convention.
    if (!g_initial_preset.empty()) {
        const auto roots = sbp::preset_roots(executable_directory(),
                                             {state.material.source_dir, state.path_buffer});
        auto resolved = sbp::resolve_preset(g_initial_preset, roots);
        if (resolved.ok()) {
            apply_preset_file(state, resolved.value());
        } else {
            std::fprintf(stderr, "[sbp-gui] preset: %s\n", resolved.error().message.c_str());
        }
    } else if (g_initial_settings.empty()) {
        // Plain startup opens on the bundled PolyHaven look - the same document
        // `sbp-cli` renders with no arguments, so the GUI default and the CLI
        // default are pixel-identical. An explicit --settings file wins over
        // the built-in look. Applying the preset pins env_intensity 0 and marks
        // a preset as loaded, which is what keeps the scene on the preset's own
        // analytic rig; stacking the studio HDRI on top of it would double-light
        // the ball (key 1.8 + fill 1.4 + ambient 0.35 already add up).
        const auto roots = sbp::preset_roots(executable_directory(),
                                             {state.material.source_dir, state.path_buffer});
        auto resolved = sbp::resolve_preset("polyhaven-preview", roots);
        if (resolved.ok()) {
            apply_preset_file(state, resolved.value());
            std::fprintf(stderr, "[sbp-gui] default preset: %s\n", resolved.value().c_str());
        } else {
            std::fprintf(stderr, "[sbp-gui] default preset: %s\n",
                         resolved.error().message.c_str());
        }
    }
    // No HDRI injection on plain startup any more: the defaults ARE the
    // polyhaven-preview look (analytic rig, env_intensity 0). Forcing the
    // bundled studio map with env_intensity 1 on top of those defaults lit the
    // scene twice - key/fill/ambient AND the full IBL - which is brighter and
    // glossier than either look alone. The bundled HDRI is still one dropdown
    // entry away in the envmap list.
    collect_envmaps(state);
}

void shutdown_app(AppState& state) {
    if (state.worker_started) state.worker.stop();
    state.worker_started = false;
}

/// The window delegate and the capture path can both reach shutdown (capture
/// calls terminate, which closes the window and fires windowWillClose), so the
/// teardown must be idempotent.
///
/// The ImGui and Metal contexts are deliberately *not* destroyed here. Frames
/// already on the GPU keep a completion handler that touches the backend's
/// buffer pool, and it is delivered to the main queue after this returns -
/// freeing the pool first is a segfault on quit (SIGSEGV in
/// ImGui_ImplMetal_RenderDrawData's handler). Every caller terminates the
/// process immediately afterwards, so the OS reclaims the contexts for us.
void shutdown_gui(AppState& state) {
    g_tearing_down = true;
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
    init_language();
    sync_theme();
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
    const ImVec4 window = ui::palette().window_bg;
    view.clearColor = MTLClearColorMake(window.x, window.y, window.z, 1.0);
    self.view = view;
}

- (void)viewDidLoad {
    [super viewDidLoad];
    ImGui_ImplOSX_Init(self.view);
    [NSApp activateIgnoringOtherApps:YES];
    self.view.window.title = [NSString stringWithFormat:@"ShaderBallPreview — %@",
                              [NSString stringWithUTF8String:L("灯光编辑器", "Lighting Editor")]];
    self.view.window.minSize = NSMakeSize(960, 600);

    if (g_exit_after_seconds > 0.0 && g_capture_path.empty()) {
        // Teardown regression: close the window while the display link is still
        // running, which is exactly what clicking the red button does.
        [NSTimer scheduledTimerWithTimeInterval:g_exit_after_seconds
                                         target:self
                                       selector:@selector(closeWindowForTest:)
                                       userInfo:nil
                                        repeats:NO];
    }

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

- (void)closeWindowForTest:(NSTimer*)timer {
    [self.view.window close];
}

- (void)captureStep:(NSTimer*)timer {
    if (g_tearing_down) return;
    AppState& state = app();

    // --capture-size overrides this: a taller target shows the whole panel in
    // one shot, which is how the docs image is produced.
    const auto kWidth = static_cast<std::uint32_t>(g_capture_width);
    const auto kHeight = static_cast<std::uint32_t>(g_capture_height);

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
    const ImVec4 stage = ui::palette().window_bg;
    pass.colorAttachments[0].clearColor = MTLClearColorMake(stage.x, stage.y, stage.z, 1.0);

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
    if (g_tearing_down || ImGui::GetCurrentContext() == nullptr) return;
    ImGuiIO& io = ImGui::GetIO();
    io.DisplaySize.x = static_cast<float>(view.bounds.size.width);
    io.DisplaySize.y = static_cast<float>(view.bounds.size.height);
    const CGFloat windowScale = view.window.screen.backingScaleFactor;
    const CGFloat scale = windowScale > 0 ? windowScale : NSScreen.mainScreen.backingScaleFactor;
    io.DisplayFramebufferScale = ImVec2(static_cast<float>(scale), static_cast<float>(scale));

    const ImVec4 window = ui::palette().window_bg;
    view.clearColor = MTLClearColorMake(window.x, window.y, window.z, 1.0);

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
    // Detach first: the display link fires on the main run loop, and a frame
    // rendered after DestroyContext() dereferences a null context.
    MTKView* view = (MTKView*)self.view;
    view.delegate = nil;
    view.paused = YES;
    view.enableSetNeedsDisplay = NO;
    shutdown_gui(app());
}

@end

@implementation AppDelegate

- (BOOL)applicationShouldTerminateAfterLastWindowClosed:(NSApplication*)sender {
    return YES;
}

- (void)applicationWillTerminate:(NSNotification*)notification {
    // Cmd+Q and the File menu quit without closing the window first.
    shutdown_gui(app());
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
        } else if (arg == "--capture-size" && i + 1 < argc) {
            const std::string spec(argv[++i]);
            const std::size_t sep = spec.find('x');
            if (sep != std::string::npos) {
                const int w = std::atoi(spec.substr(0, sep).c_str());
                const int h = std::atoi(spec.substr(sep + 1).c_str());
                if (w >= 320 && h >= 240) {
                    g_capture_width = w;
                    g_capture_height = h;
                }
            }
        } else if (arg == "--frames" && i + 1 < argc) {
            g_capture_frames = std::atoi(argv[++i]);
        } else if (arg == "--library" && i + 1 < argc) {
            g_initial_library = argv[++i];
        } else if (arg == "--backend" && i + 1 < argc) {
            g_initial_backend = argv[++i];
        } else if (arg == "--settings" && i + 1 < argc) {
            g_initial_settings = argv[++i];
        } else if (arg == "--preset" && i + 1 < argc) {
            g_initial_preset = argv[++i];
        } else if (arg == "--exit-after" && i + 1 < argc) {
            g_exit_after_seconds = std::atof(argv[++i]);
        } else if (arg == "--drag-test" && i + 1 < argc) {
            g_drag_test_frames = std::atoi(argv[++i]);
        } else if (arg == "--trace") {
            g_trace = true;
        } else if (arg == "--help" || arg == "-h") {
            std::printf(
                "sbp-gui — interactive lighting editor\n"
                "  sbp-gui [--library <dir>] [--backend metal|cpu] [--preset <name|file>]\n"
                "      open the editor on a texture library, optionally from a preset\n"
                "  sbp-gui --capture <a.png> [--frames N] [--library <dir>] [--preset ...]\n"
                "      render the UI offscreen, save a PNG, exit (layout smoke test)\n"
                "  presets live in ~/Library/Application Support/ShaderBallPreview/presets,\n"
                "  next to the app (Presets/) and in the material folder (preset.json)\n");
            return 0;
        }
    }
    install_crash_handler();
    @autoreleasepool {
        [NSApplication sharedApplication];
        [NSApp setActivationPolicy:NSApplicationActivationPolicyRegular];
        AppDelegate* delegate = [[AppDelegate alloc] init];
        [NSApp setDelegate:delegate];
        [NSApp run];
    }
    return 0;
}
