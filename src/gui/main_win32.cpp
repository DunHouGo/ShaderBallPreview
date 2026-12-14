// sbp-gui Windows shim: Win32 + DX12. Mirrors src/gui/main.mm (AppKit + Metal).
// The app has no open/save dialog yet on Windows; the preset / export buttons use
// the preset path (same as "Use folder preset" in main.mm). RenderWorker is
// local to this TU (see main.mm anonymous namespace); not shared headers.

#include <windows.h>
#include <windowsx.h>
#include <d3d12.h>
#include <d3d12sdklayers.h>
#include <dxgi1_4.h>
#include <shlobj.h>
#include <shlwapi.h>
#include <shellapi.h>
#include <objbase.h>
#include <dbghelp.h>

#include <algorithm>
#include <atomic>
#include <cctype>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <optional>
#include <queue>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

#include <imgui.h>
#include <backends/imgui_impl_win32.h>
#include <backends/imgui_impl_dx12.h>

// imgui_impl_win32.h intentionally leaves this declaration in a '#if 0' block to
// avoid dragging <windows.h> into the header; the app is expected to declare it.
extern IMGUI_IMPL_API LRESULT ImGui_ImplWin32_WndProcHandler(HWND hWnd, UINT msg, WPARAM wParam,
                                                             LPARAM lParam);

#include "theme.hpp"
#include "language.hpp"

#include <sbp/api.hpp>
#include <sbp/batch/batch.hpp>
#include <sbp/core/log.hpp>
#include <sbp/core/paths.hpp>
#include <sbp/pbr/detector.hpp>
#include <sbp/pbr/material.hpp>
#include <sbp/render/backend.hpp>
#include <sbp/render/output_name.hpp>
#include <sbp/render/preset.hpp>
#include <sbp/render/settings_io.hpp>

namespace fs = std::filesystem;

static std::atomic<ui::Language> g_language{ui::Language::English};
static HWND g_main_window = nullptr;
static std::atomic<bool> g_tearing_down{false};

static std::string g_capture_path;
static int g_capture_frames = 0;
static int g_capture_width = 1440;
static int g_capture_height = 900;
// Client size requested by WM_SIZE; applied by the frame loop, never inside the
// window proc (DXGI may still be presenting the old buffers there).
static UINT g_pending_width = 0;
static UINT g_pending_height = 0;

static bool g_trace = false;
static bool g_initial_checker = true;
// Left gutter for "label + slider + numeric input" rows. Wide enough for the
// four-character Chinese labels without letting the row overflow the pane.
constexpr float kSliderLabelWidth = 96.0f;
static int g_drag_test_frames = 0;
static double g_exit_after = 0.0;
static std::string g_initial_library;
static std::string g_initial_backend;
static std::string g_initial_settings;
static std::string g_initial_preset;
// Test hook: run the drop / "open image" path at startup, so the batch and
// set-selection behaviour can be captured without a human drag.
static std::string g_open_path;
// Test hook: run the batch section at startup and quit when it finishes, so the
// threaded path can be exercised without clicking.
static std::string g_batch_all_dir;
static bool g_batch_exit_when_done = false;
// Set by --batch-all, cleared by the first frame that sees a finished scan.
static bool g_batch_pending = false;
// True once that deferred start actually ran, so --batch-all does not quit
// before its batch has begun.
static bool g_batch_started = false;

const char* L(const char* chinese, const char* english) {
    return g_language.load(std::memory_order_relaxed) == ui::Language::Chinese ? chinese
                                                                               : english;
}

static void update_window_title() {
    if (g_main_window == nullptr) return;
    const bool chinese = g_language.load(std::memory_order_relaxed) == ui::Language::Chinese;
    SetWindowTextW(g_main_window, chinese ? L"ShaderBall Preview — 灯光编辑器"
                                          : L"ShaderBall Preview — Lighting Editor");
}

static void set_language(ui::Language language) {
    g_language.store(language, std::memory_order_relaxed);
    ui::save_language(language);
    update_window_title();
}

// The app speaks UTF-8 (see sbp/core/paths.hpp). std::filesystem::path's narrow
// constructor decodes in the ANSI code page instead, which turns a CJK folder
// into "???" and makes every exists() below return false.
static fs::path fs_path(const std::string& utf8) { return sbp::path_from_utf8(utf8); }

static float srgb_to_linear(float c) {
    return c <= 0.04045f ? c / 12.92f : std::pow((c + 0.055f) / 1.055f, 2.4f);
}

static float linear_to_srgb(float c) {
    if (c <= 0.0f) return 0.0f;
    if (c >= 1.0f) return 1.0f;
    return c <= 0.0031308f ? 12.92f * c : 1.055f * std::pow(c, 1.0f / 2.4f) - 0.055f;
}

using sbp::executable_directory;

static std::string material_key(const sbp::MaterialSet& material, const std::string& envmap) {
    std::string key = material.id;
    key += '|';
    key += envmap;
    for (const auto& map : material.maps) {
        key += '|';
        key += std::to_string(static_cast<int>(map.role));
        key += '=';
        key += map.relative_path;
        if (map.channel_mask != 0xF) {
            key += '@';
            key += std::to_string(map.channel_mask);
        }
    }
    return key;
}

// ---------------------------------------------------------------------------
// RenderWorker (from main.mm anonymous namespace, keep behaviour identical)
// ---------------------------------------------------------------------------

namespace {

struct RenderJob {
    sbp::MaterialSet material;
    sbp::RenderSettings settings;
    bool draft = false;
    std::string prepare_key;
    std::string backend_name = "d3d12";
    std::string export_path;
    std::uint64_t submitted = 0;
    std::uint64_t id = 0;
};

struct RenderFrame {
    sbp::ImageBuffer image;
    sbp::RenderStats stats;
    double queue_ms = 0.0;
    double wall_ms = 0.0;
    double latency_ms = 0.0;
    double init_ms = 0.0;      // backend creation (device + shader compile when uncached)
    double prepare_ms = 0.0;   // material texture upload / env map load
    std::string error;
    std::string export_message;
    bool ok = false;
    bool draft = false;
    std::uint64_t id = 0;
};

class RenderWorker {
  public:
    RenderWorker() = default;
    ~RenderWorker() { stop(); }

    void start() {
        if (thread_.joinable()) return;
        running_ = true;
        thread_ = std::thread([this] { run(); });
    }

    void stop() {
        {
            std::lock_guard<std::mutex> lock(mutex_);
            running_ = false;
        }
        cv_.notify_all();
        if (thread_.joinable()) thread_.join();
        release_backend();
    }

    void submit(RenderJob job) {
        {
            std::lock_guard<std::mutex> lock(mutex_);
            job.submitted = static_cast<std::uint64_t>(now_ms());
            job.id = ++next_id_;
            latest_id_ = job.id;
            if (job.export_path.empty()) {
                // A newer preview supersedes queued previews. Replaying every
                // slider tick would leave the view seconds behind the pointer;
                // export jobs are never dropped.
                std::queue<RenderJob> kept;
                while (!jobs_.empty()) {
                    if (!jobs_.front().export_path.empty()) kept.push(std::move(jobs_.front()));
                    jobs_.pop();
                }
                jobs_.swap(kept);
            }
            jobs_.push(std::move(job));
        }
        cv_.notify_one();
    }

    bool poll(RenderFrame& frame) {
        std::lock_guard<std::mutex> lock(mutex_);
        if (frames_.empty()) return false;
        frame = std::move(frames_.front());
        frames_.pop();
        return true;
    }

    bool busy() const {
        std::lock_guard<std::mutex> lock(mutex_);
        return !jobs_.empty() || busy_;
    }

    std::uint64_t latest_id() const {
        std::lock_guard<std::mutex> lock(mutex_);
        return latest_id_;
    }

    int queued() const {
        std::lock_guard<std::mutex> lock(mutex_);
        return static_cast<int>(jobs_.size());
    }

  private:
    static double now_ms() {
        return std::chrono::duration<double, std::milli>(
                   std::chrono::steady_clock::now().time_since_epoch())
            .count();
    }

    void release_backend() {
        backend_.reset();
        backend_key_.clear();
    }

    // Returns a prepared backend for this job, rebuilding it only when the
    // backend name or the material/env pair changed. Creating a backend runs
    // D3D12CreateDevice + D3DCompile, so doing it per job made every slider
    // tick pay for a shader compile; keeping it alive is what makes dragging a
    // slider interactive.
    sbp::IRenderBackend* ensure_backend(const RenderJob& job, RenderFrame& frame, bool force) {
        const std::string key = job.backend_name + '\n' + job.prepare_key;
        if (!force && backend_ && backend_key_ == key && !no_cache_) return backend_.get();

        release_backend();
        const double t_create = now_ms();
        sbp::BackendSelection selection;
        selection.preference = {job.backend_name, "cpu"};
        selection.allow_cpu_fallback = true;
        std::string fallback_reason;
        auto created = sbp::create_backend(selection, &fallback_reason);
        frame.init_ms += now_ms() - t_create;
        if (!created.ok()) {
            frame.error = created.error().message;
            return nullptr;
        }
        if (!fallback_reason.empty()) {
            frame.stats.fell_back = true;
            frame.stats.fallback_reason = fallback_reason;
        }
        const double t_prepare = now_ms();
        auto prepared = created.value()->prepare(job.material, job.settings);
        frame.prepare_ms += now_ms() - t_prepare;
        if (!prepared.ok()) {
            frame.error = prepared.error().message;
            return nullptr;
        }
        backend_ = std::move(created.value());
        backend_key_ = key;
        return backend_.get();
    }

    void run() {
        std::unique_lock<std::mutex> lock(mutex_);
        while (running_) {
            cv_.wait(lock, [this] { return !running_ || !jobs_.empty(); });
            if (!running_) break;
            RenderJob job = std::move(jobs_.front());
            jobs_.pop();
            busy_ = true;
            lock.unlock();

            RenderFrame frame;
            frame.id = job.id;
            frame.draft = job.draft;
            frame.stats.backend = job.backend_name;
            const double t_start = now_ms();

            try {
                sbp::IRenderBackend* backend = ensure_backend(job, frame, false);
                std::optional<sbp::Result<sbp::PreviewResult>> result;
                if (backend) result.emplace(backend->render(job.settings));
                if (backend && !result->ok()) {
                    // A dead device (driver reset, VRAM pressure) is recovered
                    // once by rebuilding the backend from scratch.
                    backend = ensure_backend(job, frame, true);
                    if (backend) result.emplace(backend->render(job.settings));
                }
                if (!backend) {
                    // frame.error was set by ensure_backend.
                } else if (!result->ok()) {
                    frame.error = result->error().message;
                } else {
                    frame.image = result->value().image;
                    frame.stats = result->value().stats;
                    frame.ok = true;
                    if (!job.export_path.empty()) {
                        auto saved = sbp::write_image(frame.image, job.export_path);
                        if (saved.ok() && saved.value()) {
                            frame.export_message =
                                std::string(L("已导出: ", "Exported: ")) + job.export_path;
                        } else {
                            frame.export_message =
                                std::string(L("导出失败: ", "Export failed: ")) +
                                (saved.ok() ? std::string("unknown") : saved.error().message);
                        }
                    }
                }
            } catch (const std::exception& e) {
                frame.error = e.what();
            } catch (...) {
                frame.error = L("未知错误。", "Unknown error.");
            }

            frame.wall_ms = now_ms() - t_start;
            frame.queue_ms = t_start - static_cast<double>(job.submitted);
            frame.latency_ms = now_ms() - static_cast<double>(job.submitted);

            lock.lock();
            frames_.push(std::move(frame));
            busy_ = false;
        }
    }

    mutable std::mutex mutex_;
    std::condition_variable cv_;
    std::queue<RenderJob> jobs_;
    std::queue<RenderFrame> frames_;
    std::thread thread_;
    bool running_ = false;
    bool busy_ = false;
    std::uint64_t next_id_ = 0;
    std::uint64_t latest_id_ = 0;
    // Worker-thread-only: the live backend and the key it was prepared for.
    // SBP_NO_BACKEND_CACHE=1 restores the old rebuild-per-job behaviour so the
    // cost of prepare() can be measured against it.
    bool no_cache_ = std::getenv("SBP_NO_BACKEND_CACHE") != nullptr;
    std::unique_ptr<sbp::IRenderBackend> backend_;
    std::string backend_key_;
};

}  // namespace

// ---------------------------------------------------------------------------
// D3D12 context (moved before upload_frame which needs it)
// ---------------------------------------------------------------------------

struct D3D12Context {
    ID3D12Device* device = nullptr;
    ID3D12CommandQueue* queue = nullptr;
    ID3D12CommandAllocator* allocator = nullptr;
    ID3D12GraphicsCommandList* cmdlist = nullptr;
    IDXGISwapChain3* swapchain = nullptr;
    ID3D12DescriptorHeap* rtv_heap = nullptr;
    ID3D12DescriptorHeap* srv_heap = nullptr;
    ID3D12Resource* backbuffers[2] = {};
    D3D12_CPU_DESCRIPTOR_HANDLE rtv_cpu[2] = {};
    D3D12_CPU_DESCRIPTOR_HANDLE srv_cpu{};
    D3D12_GPU_DESCRIPTOR_HANDLE srv_gpu{};
    ID3D12Fence* fence = nullptr;
    UINT64 fence_value = 0;
    HANDLE fence_event = nullptr;
    int frame_index = 0;
    UINT srv_size = 0;
    UINT width = 0;
    UINT height = 0;
};

static D3D12Context g_d3d;

// Diagnostic mirrors of the preview texture, maintained by upload_frame so the
// capture path can report what the last drawn UI actually had.
static ID3D12Resource* g_preview_texture = nullptr;
static int g_preview_width = 0;
static int g_preview_height = 0;
// ImGui's DX12 backend resolves ImTextureID as a shader-visible GPU descriptor
// handle, so the preview needs a real SRV (slot 1; slot 0 is the font atlas).
static ImTextureID g_preview_tex_id = 0;

static void wait_gpu();

static void d3d12_queue_copy(ID3D12Resource* dst, ID3D12Resource* src, UINT64 row_pitch, int width,
                             int height) {
    if (!g_d3d.cmdlist) return;
    // Resetting an allocator whose command list the GPU is still executing is
    // undefined behaviour and shows up as DXGI_ERROR_DEVICE_REMOVED, so drain
    // the queue before touching the shared allocator/command list.
    wait_gpu();
    g_d3d.cmdlist->Reset(g_d3d.allocator, nullptr);
    D3D12_TEXTURE_COPY_LOCATION dst_loc = {};
    dst_loc.pResource = dst;
    dst_loc.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
    dst_loc.SubresourceIndex = 0;
    D3D12_TEXTURE_COPY_LOCATION src_loc = {};
    src_loc.pResource = src;
    src_loc.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
    src_loc.PlacedFootprint.Footprint.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    src_loc.PlacedFootprint.Footprint.Width = width;
    src_loc.PlacedFootprint.Footprint.Height = height;
    src_loc.PlacedFootprint.Footprint.Depth = 1;
    src_loc.PlacedFootprint.Footprint.RowPitch = static_cast<UINT>(row_pitch);
    g_d3d.cmdlist->CopyTextureRegion(&dst_loc, 0, 0, 0, &src_loc, nullptr);

    // The texture is bound as an SRV right after this, so it must leave
    // COPY_DEST in the same submission; reading a COPY_DEST resource faults.
    D3D12_RESOURCE_BARRIER barrier = {};
    barrier.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
    barrier.Transition.pResource = dst;
    barrier.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
    barrier.Transition.StateBefore = D3D12_RESOURCE_STATE_COPY_DEST;
    barrier.Transition.StateAfter = D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE;
    g_d3d.cmdlist->ResourceBarrier(1, &barrier);
    g_d3d.cmdlist->Close();
    ID3D12CommandList* lists[] = {g_d3d.cmdlist};
    g_d3d.queue->ExecuteCommandLists(1, lists);
    g_d3d.queue->Signal(g_d3d.fence, ++g_d3d.fence_value);
}

static void wait_gpu() {
    g_d3d.queue->Signal(g_d3d.fence, ++g_d3d.fence_value);
    g_d3d.fence->SetEventOnCompletion(g_d3d.fence_value, g_d3d.fence_event);
    WaitForSingleObject(g_d3d.fence_event, INFINITE);
}

// ---------------------------------------------------------------------------
// AppState (from main.mm)
// ---------------------------------------------------------------------------

namespace {

struct AppState {
    sbp::RenderSettings settings;
    sbp::RenderSettings last_seen;
    std::vector<sbp::MaterialSet> sets;
    int set_index = -1;
    sbp::MaterialSet material;
    bool has_material = false;

    std::string library_path = "examples/plank_flooring_04";
    char path_buffer[1024] = {};
    std::string scan_status;
    std::string map_summary;
    std::vector<std::string> warnings;
    bool show_bindings = false;

    int backend_index = 0;  // 0 = d3d12, 1 = cpu
    const char* backends[2] = {"d3d12", "cpu"};

    RenderWorker worker;
    ID3D12Resource* texture = nullptr;
    int texture_width = 0;
    int texture_height = 0;
    // Upload staging is reused across frames; allocating a fresh committed
    // buffer per preview frame cost several MB of alloc/free churn.
    ID3D12Resource* upload = nullptr;
    UINT64 upload_size = 0;
    bool show_checker = true;

    std::uint64_t shown_frame_id = 0;
    bool have_image = false;
    bool shown_draft = false;
    sbp::RenderStats stats;
    double last_wall_ms = 0.0;
    double last_init_ms = 0.0;
    double last_prepare_ms = 0.0;
    std::string render_error;
    std::string export_message;

    // Batch render: every detected set in the library, one output each. The
    // engine already owns the worker pool (sbp::run_batch); the editor only
    // supplies the spec and mirrors progress.
    char batch_dir[1024] = {};
    int batch_format_index = 0;
    std::atomic<bool> batch_running{false};
    std::atomic<bool> batch_cancel{false};
    std::atomic<std::size_t> batch_done{0};
    std::size_t batch_total = 0;
    std::mutex batch_mutex;
    std::string batch_message;
    std::thread batch_thread;
    // Naming and placement are edited here and shared by the batch run and the
    // single-set export, so "what a batch would write" is always visible.
    char batch_pattern[128] = "{set_name}_preview{ext}";
    int batch_location_index = 0;  // 0 = one output folder, 1 = beside each set

    // Library scan: a few thousand sets take seconds, and the detector reports
    // every candidate file, so the walk runs on a worker and the bar tracks it.
    std::atomic<bool> scan_running{false};
    std::atomic<bool> scan_cancel{false};
    std::atomic<std::size_t> scan_files_seen{0};
    std::mutex scan_mutex;
    sbp::DetectReport scan_result;      // published by the worker, taken by the UI
    bool scan_result_ready = false;
    std::string scan_note;              // sidecar count / failure text
    std::string scan_focus_file;        // texture that was opened, if any
    std::string scan_path;              // folder the worker is walking
    std::thread scan_thread;
    // Sniffing never writes: a sidecar is only worth stating once the user has
    // confirmed the sets are grouped correctly.
    bool scan_write_sidecars = false;
    char set_filter[96] = {};
    // A scan requested while another one is walking: started by reap_scan.
    std::string scan_next_path;
    std::string scan_next_focus;
    bool scan_next_has_focus = false;
    bool scan_next_pending = false;
    // Filtered row indices, rebuilt only when the query or the set count moves:
    // a library of a few thousand sets cannot be filtered per frame.
    std::vector<int> filtered_sets;
    std::string filtered_query;
    std::size_t filtered_total = 0;

    std::uint64_t next_job_id = 1;
    bool dirty = true;
    bool force_render = false;
    bool last_was_draft = false;
    double last_change = 0.0;
    double last_submit = 0.0;
    std::uint64_t latest_id = 0;

    std::string envmap_directory;
    std::vector<std::string> envmap_files;

    std::string presets_directory;              // user scope, where Save writes
    std::vector<sbp::PresetInfo> preset_entries;
    int preset_index = -1;
    char preset_name[96] = "studio";
    char preset_description[192] = {};
    std::string preset_status;
    std::string preset_loaded_path;
    sbp::RenderSettings preset_snapshot;
    std::string preset_pending_name;
    bool preset_confirm_overwrite = false;
    bool preset_confirm_delete = false;
    bool preset_refresh_pending = false;
    bool preset_auto_folder = true;
    bool show_help = false;
};

static void clear_language_specific_status(AppState& state) {
    state.scan_status.clear();
    state.export_message.clear();
    state.preset_status.clear();
    std::lock_guard lock(state.batch_mutex);
    state.batch_message.clear();
}

static void select_language(AppState& state, ui::Language language) {
    if (g_language.load(std::memory_order_relaxed) == language) return;
    set_language(language);
    clear_language_specific_status(state);
}

}  // namespace

// ---------------------------------------------------------------------------
// Platform helpers (Windows counterparts of main.mm macOS helpers)
// ---------------------------------------------------------------------------

static std::string resolve_default_library() {
    const fs::path exe = fs_path(executable_directory());
    if (exe.empty()) return {};
    const fs::path candidate = exe / "examples" / "plank_flooring_04";
    std::error_code ec;
    if (fs::exists(candidate, ec)) return sbp::path_utf8(candidate);
    return {};
}

static std::string envmap_directory() {
    const fs::path exe = fs_path(executable_directory());
    if (exe.empty()) return {};
    const fs::path candidate = exe / "assets" / "envmaps";
    std::error_code ec;
    if (fs::is_directory(candidate, ec)) return sbp::path_utf8(candidate);
    const auto checkout = fs::current_path(ec) / "assets" / "envmaps";
    return fs::is_directory(checkout, ec) ? sbp::path_utf8(checkout) : std::string{};
}

static void collect_envmaps(AppState& state) {
    state.envmap_directory = envmap_directory();
    state.envmap_files.clear();
    if (state.envmap_directory.empty()) return;
    std::error_code ec;
    for (const auto& entry : fs::directory_iterator(fs_path(state.envmap_directory), ec)) {
        if (!entry.is_regular_file(ec)) continue;
        std::string lower = sbp::path_utf8(entry.path().extension());
        std::transform(lower.begin(), lower.end(), lower.begin(),
                       [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
        if (lower == ".hdr" || lower == ".exr") {
            state.envmap_files.push_back(sbp::path_utf8(entry.path()));
        }
    }
    std::sort(state.envmap_files.begin(), state.envmap_files.end());
}

static bool system_is_dark() {
    HKEY key = nullptr;
    if (RegOpenKeyExW(HKEY_CURRENT_USER,
                      L"Software\\Microsoft\\Windows\\CurrentVersion\\Themes\\Personalize", 0,
                      KEY_READ, &key) != ERROR_SUCCESS) {
        return true;
    }
    DWORD value = 1;
    DWORD size = sizeof(value);
    DWORD type = 0;
    const LSTATUS rc =
        RegQueryValueExW(key, L"AppsUseLightTheme", nullptr, &type, reinterpret_cast<LPBYTE>(&value), &size);
    RegCloseKey(key);
    if (rc != ERROR_SUCCESS || type != REG_DWORD) return true;
    return value == 0;
}

static void sync_theme() {
    const char* raw = std::getenv("SBP_UI_THEME");
    bool dark = system_is_dark();
    if (raw) {
        const std::string value = raw;
        if (value == "light") dark = false;
        else if (value == "dark") dark = true;
    }
    ui::apply_style(dark);
}

static void load_fonts() {
    ImGuiIO& io = ImGui::GetIO();
    io.Fonts->Clear();

    const float size = 16.0f;
    ImVector<ImWchar> ranges;
    ranges.push_back(0x0020);
    ranges.push_back(0x00FF);
    ranges.push_back(0x2000);
    ranges.push_back(0x206F);
    ranges.push_back(0x3000);
    ranges.push_back(0x30FF);
    ranges.push_back(0x4E00);
    ranges.push_back(0x9FFF);
    ranges.push_back(0xFF00);
    ranges.push_back(0xFFEF);
    ranges.push_back(0);

    struct FontCandidate {
        const char* path;
    };
    static const FontCandidate kWindowsFonts[] = {
        {"C:\\Windows\\Fonts\\msyh.ttc"},
        {"C:\\Windows\\Fonts\\msyhbd.ttc"},
        {"C:\\Windows\\Fonts\\simhei.ttf"},
        {"C:\\Windows\\Fonts\\simsun.ttc"},
        {"C:\\Windows\\Fonts\\arial.ttf"},
    };

    for (const auto& candidate : kWindowsFonts) {
        if (GetFileAttributesA(candidate.path) == INVALID_FILE_ATTRIBUTES) continue;
        ImFontConfig config;
        config.OversampleH = 2;
        config.OversampleV = 2;
        config.PixelSnapH = true;
        io.Fonts->AddFontFromFileTTF(candidate.path, size, &config, ranges.Data);
        break;
    }
    if (io.Fonts->Fonts.empty()) {
        io.Fonts->AddFontDefault();
    }
    io.Fonts->Build();
}

// ---------------------------------------------------------------------------
// State helpers (from main.mm)
// ---------------------------------------------------------------------------

static AppState& app() {
    static AppState state;
    return state;
}

static const char* scope_label(sbp::PresetScope scope) {
    switch (scope) {
        case sbp::PresetScope::Bundled:
            return L("内置", "bundled");
        case sbp::PresetScope::MaterialFolder:
            return L("材质目录", "folder");
        default:
            return L("用户", "user");
    }
}

static bool same_file(const std::string& a, const std::string& b) {
    if (a.empty() || b.empty()) return false;
    return fs_path(a).lexically_normal() == fs_path(b).lexically_normal();
}

static void refresh_presets(AppState& state) {
    const std::string keep_path = state.preset_loaded_path;
    std::string keep_name;
    if (state.preset_index >= 0 &&
        state.preset_index < static_cast<int>(state.preset_entries.size())) {
        keep_name = state.preset_entries[static_cast<std::size_t>(state.preset_index)].name;
    }

    std::vector<std::string> material_dirs;
    if (state.has_material) material_dirs.push_back(state.material.source_dir);
    material_dirs.push_back(state.path_buffer);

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
        std::fprintf(stderr, "[presets] %zu entries, index=%d, keep=%s\n",
                     state.preset_entries.size(), state.preset_index, keep_path.c_str());
        for (const auto& info : state.preset_entries) {
            std::fprintf(stderr, "[presets]   %s  %s\n", info.name.c_str(), info.path.c_str());
        }
    }
}

static std::string folder_preset_file(const std::string& directory) {
    const fs::path candidate = fs_path(directory) / "preset.json";
    std::error_code ec;
    if (fs::exists(candidate, ec)) return sbp::path_utf8(candidate);
    return {};
}

static std::string resolve_environment_path(AppState& state, const std::string& preset_path) {
    if (!state.has_material) return {};
    std::error_code ec;
    for (const auto& candidate : {state.material.source_dir + "/",
                                  state.material.source_dir + "/textures/"}) {
        const std::string full = candidate + sbp::path_utf8(fs_path(preset_path).filename());
        if (fs::exists(fs_path(full), ec)) return full;
    }
    return {};
}

static void apply_preset_document(AppState& state, const sbp::PresetDocument& document,
                                  const std::string& path) {
    state.settings = document.settings;
    std::snprintf(state.preset_name, sizeof(state.preset_name), "%s", document.name.c_str());
    std::snprintf(state.preset_description, sizeof(state.preset_description), "%s",
                  document.description.c_str());
    const std::string note = resolve_environment_path(state, path);
    state.preset_snapshot = state.settings;
    state.preset_loaded_path = path;
    state.preset_refresh_pending = true;
    state.preset_confirm_overwrite = false;
    state.preset_confirm_delete = false;
    state.dirty = true;
    state.force_render = true;
    state.preset_status = std::string(L("已应用: ", "Applied: ")) + document.name;
    if (!note.empty()) state.preset_status += "  ·  " + note;
}

static void apply_preset_file(AppState& state, const std::string& path) {
    auto loaded = sbp::load_preset_file(path);
    if (!loaded.ok()) {
        state.preset_status = loaded.error().message;
        return;
    }
    apply_preset_document(state, loaded.value(), path);
}

static void select_set(AppState& state, int index) {
    if (index < 0 || index >= static_cast<int>(state.sets.size())) return;
    state.set_index = index;
    state.material = state.sets[static_cast<std::size_t>(index)];
    state.has_material = true;

    std::string summary;
    for (const auto& map : state.material.maps) {
        if (!summary.empty()) summary += " · ";
        summary += sbp::to_string(map.role);
    }
    state.map_summary = summary;
    state.warnings = state.material.warnings;
    state.dirty = true;
    state.force_render = true;

    if (g_trace) {
        std::fprintf(stderr, "[select_set] %s (%s)\n", state.material.id.c_str(),
                     state.material.source_dir.c_str());
    }
    refresh_presets(state);
}

// Index of the set whose maps contain `file`, or -1. Matching the stored map
// path (not the file name) is what makes "open this texture" land on the right
// set when one folder holds several.
static int set_containing_file(const std::vector<sbp::MaterialSet>& sets,
                               const std::string& file) {
    std::error_code ec;
    fs::path target = fs::weakly_canonical(fs_path(file), ec);
    if (ec) target = fs_path(file);
    int best = -1;
    std::size_t best_hits = 0;
    for (int i = 0; i < static_cast<int>(sets.size()); ++i) {
        std::size_t hits = 0;
        for (const auto& map : sets[static_cast<std::size_t>(i)].maps) {
            std::error_code map_ec;
            fs::path candidate = fs::weakly_canonical(fs_path(map.path), map_ec);
            if (map_ec) candidate = fs_path(map.path);
            if (candidate == target) ++hits;
        }
        if (hits > best_hits) {
            best_hits = hits;
            best = i;
        }
    }
    return best;
}

// Applies a finished scan to the UI. Kept separate from the walk so the worker
// thread never touches ImGui or the selection state.
static void apply_scan_result(AppState& state, sbp::DetectReport report, const std::string& note) {
    // A replacement library may have the same size but different matching rows.
    state.filtered_sets.clear();
    state.filtered_total = 0;
    if (report.sets.empty()) {
        state.sets.clear();
        state.set_index = -1;
        state.has_material = false;
        state.scan_status =
            note.empty() ? std::string(L("没有识别到材质套图", "No material sets detected")) : note;
        return;
    }

    state.sets = std::move(report.sets);
    if (g_trace) {
        std::fprintf(stderr, "[scan] %zu set(s) from %s (%.0f ms, %zu files)\n", state.sets.size(),
                     state.scan_path.c_str(), report.stats.elapsed_ms, report.stats.files_scanned);
    }
    char buffer[192];
    std::snprintf(buffer, sizeof(buffer), "%zu %s (%.0f ms, %zu %s)", state.sets.size(),
                  L("套", "set(s)"), report.stats.elapsed_ms, report.stats.files_scanned,
                  L("个文件", "files"));
    state.scan_status = buffer;
    if (!note.empty()) state.scan_status += std::string(L("；", "; ")) + note;

    state.library_path = state.scan_path;
    std::snprintf(state.path_buffer, sizeof(state.path_buffer), "%s", state.scan_path.c_str());
    if (state.batch_dir[0] == '\0') {
        std::snprintf(state.batch_dir, sizeof(state.batch_dir), "%s", state.scan_path.c_str());
    }

    // A texture opened directly selects the set that owns it; otherwise keep the
    // current selection when it still exists.
    int chosen = -1;
    if (!state.scan_focus_file.empty()) {
        chosen = set_containing_file(state.sets, state.scan_focus_file);
        if (chosen < 0) {
            state.scan_status +=
                std::string(L("；未找到包含该图片的套图", "; no set contains that image"));
        }
    }
    if (chosen < 0) chosen = state.set_index;
    if (chosen < 0 || chosen >= static_cast<int>(state.sets.size())) chosen = 0;
    select_set(state, chosen);

    if (state.preset_auto_folder) {
        const std::string candidate = folder_preset_file(state.scan_path);
        if (!candidate.empty()) {
            apply_preset_file(state, candidate);
            state.preset_status = std::string(L("已识别同目录预设: ", "Folder preset applied: ")) +
                                  sbp::path_utf8(fs_path(candidate).filename());
        }
    }
}

// Hands a finished scan back to the UI thread. Called once per frame so the
// worker's result is picked up on the next frame after it stops.
static void start_scan(AppState& state, const std::string& path, const std::string* focus_file);

// Starts the scan that was queued while another one was walking, if any.
static void start_pending_scan(AppState& state) {
    if (!state.scan_next_pending) return;
    state.scan_next_pending = false;
    std::string path = std::move(state.scan_next_path);
    std::string focus = std::move(state.scan_next_focus);
    const bool has_focus = state.scan_next_has_focus;
    state.scan_next_path.clear();
    state.scan_next_focus.clear();
    state.scan_next_has_focus = false;
    start_scan(state, path, has_focus ? &focus : nullptr);
}

static void reap_scan(AppState& state) {
    if (state.scan_running.load(std::memory_order_relaxed)) return;
    if (!state.scan_thread.joinable()) {
        start_pending_scan(state);
        return;
    }
    state.scan_thread.join();

    sbp::DetectReport result;
    std::string note;
    bool ready = false;
    {
        std::lock_guard<std::mutex> lock(state.scan_mutex);
        result = std::move(state.scan_result);
        note = state.scan_note;
        ready = state.scan_result_ready;
        state.scan_result = {};
        state.scan_result_ready = false;
        state.scan_note.clear();
    }
    if (!ready) {
        if (!note.empty()) state.scan_status = note;
    } else {
        apply_scan_result(state, std::move(result), note);
    }
    start_pending_scan(state);
}

// `focus_file` is set when the user opened a texture rather than a folder: the
// containing folder is scanned, then the set that owns that texture is selected.
// The walk itself happens on a worker thread — a library of a few thousand sets
// takes seconds, and doing that inline froze the window.
static void start_scan(AppState& state, const std::string& path, const std::string* focus_file) {
    if (state.scan_thread.joinable()) {
        // Keep only the newest request, even after the worker finishes but
        // before reap_scan consumes its result and starts the queued scan.
        state.scan_next_path = path;
        state.scan_next_focus = focus_file ? *focus_file : std::string();
        state.scan_next_has_focus = focus_file != nullptr;
        state.scan_next_pending = true;
        return;
    }
    state.scan_status.clear();
    if (path.empty()) {
        state.scan_status = L("请先填写目录", "Folder is empty");
        return;
    }

    std::error_code ec;
    if (!fs::exists(fs_path(path), ec)) {
        state.scan_status = L("目录不存在: ", "Folder not found: ") + path;
        return;
    }

    state.scan_cancel.store(false, std::memory_order_relaxed);
    state.scan_files_seen.store(0, std::memory_order_relaxed);
    state.scan_path = path;
    state.scan_focus_file = focus_file ? *focus_file : std::string();
    {
        std::lock_guard<std::mutex> lock(state.scan_mutex);
        state.scan_result = {};
        state.scan_result_ready = false;
        state.scan_note.clear();
    }

    const bool write_sidecars = state.scan_write_sidecars;
    state.scan_running.store(true, std::memory_order_relaxed);
    state.scan_thread = std::thread([&state, path, write_sidecars]() {
        sbp::DetectOptions options;
        // Sniffing must leave the library untouched: reading a stale sidecar would
        // hide a grouping the user is about to correct, and writing one would
        // state a result before it has been confirmed.
        options.cache = sbp::CachePolicy::Disabled;
        options.on_file = [&state](std::size_t seen) {
            state.scan_files_seen.store(seen, std::memory_order_relaxed);
        };
        options.should_stop = [&state]() {
            return state.scan_cancel.load(std::memory_order_relaxed);
        };

        auto report = sbp::detect_folder(path, options);
        sbp::DetectReport result;
        std::string note;
        bool ready = false;
        if (!report.ok()) {
            if (report.error().code == sbp::ErrorCode::Cancelled) {
                char buffer[128];
                std::snprintf(buffer, sizeof(buffer), L("已取消（扫描了 %zu 个文件）",
                                                       "Cancelled after %zu file(s)"),
                              state.scan_files_seen.load(std::memory_order_relaxed));
                note = buffer;
            } else {
                note = std::string(L("识别失败: ", "Detection failed: ")) +
                       report.error().message;
            }
        } else {
            result = std::move(report.value());
            ready = true;
            if (write_sidecars && !result.sets.empty()) {
                std::size_t written = 0;
                for (const auto& set : result.sets) {
                    if (state.scan_cancel.load(std::memory_order_relaxed)) break;
                    if (sbp::write_sidecar(set).ok()) ++written;
                }
                char buffer[96];
                std::snprintf(buffer, sizeof(buffer), L("已写入 %zu 个 sidecar",
                                                        "wrote %zu sidecar(s)"),
                              written);
                note = buffer;
            }
        }
        {
            std::lock_guard<std::mutex> lock(state.scan_mutex);
            state.scan_result = std::move(result);
            state.scan_result_ready = ready;
            state.scan_note = std::move(note);
        }
        state.scan_running.store(false, std::memory_order_relaxed);
    });
}

// Scan whatever the folder box currently holds (boot, 扫描 button).
static void scan_library(AppState& state) {
    std::string path = state.path_buffer;
    if (path.empty()) path = state.library_path;
    start_scan(state, path, nullptr);
}

static void submit_render(AppState& state, bool draft, std::string export_path = {}) {
    // The batch pool saturates the CPU; queueing interactive jobs on top would
    // only starve the preview.
    if (state.batch_running.load(std::memory_order_relaxed)) {
        state.export_message = L("批量渲染进行中", "Batch render in progress");
        return;
    }
    if (!state.has_material) return;

    RenderJob job;
    job.material = state.material;
    job.settings = state.settings;
    job.draft = draft;
    job.backend_name = state.backends[state.backend_index];
    job.export_path = std::move(export_path);
    job.prepare_key = material_key(state.material, state.settings.lighting.envmap_path);

    if (draft) {
        const int scale = std::max<int>(job.settings.width, job.settings.height);
        if (scale > 0 && scale != 512) {
            job.settings.width = std::max<std::uint32_t>(64, job.settings.width * 512 / scale);
            job.settings.height = std::max<std::uint32_t>(64, job.settings.height * 512 / scale);
        }
        job.settings.spp = std::min<int>(job.settings.spp, 2);
    }

    state.latest_id = state.next_job_id;
    job.id = state.next_job_id++;
    state.last_submit = ImGui::GetTime();
    state.worker.submit(std::move(job));
}

static void upload_frame(AppState& state, const sbp::ImageBuffer& image) {
    if (!g_d3d.device) return;
    // Replacing the preview texture may release one the last frame's draw still
    // references, so let the queue drain first.
    wait_gpu();
    if (!state.texture || state.texture_width != static_cast<int>(image.width) ||
        state.texture_height != static_cast<int>(image.height)) {
        if (state.texture) {
            state.texture->Release();
            state.texture = nullptr;
        }
        D3D12_RESOURCE_DESC desc = {};
        desc.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
        desc.Width = image.width;
        desc.Height = image.height;
        desc.DepthOrArraySize = 1;
        desc.MipLevels = 1;
        desc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
        desc.SampleDesc.Count = 1;
        desc.Layout = D3D12_TEXTURE_LAYOUT_UNKNOWN;
        desc.Flags = D3D12_RESOURCE_FLAG_NONE;

        const D3D12_HEAP_PROPERTIES heap = {D3D12_HEAP_TYPE_DEFAULT, D3D12_CPU_PAGE_PROPERTY_UNKNOWN,
                                            D3D12_MEMORY_POOL_UNKNOWN, 0, 0};
        if (FAILED(g_d3d.device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &desc,
                                                         D3D12_RESOURCE_STATE_COPY_DEST, nullptr,
                                                         IID_PPV_ARGS(&state.texture)))) {
            return;
        }
        state.texture_width = static_cast<int>(image.width);
        state.texture_height = static_cast<int>(image.height);
    }

    ID3D12Resource* upload = state.upload;
    const UINT64 row_pitch = (image.width * 4 + 255) & ~255u;
    const UINT64 total = row_pitch * image.height;
    if (!upload || state.upload_size != total) {
        // Wait before dropping the old staging buffer: the previous copy may
        // still be reading it.
        wait_gpu();
        if (upload) {
            upload->Release();
            state.upload = nullptr;
            state.upload_size = 0;
        }
        D3D12_HEAP_PROPERTIES heap = {D3D12_HEAP_TYPE_UPLOAD, D3D12_CPU_PAGE_PROPERTY_UNKNOWN,
                                      D3D12_MEMORY_POOL_UNKNOWN, 0, 0};
        D3D12_RESOURCE_DESC desc = {};
        desc.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
        desc.Width = total;
        desc.Height = 1;
        desc.DepthOrArraySize = 1;
        desc.MipLevels = 1;
        desc.Format = DXGI_FORMAT_UNKNOWN;
        desc.SampleDesc.Count = 1;
        desc.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;

        if (FAILED(g_d3d.device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &desc,
                                                         D3D12_RESOURCE_STATE_GENERIC_READ, nullptr,
                                                         IID_PPV_ARGS(&state.upload)))) {
            state.upload = nullptr;
            state.upload_size = 0;
            return;
        }
        state.upload_size = total;
        upload = state.upload;
    } else {
        // Same size: the previous copy must finish before the CPU overwrites it.
        wait_gpu();
    }

    void* mapped = nullptr;
    if (SUCCEEDED(upload->Map(0, nullptr, &mapped))) {
        for (int y = 0; y < static_cast<int>(image.height); ++y) {
            std::memcpy(static_cast<char*>(mapped) + y * row_pitch,
                        image.pixels.data() + static_cast<std::size_t>(y) * image.width * 4,
                        image.width * 4);
        }
        upload->Unmap(0, nullptr);
    }

    d3d12_queue_copy(state.texture, upload, row_pitch, static_cast<int>(image.width),
                     static_cast<int>(image.height));
    g_preview_texture = state.texture;
    g_preview_width = static_cast<int>(image.width);
    g_preview_height = static_cast<int>(image.height);
    {
        D3D12_SHADER_RESOURCE_VIEW_DESC srv = {};
        srv.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
        srv.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
        srv.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
        srv.Texture2D.MipLevels = 1;
        D3D12_CPU_DESCRIPTOR_HANDLE cpu = g_d3d.srv_cpu;
        cpu.ptr += g_d3d.srv_size;
        g_d3d.device->CreateShaderResourceView(state.texture, &srv, cpu);
        D3D12_GPU_DESCRIPTOR_HANDLE gpu = g_d3d.srv_gpu;
        gpu.ptr += g_d3d.srv_size;
        g_preview_tex_id = static_cast<ImTextureID>(gpu.ptr);
    }
    if (g_trace) {
        static int up_dbg = 0;
        if (up_dbg < 3) {
            std::fprintf(stderr, "[upload] %ux%u pitch=%llu tex=%p\n", image.width, image.height,
                         static_cast<unsigned long long>(row_pitch), (void*)state.texture);
            ++up_dbg;
        }
    }
    // The GPU is still reading the upload buffer through the copy we just
    // queued, but the buffer is cached on the state, so the next upload waits
    // for it instead of freeing memory the copy is sampling.
}

// ---------------------------------------------------------------------------
// File dialog helpers (Windows IFileDialog)
// ---------------------------------------------------------------------------

static std::string pick_folder() {
    IFileDialog* dialog = nullptr;
    if (FAILED(CoCreateInstance(CLSID_FileOpenDialog, nullptr, CLSCTX_INPROC_SERVER,
                                IID_PPV_ARGS(&dialog)))) {
        return {};
    }
    DWORD options = 0;
    dialog->GetOptions(&options);
    dialog->SetOptions(options | FOS_PICKFOLDERS | FOS_FORCEFILESYSTEM);
    if (dialog->Show(nullptr) == S_OK) {
        IShellItem* item = nullptr;
        if (SUCCEEDED(dialog->GetResult(&item))) {
            PWSTR path = nullptr;
            if (SUCCEEDED(item->GetDisplayName(SIGDN_FILESYSPATH, &path))) {
                char narrow[2048];
                WideCharToMultiByte(CP_UTF8, 0, path, -1, narrow, 2048, nullptr, nullptr);
                CoTaskMemFree(path);
                dialog->Release();
                return narrow;
            }
            item->Release();
        }
    }
    dialog->Release();
    return {};
}

static std::string pick_save_path(const std::string& suggested_name) {
    IFileDialog* dialog = nullptr;
    if (FAILED(CoCreateInstance(CLSID_FileSaveDialog, nullptr, CLSCTX_INPROC_SERVER,
                                IID_PPV_ARGS(&dialog)))) {
        return {};
    }
    std::wstring wide_name(suggested_name.begin(), suggested_name.end());
    dialog->SetFileName(wide_name.c_str());
    if (dialog->Show(nullptr) == S_OK) {
        IShellItem* item = nullptr;
        if (SUCCEEDED(dialog->GetResult(&item))) {
            PWSTR path = nullptr;
            if (SUCCEEDED(item->GetDisplayName(SIGDN_FILESYSPATH, &path))) {
                char narrow[2048];
                WideCharToMultiByte(CP_UTF8, 0, path, -1, narrow, 2048, nullptr, nullptr);
                CoTaskMemFree(path);
                dialog->Release();
                return narrow;
            }
            item->Release();
        }
    }
    dialog->Release();
    return {};
}

static std::string pick_image() {
    IFileDialog* dialog = nullptr;
    if (FAILED(CoCreateInstance(CLSID_FileOpenDialog, nullptr, CLSCTX_INPROC_SERVER,
                                IID_PPV_ARGS(&dialog)))) {
        return {};
    }
    const bool chinese = g_language.load(std::memory_order_relaxed) == ui::Language::Chinese;
    const COMDLG_FILTERSPEC filters[] = {
        {chinese ? L"贴图" : L"Textures",
         L"*.png;*.jpg;*.jpeg;*.tga;*.bmp;*.exr;*.tif;*.tiff;*.webp"},
        {chinese ? L"所有文件" : L"All files", L"*.*"},
    };
    dialog->SetFileTypes(2, filters);
    DWORD options = 0;
    dialog->GetOptions(&options);
    dialog->SetOptions(options | FOS_FILEMUSTEXIST | FOS_FORCEFILESYSTEM);
    if (dialog->Show(nullptr) == S_OK) {
        IShellItem* item = nullptr;
        if (SUCCEEDED(dialog->GetResult(&item))) {
            PWSTR path = nullptr;
            if (SUCCEEDED(item->GetDisplayName(SIGDN_FILESYSPATH, &path))) {
                char narrow[2048];
                WideCharToMultiByte(CP_UTF8, 0, path, -1, narrow, 2048, nullptr, nullptr);
                CoTaskMemFree(path);
                dialog->Release();
                return narrow;
            }
            item->Release();
        }
    }
    dialog->Release();
    return {};
}

// Drop / "open with" entry point: a folder is scanned, a texture opens the set
// that owns it inside its own folder.
static void open_path(AppState& state, const std::string& path) {
    std::error_code ec;
    // A bad --open value must not take the viewer down; report it in the status
    // line instead. (Opening a folder or texture re-runs detection, which can
    // fail on the file system itself.)
    try {
        if (fs::is_directory(fs_path(path), ec)) {
            start_scan(state, path, nullptr);
            return;
        }
        if (fs::is_regular_file(fs_path(path), ec)) {
            std::string folder = sbp::path_utf8(fs_path(path).parent_path());
            if (folder.empty()) folder = path;
            start_scan(state, folder, &path);
            return;
        }
        state.scan_status = std::string(L("无法识别的路径: ", "Unsupported path: ")) + path;
    } catch (const std::exception& e) {
        if (g_trace) std::fprintf(stderr, "[open] threw: %s\n", e.what());
        state.scan_status = std::string(L("打开失败: ", "Open failed: ")) + e.what();
    }
}

// ---------------------------------------------------------------------------
// Slider with input (from main.mm L813-859)
// ---------------------------------------------------------------------------

static bool slider_with_input(const char* label, float* v, float min_v, float max_v, const char* fmt) {
    bool changed = false;
    const ImGuiStyle& style = ImGui::GetStyle();
    ImGui::PushID(label);
    // Label first: drawing it after the slider pushed it past the right edge of
    // the sidebar, where it was clipped away.
    ImGui::AlignTextToFramePadding();
    ImGui::TextUnformatted(label);
    ImGui::SameLine(std::max(kSliderLabelWidth,
                             ImGui::CalcTextSize(label).x + style.ItemInnerSpacing.x));
    ImGui::SetNextItemWidth(-(64.0f + style.ItemInnerSpacing.x));
    changed |= ImGui::SliderFloat("##slider", v, min_v, max_v, fmt);
    ImGui::SameLine();
    ImGui::SetNextItemWidth(60.0f);
    changed |= ImGui::InputFloat("##input", v, 0.0f, 0.0f, fmt);
    ImGui::PopID();
    return changed;
}

static bool slider_with_input(const char* label, int* v, int min_v, int max_v) {
    bool changed = false;
    const ImGuiStyle& style = ImGui::GetStyle();
    ImGui::PushID(label);
    ImGui::AlignTextToFramePadding();
    ImGui::TextUnformatted(label);
    ImGui::SameLine(std::max(kSliderLabelWidth,
                             ImGui::CalcTextSize(label).x + style.ItemInnerSpacing.x));
    ImGui::SetNextItemWidth(-(64.0f + style.ItemInnerSpacing.x));
    changed |= ImGui::SliderInt("##slider", v, min_v, max_v);
    ImGui::SameLine();
    ImGui::SetNextItemWidth(60.0f);
    changed |= ImGui::InputInt("##input", v);
    ImGui::PopID();
    return changed;
}

// ---------------------------------------------------------------------------
// Section header + draw_* panels (from main.mm)
// ---------------------------------------------------------------------------

static bool section_header(const char* label, bool open_by_default = false) {
    ImGuiTreeNodeFlags flags = ImGuiTreeNodeFlags_DefaultOpen;
    if (!open_by_default) flags = ImGuiTreeNodeFlags_None;
    return ImGui::TreeNodeEx(label, flags | ImGuiTreeNodeFlags_Framed | ImGuiTreeNodeFlags_NoAutoOpenOnLog);
}

// ---------------------------------------------------------------------------
// Batch render section: every detected set in the library, one output each
// ---------------------------------------------------------------------------

struct BatchFormatChoice {
    const char* label;
    sbp::OutputFormat format;
};

static const BatchFormatChoice kBatchFormats[] = {
    {"PNG", sbp::OutputFormat::Png},
    {"JPEG", sbp::OutputFormat::Jpeg},
    {"WebP", sbp::OutputFormat::Webp},
    {"EXR", sbp::OutputFormat::Exr},
};
static constexpr int kBatchFormatCount =
    static_cast<int>(sizeof(kBatchFormats) / sizeof(kBatchFormats[0]));

// Joins the batch thread once it has finished; called from the section and at
// shutdown so a half-run batch never outlives the window.
static void reap_batch(AppState& state) {
    if (state.batch_running.load(std::memory_order_relaxed)) return;
    if (state.batch_thread.joinable()) state.batch_thread.join();
}

static void set_batch_message(AppState& state, std::string message) {
    std::lock_guard<std::mutex> lock(state.batch_mutex);
    state.batch_message = std::move(message);
}

// Where a batch run — and the single-set export — would write this set. One
// helper keeps the previewed name and the written name from drifting apart.
static std::string planned_output_path(const AppState& state, const sbp::MaterialSet& material) {
    sbp::OutputNameFields fields;
    fields.set_name = material.name;
    fields.profile_id = material.profile_id;
    fields.width = state.settings.width;
    fields.height = state.settings.height;
    fields.extension =
        std::string(sbp::output_format_extension(kBatchFormats[state.batch_format_index].format));
    std::string file = sbp::format_output_name(state.batch_pattern, fields);
    if (!sbp::path_from_utf8(file).has_extension()) file += fields.extension;

    const bool beside = state.batch_location_index == 1;
    fs::path dir;
    if (beside && !material.source_dir.empty()) {
        dir = fs_path(material.source_dir);
    } else if (state.batch_dir[0] != '\0') {
        dir = fs_path(state.batch_dir);
    } else {
        dir = fs_path(state.library_path);
    }
    if (dir.empty()) return {};
    return sbp::path_utf8(dir / sbp::path_from_utf8(file));
}

static void start_batch(AppState& state) {
    if (state.batch_running.load(std::memory_order_relaxed)) return;
    if (state.sets.empty()) {
        set_batch_message(state, L("没有识别到套图", "No sets detected"));
        return;
    }
    reap_batch(state);

    const bool beside = state.batch_location_index == 1;
    std::string output_dir = state.batch_dir;
    if (output_dir.empty()) output_dir = state.library_path;
    if (!beside && output_dir.empty()) {
        set_batch_message(state, L("请先选择输出目录", "Choose an output folder first"));
        return;
    }

    sbp::BatchSpec spec;
    spec.materials = state.sets;
    spec.settings = state.settings;
    spec.output_dir = output_dir;
    spec.output_beside_material = beside;
    spec.filename_pattern = state.batch_pattern;
    spec.format = kBatchFormats[state.batch_format_index].format;
    spec.skip_existing = true;
    spec.continue_on_error = true;
    spec.backend.preference = {state.backends[state.backend_index]};
    spec.should_stop = [&state] { return state.batch_cancel.load(std::memory_order_relaxed); };

    state.batch_cancel.store(false);
    state.batch_total = spec.materials.size();
    state.batch_done.store(0);
    set_batch_message(state, L("批量渲染中…", "Rendering…"));
    state.batch_running.store(true);

    const std::string target = beside ? std::string(L("各套图目录", "each set folder")) : output_dir;
    state.batch_thread = std::thread([&state, spec, target]() {
        auto report = sbp::run_batch(
            spec, [&state](std::size_t done, std::size_t, const sbp::BatchItemResult&) {
                state.batch_done.store(done, std::memory_order_relaxed);
            });
        std::string message;
        char buffer[192];
        if (!report.ok()) {
            message = std::string(L("批量失败: ", "Batch failed: ")) + report.error().message;
        } else {
            const auto& r = report.value();
            std::snprintf(buffer, sizeof(buffer),
                          L("%zu 成功 / %zu 跳过 / %zu 失败", "%zu ok / %zu skipped / %zu failed"),
                          r.succeeded, r.skipped, r.failed);
            message = std::string(buffer);
            if (r.cancelled > 0) {
                std::snprintf(buffer, sizeof(buffer), L("（其中 %zu 未开始）", " (%zu not started)"),
                              r.cancelled);
                message += buffer;
            }
            message += " -> ";
            message += target;
        }
        {
            std::lock_guard<std::mutex> lock(state.batch_mutex);
            state.batch_message = std::move(message);
        }
        state.batch_running.store(false, std::memory_order_relaxed);
    });
}

static void draw_batch_section(AppState& state) {
    if (!section_header(L("批量渲染###batch", "Batch render###batch"))) return;
    reap_batch(state);

    const bool running = state.batch_running.load(std::memory_order_relaxed);

    // Placement first: it decides whether the folder picker below even matters.
    ImGui::SetNextItemWidth(120.0f);
    const char* locations[2] = {L("集中目录", "One folder"), L("每套同目录", "Beside each set")};
    ImGui::Combo(L("输出位置", "Location"), &state.batch_location_index, locations, 2);

    if (state.batch_location_index == 0) {
        if (ImGui::Button(L("选择输出目录…", "Output folder…"))) {
            const std::string picked = pick_folder();
            if (!picked.empty()) {
                std::snprintf(state.batch_dir, sizeof(state.batch_dir), "%s", picked.c_str());
            }
        }
        if (state.batch_dir[0] != '\0') {
            ImGui::TextWrapped("%s", state.batch_dir);
        } else {
            ImGui::TextDisabled("%s", L("先选择输出目录", "Pick an output folder first"));
        }
    } else {
        ImGui::TextDisabled("%s", L("预览写在每套图自己的目录（.pbr.json 旁）",
                                    "Each preview lands next to its own .pbr.json"));
    }

    ImGui::SetNextItemWidth(96.0f);
    const char* labels[kBatchFormatCount];
    for (int i = 0; i < kBatchFormatCount; ++i) labels[i] = kBatchFormats[i].label;
    ImGui::Combo(L("格式", "Format"), &state.batch_format_index, labels, kBatchFormatCount);

    ImGui::SetNextItemWidth(-1.0f);
    ImGui::InputTextWithHint("##pattern",
                             L("命名：{set_name}_preview{ext}", "Name: {set_name}_preview{ext}"),
                             state.batch_pattern, sizeof(state.batch_pattern));
    if (ImGui::IsItemHovered()) {
        ImGui::SetTooltip("%s",
                          L("可用：{set_name} {profile} {w} {h} {tag} {git_sha} {stamp} {ext}",
                            "Tokens: {set_name} {profile} {w} {h} {tag} {git_sha} {stamp} {ext}"));
    }
    if (state.has_material) {
        const std::string planned = planned_output_path(state, state.material);
        if (!planned.empty()) {
            ImGui::TextDisabled("%s", sbp::path_utf8(fs_path(planned).filename()).c_str());
        }
    }

    ImGui::BeginDisabled(running || state.sets.empty());
    char all_label[64];
    std::snprintf(all_label, sizeof(all_label), L("渲染全部 %zu 套", "Render all %zu sets"),
                  state.sets.size());
    if (ImGui::Button(all_label)) start_batch(state);
    ImGui::EndDisabled();

    ImGui::SameLine();
    ImGui::BeginDisabled(running || !state.has_material);
    if (ImGui::Button(L("导出当前套", "Export this set"))) {
        const std::string planned = planned_output_path(state, state.material);
        if (planned.empty()) {
            state.export_message = L("请先设置输出位置", "Set an output location first");
        } else {
            submit_render(state, false, planned);
        }
    }
    ImGui::EndDisabled();

    if (running) {
        ImGui::SameLine();
        if (ImGui::Button(L("取消", "Cancel"))) {
            state.batch_cancel.store(true, std::memory_order_relaxed);
        }
        const std::size_t done = state.batch_done.load(std::memory_order_relaxed);
        const std::size_t total = state.batch_total ? state.batch_total : 1;
        char overlay[64];
        std::snprintf(overlay, sizeof(overlay), "%zu / %zu", done, state.batch_total);
        const float fraction = static_cast<float>(done) / static_cast<float>(total);
        ImGui::ProgressBar(std::min(fraction, 1.0f), ImVec2(-1.0f, 4.0f), overlay);
    }

    {
        std::lock_guard<std::mutex> lock(state.batch_mutex);
        if (!state.batch_message.empty()) {
            ImGui::TextWrapped("%s", state.batch_message.c_str());
        }
    }
}

static bool contains_ci(const std::string& haystack, const char* needle) {
    if (needle == nullptr || needle[0] == '\0') return true;
    const std::string_view hay(haystack);
    const std::string_view want(needle);
    return std::search(hay.begin(), hay.end(), want.begin(), want.end(), [](char a, char b) {
               return std::tolower(static_cast<unsigned char>(a)) ==
                      std::tolower(static_cast<unsigned char>(b));
           }) != hay.end();
}

static void draw_material_section(AppState& state) {
    if (!section_header(L("材质套图###material", "Material set###material"), true)) return;
    const bool scanning = state.scan_running.load(std::memory_order_relaxed);

    ImGui::InputTextWithHint("##path", L("材质目录", "Material directory"),
                             state.path_buffer, sizeof(state.path_buffer));
    ImGui::BeginDisabled(scanning);
    if (ImGui::Button(L("扫描", "Scan"))) scan_library(state);
    ImGui::EndDisabled();
    ImGui::SameLine();
    ImGui::BeginDisabled(scanning);
    if (ImGui::Button(L("选择目录…", "Choose folder…"))) {
        const std::string picked = pick_folder();
        if (!picked.empty()) {
            std::snprintf(state.path_buffer, sizeof(state.path_buffer), "%s", picked.c_str());
            scan_library(state);
        }
    }
    ImGui::EndDisabled();
    ImGui::SameLine();
    // Opening one texture scans its folder and selects the set that owns it, so
    // the maps of a PBR bundle are found without browsing the folder by hand.
    ImGui::BeginDisabled(scanning);
    if (ImGui::Button(L("选择图片…", "Open image…"))) {
        const std::string picked = pick_image();
        if (!picked.empty()) open_path(state, picked);
    }
    ImGui::EndDisabled();

    if (scanning) {
        ImGui::SameLine();
        if (ImGui::Button(L("取消扫描", "Cancel scan"))) {
            state.scan_cancel.store(true, std::memory_order_relaxed);
        }
        const std::size_t seen = state.scan_files_seen.load(std::memory_order_relaxed);
        char overlay[64];
        std::snprintf(overlay, sizeof(overlay), L("已扫描 %zu 个文件", "%zu file(s) scanned"), seen);
        // No fraction: the walk cannot know the total before it finishes.
        ImGui::ProgressBar(0.0f, ImVec2(-1.0f, 4.0f), overlay);
    } else if (!state.scan_status.empty()) {
        ImGui::TextUnformatted(state.scan_status.c_str());
    }

    // Sidecars are what make a later scan instant and a CLI run reproducible, so
    // they stay behind an explicit opt-in: writing them for a wrong grouping is
    // worse than having none.
    ImGui::Checkbox(L("扫描后写入 .pbr.json", "Write .pbr.json after scanning"),
                    &state.scan_write_sidecars);
    if (ImGui::IsItemHovered()) {
        ImGui::SetTooltip("%s", L("确认套图分组正确后再勾选，写入会覆盖同名侧车",
                                  "Enable once the grouping looks right; existing sidecars are "
                                  "overwritten"));
    }

    if (!state.sets.empty()) {
        ImGui::Separator();
        ImGui::SetNextItemWidth(-1.0f);
        ImGui::InputTextWithHint("##filter", L("筛选：名称或目录", "Filter: name or folder"),
                                 state.set_filter, sizeof(state.set_filter));
        if (state.filtered_query != state.set_filter ||
            state.filtered_total != state.sets.size()) {
            state.filtered_sets.clear();
            for (int i = 0; i < static_cast<int>(state.sets.size()); ++i) {
                const auto& set = state.sets[static_cast<std::size_t>(i)];
                if (contains_ci(set.name, state.set_filter) ||
                    contains_ci(set.source_dir, state.set_filter)) {
                    state.filtered_sets.push_back(i);
                }
            }
            state.filtered_query = state.set_filter;
            state.filtered_total = state.sets.size();
        }
        // Clipped: a 2000-row library must not cost 2000 widgets per frame.
        ImGuiListClipper clipper;
        clipper.Begin(static_cast<int>(state.filtered_sets.size()));
        while (clipper.Step()) {
            for (int row = clipper.DisplayStart; row < clipper.DisplayEnd; ++row) {
                const int i = state.filtered_sets[static_cast<std::size_t>(row)];
                const auto& set = state.sets[static_cast<std::size_t>(i)];
                // Same-named sets exist (wood, wood_2 …), so the row id is the index.
                ImGui::PushID(i);
                if (ImGui::Selectable(set.name.c_str(), i == state.set_index)) select_set(state, i);
                if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", set.source_dir.c_str());
                ImGui::PopID();
            }
        }
        const std::size_t shown = state.filtered_sets.size();
        if (shown == 0) {
            ImGui::TextDisabled("%s", L("没有匹配的套图", "No set matches the filter"));
        } else if (state.set_filter[0] != '\0') {
            ImGui::TextDisabled(L("%zu / %zu 套", "%zu of %zu set(s)"), shown, state.sets.size());
        }
    }
    if (!state.map_summary.empty()) {
        ImGui::TextWrapped("%s", state.map_summary.c_str());
    }
    if (state.show_bindings) {
        ImGui::Separator();
        ImGui::TextUnformatted(L("绑定", "Bindings"));
        for (const auto& map : state.material.maps) {
            ImGui::Text("%s = %s", sbp::to_string(map.role), map.relative_path.c_str());
        }
    }
    if (!state.warnings.empty()) {
        ImGui::Separator();
        ui::text_warn("%s", state.warnings.front().c_str());
    }
    ImGui::TreePop();
}

static void draw_lighting_section(AppState& state) {
    auto& light = state.settings.lighting;
    if (!section_header(L("灯光###lighting", "Lighting###lighting"), true)) return;
    slider_with_input(L("主光方位", "Key azimuth"), &light.key_azimuth_deg, -180.0f, 180.0f, "%.1f°");
    slider_with_input(L("主光仰角", "Key elevation"), &light.key_elevation_deg, -90.0f, 90.0f, "%.1f°");
    slider_with_input(L("主光强度", "Key intensity"), &light.key_intensity, 0.0f, 6.0f, "%.2f");
    slider_with_input(L("主光尺寸", "Key size"), &light.key_size_deg, 0.2f, 20.0f, "%.2f°");

    float key_srgb[3] = {linear_to_srgb(light.key_color[0]), linear_to_srgb(light.key_color[1]),
                         linear_to_srgb(light.key_color[2])};
    if (ImGui::ColorEdit3(L("主光颜色", "Key color"), key_srgb,
                          ImGuiColorEditFlags_Float | ImGuiColorEditFlags_InputRGB)) {
        for (int i = 0; i < 3; ++i) light.key_color[i] = srgb_to_linear(key_srgb[i]);
    }

    slider_with_input(L("补光强度", "Fill intensity"), &light.fill_intensity, 0.0f, 4.0f, "%.2f");
    float fill_srgb[3] = {linear_to_srgb(light.fill_color[0]), linear_to_srgb(light.fill_color[1]),
                          linear_to_srgb(light.fill_color[2])};
    if (ImGui::ColorEdit3(L("补光颜色", "Fill color"), fill_srgb,
                          ImGuiColorEditFlags_Float | ImGuiColorEditFlags_InputRGB)) {
        for (int i = 0; i < 3; ++i) light.fill_color[i] = srgb_to_linear(fill_srgb[i]);
    }

    slider_with_input(L("轮廓光", "Rim"), &light.rim_intensity, 0.0f, 4.0f, "%.2f");
    slider_with_input(L("平坦环境", "Ambient"), &light.ambient, 0.0f, 2.0f, "%.3f");
    ImGui::TreePop();
}

static void draw_environment_section(AppState& state) {
    auto& light = state.settings.lighting;
    if (!section_header(L("环境###environment", "Environment###environment"), true)) return;
    ImGui::TextUnformatted(L("环境贴图", "Env map"));
    const std::string current = light.envmap_path.empty()
                                    ? std::string(L("(无)", "(none)"))
                                    : sbp::path_utf8(fs_path(light.envmap_path).filename());
    if (ImGui::BeginCombo("##envmap", current.c_str())) {
        for (const std::string& file : state.envmap_files) {
            const std::string name = sbp::path_utf8(fs_path(file).filename());
            if (ImGui::Selectable(name.c_str(), same_file(file, light.envmap_path))) {
                light.envmap_path = file;
            }
        }
        if (state.envmap_files.empty()) {
            ImGui::TextUnformatted(L("(未找到环境贴图)", "(no env maps found)"));
        }
        ImGui::EndCombo();
    }
    slider_with_input(L("环境强度", "Env intensity"), &light.env_intensity, 0.0f, 4.0f, "%.2f");
    slider_with_input(L("环境旋转", "Env rotation"), &light.env_rotation_deg, -180.0f, 180.0f, "%.1f°");
    ImGui::TreePop();
}

static void draw_background_section(AppState& state) {
    if (!section_header(L("背景与相机###camera", "Background & camera###camera"))) return;
    const char* bg_modes[] = {L("透明", "Transparent"), L("纯色", "Solid")};
    int bg_index = static_cast<int>(state.settings.background);
    if (ImGui::Combo(L("背景模式", "Background"), &bg_index, bg_modes, IM_ARRAYSIZE(bg_modes))) {
        state.settings.background = static_cast<sbp::BgMode>(bg_index);
    }
    ImGui::ColorEdit3(L("背景色", "Backdrop"), state.settings.bg_color,
                      ImGuiColorEditFlags_Float | ImGuiColorEditFlags_InputRGB);
    slider_with_input(L("曝光", "Exposure"), &state.settings.exposure, -3.0f, 3.0f, "%.2f");

    int tonemap = static_cast<int>(state.settings.tonemap);
    const char* tonemaps[] = {"ACES", "AgX", "Reinhard", "Linear"};
    if (ImGui::Combo(L("色调映射", "Tonemap"), &tonemap, tonemaps, IM_ARRAYSIZE(tonemaps))) {
        state.settings.tonemap = static_cast<sbp::Tonemap>(tonemap);
    }

    slider_with_input(L("相机方位", "Camera yaw"), &state.settings.camera.yaw_deg, -180.0f, 180.0f, "%.1f°");
    slider_with_input(L("相机俯仰", "Camera pitch"), &state.settings.camera.pitch_deg, -60.0f, 60.0f, "%.1f°");
    slider_with_input(L("相机距离", "Distance"), &state.settings.camera.distance_scale, 0.5f, 3.0f, "%.2f");
    slider_with_input(L("视野", "Field of view"), &state.settings.camera.fov_y_deg, 10.0f, 80.0f, "%.1f°");
    ImGui::TreePop();
}

static void draw_material_response_section(AppState& state) {
    if (!section_header(L("材质响应###material-response", "Material response###material-response")))
        return;
    slider_with_input(L("平铺", "Tiling"), &state.settings.tiling, 0.25f, 8.0f, "%.2f");
    slider_with_input(L("法线强度", "Normal strength"), &state.settings.normal_strength, 0.0f, 2.0f, "%.2f");
    slider_with_input(L("置换强度", "Height strength"), &state.settings.height_strength, 0.0f, 2.0f, "%.2f");
    ImGui::TreePop();
}

static void draw_output_section(AppState& state) {
    if (!section_header(L("输出与后端###output", "Output & backend###output"), true)) return;

    int width = static_cast<int>(state.settings.width);
    int height = static_cast<int>(state.settings.height);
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
        state.dirty = true;
        state.last_change = ImGui::GetTime();
    }
    ImGui::SameLine();
    ImGui::TextUnformatted(L("尺寸", "Size"));

    int spp = static_cast<int>(state.settings.spp);
    if (slider_with_input(L("采样", "SPP"), &spp, 1, 64)) {
        state.settings.spp = static_cast<std::uint32_t>(std::clamp(spp, 1, 64));
    }
    ImGui::TextWrapped("%s", L("采样按网格量化：1/4/9/16…64",
                               "Grid quantised: 1/4/9/16…64"));

    if (ImGui::Combo(L("后端", "Backend"), &state.backend_index, state.backends, 2)) {
        state.dirty = true;
        state.force_render = true;
        state.last_change = ImGui::GetTime() - 1.0;
    }

    std::string base = state.material.id;
    if (base.empty()) base = "preview";
    if (ImGui::Button(L("导出 PNG", "Export PNG"))) {
        std::string path = pick_save_path(base + ".png");
        if (!path.empty()) {
            submit_render(state, false, path);
            state.export_message = L("正在导出…", "Exporting…");
        }
    }
    ImGui::SameLine();
    if (ImGui::Button(L("导出 EXR", "Export EXR"))) {
        std::string path = pick_save_path(base + ".exr");
        if (!path.empty()) {
            submit_render(state, false, path);
            state.export_message = L("正在导出…", "Exporting…");
        }
    }
    if (!state.export_message.empty()) ImGui::TextDisabled("%s", state.export_message.c_str());
    ImGui::TreePop();
}

static void import_preset_dialog(AppState& state) {
    const std::string candidate = folder_preset_file(state.path_buffer);
    if (candidate.empty()) {
        state.preset_status = L("未找到 preset.json。", "No preset.json found.");
        return;
    }
    auto imported = sbp::import_preset_file(candidate, state.presets_directory);
    if (imported.ok()) {
        state.preset_loaded_path = imported.value();
        state.preset_refresh_pending = true;
        state.preset_status = std::string(L("已导入: ", "Imported: ")) + imported.value();
    } else {
        state.preset_status = imported.error().message + ": " + imported.error().context;
    }
}

static void export_preset_dialog(AppState& state) {
    const std::string stem = sbp::sanitise_preset_name(state.preset_name);
    std::string path = pick_save_path(stem + ".json");
    if (path.empty()) return;

    sbp::PresetDocument document;
    document.name = state.preset_name;
    document.description = state.preset_description;
    document.settings = state.settings;

    auto saved = sbp::save_preset_file(document, path);
    state.preset_status = saved.ok() ? std::string(L("已导出: ", "Exported: ")) + path
                                     : saved.error().message;
}

static void reveal_presets_folder(AppState& state) {
    std::error_code ec;
    fs::create_directories(state.presets_directory, ec);
    ShellExecuteA(nullptr, "open", state.presets_directory.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
}

// ---------------------------------------------------------------------------
// draw_preset_section (from main.mm L1079-1269)
// ---------------------------------------------------------------------------

static void draw_preset_section(AppState& state) {
    if (state.preset_refresh_pending) {
        state.preset_refresh_pending = false;
        refresh_presets(state);
    }
    if (!section_header(L("预设###presets", "Presets###presets"), true)) return;

    const sbp::PresetInfo* selected =
        (state.preset_index >= 0 &&
         state.preset_index < static_cast<int>(state.preset_entries.size()))
            ? &state.preset_entries[static_cast<std::size_t>(state.preset_index)]
            : nullptr;

    const std::string combo_label =
        selected ? (selected->name + "  ·  " + scope_label(selected->scope))
                 : std::string(L("(无预设)", "(no preset)"));
    if (ImGui::BeginCombo("##presetcombo", combo_label.c_str())) {
        for (int i = 0; i < static_cast<int>(state.preset_entries.size()); ++i) {
            const sbp::PresetInfo& info = state.preset_entries[static_cast<std::size_t>(i)];
            std::string label = info.name + "  ·  " + scope_label(info.scope);
            const bool is_selected = (i == state.preset_index);
            if (ImGui::Selectable(label.c_str(), is_selected)) {
                state.preset_index = i;
                state.preset_confirm_delete = false;
                state.preset_confirm_overwrite = false;
                std::snprintf(state.preset_name, sizeof(state.preset_name), "%s", info.name.c_str());
                std::snprintf(state.preset_description, sizeof(state.preset_description), "%s",
                              info.description.c_str());
                apply_preset_file(state, info.path);
            }
        }
        if (state.preset_entries.empty()) {
            ImGui::TextUnformatted(L("(未找到预设)", "(no presets found)"));
        }
        ImGui::EndCombo();
    }

    const bool modified = !state.preset_loaded_path.empty() &&
                          std::memcmp(&state.settings, &state.preset_snapshot,
                                      sizeof(sbp::RenderSettings)) != 0;
    if (modified) {
        ui::text_warn("%s", L("参数已改动，尚未保存到预设", "Modified — not saved to the preset"));
    }

    ImGui::InputTextWithHint("##presetname", L("预设名称", "Preset name"), state.preset_name,
                             sizeof(state.preset_name));
    ImGui::InputTextWithHint("##presetdesc", L("描述", "Description"),
                             state.preset_description, sizeof(state.preset_description));
    if (state.preset_description[0] != '\0' && ImGui::IsItemHovered()) {
        ImGui::SetTooltip("%s", state.preset_description);
    }

    const std::string stem = sbp::sanitise_preset_name(state.preset_name);
    bool overwrite_target_exists = false;
    for (const sbp::PresetInfo& info : state.preset_entries) {
        if (info.name == stem) {
            overwrite_target_exists = true;
            break;
        }
    }
    const bool confirm_overwrite =
        state.preset_confirm_overwrite && state.preset_pending_name == stem;

    if (overwrite_target_exists && !confirm_overwrite) {
        if (ImGui::Button(L("确认覆盖", "Confirm overwrite"))) {
            state.preset_confirm_overwrite = true;
            state.preset_pending_name = stem;
            state.preset_status = std::string(L("将覆盖: ", "Will overwrite: ")) + stem;
        }
    } else {
        if (ImGui::Button(L("保存预设", "Save preset"))) {
            sbp::PresetDocument document;
            document.name = state.preset_name;
            document.description = state.preset_description;
            document.settings = state.settings;

            const fs::path save_path = fs_path(state.presets_directory) / (stem + ".json");
            auto saved = sbp::save_preset_file(document, sbp::path_utf8(save_path));
            state.preset_confirm_overwrite = false;
            state.preset_pending_name.clear();
            if (saved.ok()) {
                state.preset_loaded_path = sbp::path_utf8(save_path);
                state.preset_snapshot = state.settings;
                state.preset_refresh_pending = true;
                state.preset_status = std::string(L("已保存: ", "Saved: ")) + sbp::path_utf8(save_path);
            } else {
                state.preset_status = saved.error().message;
            }
        }
    }

    ImGui::SameLine();
    if (ImGui::Button(L("应用", "Apply"))) {
        if (selected) {
            apply_preset_file(state, selected->path);
        }
    }

    ImGui::SameLine();
    if (ImGui::Button(state.preset_confirm_delete ? L("确认删除", "Confirm delete")
                                                  : L("删除", "Delete"))) {
        if (!state.preset_confirm_delete) {
            state.preset_confirm_delete = true;
            state.preset_pending_name = selected ? selected->name : "";
            state.preset_status = std::string(L("将删除: ", "Will delete: ")) +
                                  (selected ? selected->name : "");
        } else {
            std::error_code ec;
            if (selected) fs::remove(selected->path, ec);
            state.preset_confirm_delete = false;
            state.preset_pending_name.clear();
            state.preset_loaded_path.clear();
            state.preset_entries.clear();
            state.preset_refresh_pending = true;
            state.preset_status = ec ? ec.message() : std::string(L("已删除", "Deleted"));
        }
    }

    ImGui::SameLine();
    if (ImGui::Button(L("导入", "Import"))) import_preset_dialog(state);
    ImGui::SameLine();
    if (ImGui::Button(L("导出", "Export"))) export_preset_dialog(state);
    ImGui::SameLine();
    if (ImGui::Button(L("打开预设文件夹", "Reveal presets"))) reveal_presets_folder(state);

    ImGui::Checkbox(L("扫描时应用同目录预设", "Apply folder preset on scan"),
                    &state.preset_auto_folder);

    ImGui::SameLine();
    if (ImGui::Button(L("重置", "Reset"))) {
        state.preset_loaded_path.clear();
    }

    if (!state.preset_status.empty()) ImGui::TextWrapped("%s", state.preset_status.c_str());
    ImGui::TreePop();
}

// ---------------------------------------------------------------------------
// draw_controls / draw_status_bar / draw_preview / draw_menu / draw_help / draw_app
// ---------------------------------------------------------------------------

static void draw_controls(AppState& state) {
    draw_material_section(state);
    draw_lighting_section(state);
    draw_environment_section(state);
    draw_background_section(state);
    draw_material_response_section(state);
    draw_preset_section(state);
    draw_output_section(state);
    draw_batch_section(state);
    ImGui::Spacing();
    ImGui::Separator();
    ImGui::TextWrapped("%s", L("拖动滑杆显示 512px 草稿，松手 0.14s 后渲染全质量",
                               "Dragging shows a 512px draft; full quality 0.14s after release"));
    if (ImGui::Button(L("说明", "Help"))) state.show_help = true;
}

static void draw_status_bar(AppState& state) {
    ImGui::Separator();
    // One compact line plus a wrapped message block; anything longer used to
    // run off the right edge of the preview pane and get clipped.
    ImGui::TextDisabled("%s  %dx%d  SPP %u  %.1f ms%s",
                        state.stats.backend.empty() ? "-" : state.stats.backend.c_str(),
                        state.texture_width, state.texture_height, state.stats.samples_rendered,
                        state.last_wall_ms,
                        state.shown_draft ? L("  (草稿)", "  (draft)") : "");
    if (!state.map_summary.empty()) {
        ImGui::TextWrapped("%s", state.map_summary.c_str());
    }
    if (!state.scan_status.empty()) {
        ImGui::TextWrapped("%s", state.scan_status.c_str());
    }
    if (!state.render_error.empty()) {
        ui::text_danger("%s", state.render_error.c_str());
    }
    if (state.stats.fell_back) {
        ui::text_warn("%s", state.stats.fallback_reason.c_str());
    }
    if (!state.export_message.empty()) {
        ImGui::TextWrapped("%s", state.export_message.c_str());
    }
}

// Two-tone grid so a transparent product shot reads as transparent instead of
// as black. Drawn with the window draw list, clipped to the canvas rect.
static void draw_checkerboard(ImDrawList* draw_list, ImVec2 min, ImVec2 max, float cell) {
    const ImU32 dark = ImGui::GetColorU32(ImVec4(0.152f, 0.152f, 0.164f, 1.0f));
    const ImU32 light = ImGui::GetColorU32(ImVec4(0.219f, 0.219f, 0.235f, 1.0f));
    draw_list->AddRectFilled(min, max, dark);
    const int cols = static_cast<int>(std::ceil((max.x - min.x) / cell));
    const int rows = static_cast<int>(std::ceil((max.y - min.y) / cell));
    for (int row = 0; row < rows; ++row) {
        for (int col = row & 1; col < cols; col += 2) {
            const ImVec2 p0(min.x + static_cast<float>(col) * cell,
                            min.y + static_cast<float>(row) * cell);
            const ImVec2 p1(std::min(p0.x + cell, max.x), std::min(p0.y + cell, max.y));
            draw_list->AddRectFilled(p0, p1, light);
        }
    }
}

static void draw_preview(AppState& state) {
    ImGui::BeginChild("##preview", ImVec2(0, 0), ImGuiChildFlags_None,
                      ImGuiWindowFlags_NoBackground);

    // Preview toolbar: checkerboard toggle, background mode, live resolution.
    ImGui::Checkbox(L("棋盘格", "Checkers"), &state.show_checker);
    if (ImGui::IsItemHovered()) {
        ImGui::SetTooltip("%s", L("用棋盘格显示透明区域", "Show transparency against a checkerboard"));
    }
    ImGui::SameLine(0.0f, 16.0f);
    const char* bg_modes[] = {L("透明背景", "Transparent"), L("纯色背景", "Solid")};
    int bg_index = static_cast<int>(state.settings.background);
    ImGui::SetNextItemWidth(132.0f);
    if (ImGui::Combo("##bgmode", &bg_index, bg_modes, IM_ARRAYSIZE(bg_modes))) {
        state.settings.background = static_cast<sbp::BgMode>(bg_index);
        state.dirty = true;
        state.force_render = true;
        state.last_change = ImGui::GetTime() - 1.0;
    }
    if (state.texture_width > 0 && state.texture_height > 0) {
        ImGui::SameLine(0.0f, 16.0f);
        ImGui::TextDisabled("%dx%d", state.texture_width, state.texture_height);
    }

    const ImVec2 avail = ImGui::GetContentRegionAvail();
    const ImGuiStyle& style = ImGui::GetStyle();
    const float status_height =
        ImGui::GetTextLineHeightWithSpacing() + style.ItemSpacing.y * 2.0f;
    // The canvas is always a square: a shader ball is a product shot, and a
    // 16:9 pane left it floating in dead space.
    const float side = std::min(avail.x, avail.y - status_height);
    if (side > 16.0f) {
        const ImVec2 origin = ImGui::GetCursorScreenPos();
        const ImVec2 p0(origin.x + (avail.x - side) * 0.5f, origin.y);
        const ImVec2 p1(p0.x + side, p0.y + side);
        ImDrawList* draw_list = ImGui::GetWindowDrawList();

        if (state.show_checker) {
            draw_checkerboard(draw_list, p0, p1, 16.0f);
        } else {
            draw_list->AddRectFilled(p0, p1, ImGui::GetColorU32(ImVec4(0.11f, 0.11f, 0.12f, 1.0f)));
        }

        if (state.have_image && g_preview_tex_id) {
            // Fit the render inside the square without distorting it; a square
            // render fills the canvas exactly.
            const float aspect = state.texture_height > 0
                                     ? static_cast<float>(state.texture_width) /
                                           static_cast<float>(state.texture_height)
                                     : 1.0f;
            ImVec2 image_size(side, side);
            if (aspect > 1.0f) {
                image_size.y = side / aspect;
            } else {
                image_size.x = side * aspect;
            }
            const ImVec2 image_pos(p0.x + (side - image_size.x) * 0.5f,
                                   p0.y + (side - image_size.y) * 0.5f);
            ImGui::SetCursorScreenPos(image_pos);
            ImGui::Image(g_preview_tex_id, image_size, ImVec2(0, 0), ImVec2(1, 1));
        } else {
            const char* hint = L("暂无预览", "No preview yet");
            const ImVec2 text_size = ImGui::CalcTextSize(hint);
            ImGui::SetCursorScreenPos(
                ImVec2(p0.x + (side - text_size.x) * 0.5f, p0.y + (side - text_size.y) * 0.5f));
            ImGui::TextDisabled("%s", hint);
        }

        draw_list->AddRect(p0, p1, ImGui::GetColorU32(ImGuiCol_Border));
        ImGui::SetCursorScreenPos(ImVec2(origin.x, p1.y + style.ItemSpacing.y));
        if (g_trace) {
            static int canvas_dbg = 0;
            if (canvas_dbg < 3) {
                std::fprintf(stderr,
                             "[canvas] avail=%.0fx%.0f side=%.0f p0=%.0f,%.0f p1=%.0f,%.0f "
                             "image=%.0fx%.0f\n",
                             avail.x, avail.y, side, p0.x, p0.y, p1.x, p1.y,
                             static_cast<float>(state.texture_width),
                             static_cast<float>(state.texture_height));
                ++canvas_dbg;
            }
        }
    }

    draw_status_bar(state);
    ImGui::EndChild();
}

// ---------------------------------------------------------------------------
// process_frames / schedule_renders / log_frame_summary (from main.mm)
// ---------------------------------------------------------------------------

static void log_frame_summary(AppState& state) {
    if (!g_trace) return;
    std::fprintf(stderr,
                 "[frame] id=%llu wall=%.1f ms init=%.1f prep=%.1f backend=%s%s%s\n",
                 static_cast<unsigned long long>(state.shown_frame_id), state.last_wall_ms,
                 state.last_init_ms, state.last_prepare_ms, state.stats.backend.c_str(),
                 state.stats.fell_back ? " (fell back)" : "",
                 state.shown_draft ? " (draft)" : "");
}

static void process_frames(AppState& state) {
    RenderFrame frame;
    while (state.worker.poll(frame)) {
        // A draft that a newer job superseded would flash the old parameters
        // back onto the preview while the pointer is still moving.
        if (frame.ok && frame.draft && frame.id < state.latest_id) continue;
        if (frame.ok && frame.id < state.shown_frame_id) continue;
        if (frame.ok) {
            upload_frame(state, frame.image);
            state.shown_frame_id = frame.id;
            state.have_image = true;
            state.shown_draft = frame.draft;
            state.stats = frame.stats;
            state.last_wall_ms = frame.wall_ms;
            state.last_init_ms = frame.init_ms;
            state.last_prepare_ms = frame.prepare_ms;
            state.render_error.clear();
            if (!frame.export_message.empty()) state.export_message = frame.export_message;
            log_frame_summary(state);
        } else {
            state.render_error = frame.error;
        }
    }
}

static void schedule_renders(AppState& state) {
    const double now = ImGui::GetTime();
    const bool queued = state.worker.busy();
    if (state.force_render) {
        state.force_render = false;
        state.last_was_draft = false;
        state.last_change = now;
        submit_render(state, false);
        return;
    }
    if (state.dirty && !queued) {
        // While the pointer is still moving a 512px draft keeps the view
        // interactive; the full-quality render waits for a short pause.
        if (now - state.last_change > 0.14) {
            state.dirty = false;
            state.last_was_draft = false;
            submit_render(state, false);
        } else {
            state.last_was_draft = true;
            submit_render(state, true);
        }
    }
}

// ---------------------------------------------------------------------------
// draw_menu / draw_help / draw_app
// ---------------------------------------------------------------------------

static void draw_menu(AppState& state) {
    if (ImGui::BeginMenuBar()) {
        if (ImGui::BeginMenu(L("文件", "File"))) {
            if (ImGui::MenuItem(L("选择材质目录…", "Choose material folder…"))) {
                const std::string picked = pick_folder();
                if (!picked.empty()) {
                    std::snprintf(state.path_buffer, sizeof(state.path_buffer), "%s", picked.c_str());
                    scan_library(state);
                }
            }
            if (ImGui::MenuItem(L("扫描", "Scan"))) scan_library(state);
            if (ImGui::MenuItem(L("导入预设…", "Import preset…"))) import_preset_dialog(state);
            if (ImGui::MenuItem(L("导出预设…", "Export preset…"))) export_preset_dialog(state);
            if (ImGui::MenuItem(L("打开预设文件夹", "Reveal presets folder")))
                reveal_presets_folder(state);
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
            ImGui::MenuItem(L("快捷键", "Shortcuts"), nullptr, &state.show_help);
            ImGui::EndMenu();
        }
        ImGui::EndMenuBar();
    }
}

static void draw_help(AppState& state) {
    if (!state.show_help) return;
    ImGui::Begin(L("快捷键", "Shortcuts"), &state.show_help);
    ImGui::TextUnformatted(L("Ctrl+O  选择材质目录", "Ctrl+O  Choose material folder"));
    ImGui::TextUnformatted(L("Ctrl+S  导出预设", "Ctrl+S  Export preset"));
    ImGui::TextUnformatted(L("Ctrl+I  导入预设", "Ctrl+I  Import preset"));
    ImGui::End();
}

// sbp::settings_equal already compares every field (including the env map
// path) and is what the preset layer uses for its dirty test.
static void draw_app(AppState& state) {
    sync_theme();
    // A finished scan is applied here, once per frame, before anything reads
    // state.sets, so the worker thread never touches the UI state directly.
    reap_scan(state);
    // The Win32 shell has exactly one window, so the ImGui root fills the client
    // area instead of floating at a fixed 1680x950 (that left a clipped window
    // and a dead strip on smaller framebuffers).
    const ImGuiViewport* viewport = ImGui::GetMainViewport();
    ImGui::SetNextWindowPos(viewport->WorkPos);
    ImGui::SetNextWindowSize(viewport->WorkSize);
    const ImGuiWindowFlags root_flags =
        ImGuiWindowFlags_MenuBar | ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize |
        ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_NoSavedSettings |
        ImGuiWindowFlags_NoBringToFrontOnFocus;
    ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, 0.0f);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 0.0f);
    ImGui::Begin("ShaderBall Preview", nullptr, root_flags);
    ImGui::PopStyleVar(2);
    if (g_trace) {
        static int layout_dbg = 0;
        if (layout_dbg < 3) {
            const ImVec2 sz = ImGui::GetWindowSize();
            const ImVec2 avail = ImGui::GetContentRegionAvail();
            std::fprintf(stderr, "[layout] window=%.0fx%.0f avail=%.0fx%.0f display=%.0fx%.0f\n",
                         sz.x, sz.y, avail.x, avail.y, ImGui::GetIO().DisplaySize.x,
                         ImGui::GetIO().DisplaySize.y);
            ++layout_dbg;
        }
    }
    draw_menu(state);
    {
        // Sidebar scales with the window instead of pinning 380 px, which
        // clipped the control labels on narrower windows.
        const float sidebar =
            std::clamp(viewport->WorkSize.x * 0.26f, 340.0f, 430.0f);
        ImGui::BeginChild("##sidebar", ImVec2(sidebar, 0), ImGuiChildFlags_None,
                          ImGuiWindowFlags_AlwaysVerticalScrollbar);
        draw_controls(state);
        ImGui::EndChild();
        // Any widget that touched the settings marks the preview dirty here;
        // the panels themselves do not have to remember to do it.
        if (!sbp::settings_equal(state.settings, state.last_seen)) {
            state.last_seen = state.settings;
            state.dirty = true;
            state.last_change = ImGui::GetTime();
        }
        ImGui::SameLine();
        ImGui::BeginChild("##main", ImVec2(0, 0), ImGuiChildFlags_None);
        draw_preview(state);
        ImGui::EndChild();
    }
    draw_help(state);
    ImGui::End();
}

// ---------------------------------------------------------------------------
// init_app / shutdown_app / shutdown_gui (from main.mm)
// ---------------------------------------------------------------------------

static void init_app(AppState& state) {
    if (!g_initial_library.empty()) state.library_path = g_initial_library;
    std::snprintf(state.path_buffer, sizeof(state.path_buffer), "%s", state.library_path.c_str());

    {
        std::error_code ec;
        if (!fs::exists(fs_path(state.library_path), ec)) {
            const std::string bundled = resolve_default_library();
            if (!bundled.empty()) {
                state.library_path = bundled;
                std::snprintf(state.path_buffer, sizeof(state.path_buffer), "%s", bundled.c_str());
            }
        }
    }

    // The render worker must be alive before the first submit() or every job
    // would sit in the queue forever.
    state.worker.start();

    if (!g_initial_backend.empty()) {
        for (int i = 0; i < 2; ++i) {
            if (g_initial_backend == state.backends[i]) {
                state.backend_index = i;
                break;
            }
        }
    }

    state.presets_directory = sbp::user_presets_dir();
    {
        std::error_code ec;
        fs::create_directories(state.presets_directory, ec);
    }
    refresh_presets(state);
    {
        std::error_code ec;
        if (fs::exists(fs_path(state.path_buffer), ec)) scan_library(state);
    }
    // First set becomes the initial preview so the window is never empty and
    // --capture has something to read back without a click.
    if (!state.has_material && !state.sets.empty()) select_set(state, 0);
    {
        std::error_code ec;
        fs::create_directories(state.presets_directory, ec);
    }

    if (!g_initial_preset.empty()) {
        auto resolved = sbp::resolve_preset(g_initial_preset,
                                            sbp::preset_roots(executable_directory(), {}));
        if (resolved.ok()) {
            apply_preset_file(state, resolved.value());
        }
    }

    collect_envmaps(state);
    // Baseline for the settings diff in draw_app; the initial dirty flag drives
    // the very first render on its own.
    state.last_seen = state.settings;
    state.show_checker = g_initial_checker;
}

static void shutdown_app(AppState& state) {
    state.worker.stop();
    if (state.texture) {
        state.texture->Release();
        state.texture = nullptr;
    }
    if (state.upload) {
        state.upload->Release();
        state.upload = nullptr;
        state.upload_size = 0;
    }
}

static void shutdown_gui(AppState& state) {
    g_tearing_down = true;
    // Join the background threads before anything is destroyed: AppState is a
    // static whose destructor would otherwise terminate on a joinable thread.
    state.batch_cancel.store(true, std::memory_order_relaxed);
    state.scan_cancel.store(true, std::memory_order_relaxed);
    if (state.batch_thread.joinable()) state.batch_thread.join();
    if (state.scan_thread.joinable()) state.scan_thread.join();
    state.batch_running.store(false, std::memory_order_relaxed);
    state.scan_running.store(false, std::memory_order_relaxed);
    shutdown_app(state);
    ImGui_ImplDX12_Shutdown();
    ImGui_ImplWin32_Shutdown();
    ImGui::DestroyContext();
}

// ---------------------------------------------------------------------------
// DX12 init / shutdown / render_frame
// ---------------------------------------------------------------------------

static bool d3d12_init(HWND hwnd, int width, int height) {
    UINT dxgi_flags = 0;
#if defined(_DEBUG)
    {
        ID3D12Debug* debug = nullptr;
        if (SUCCEEDED(D3D12GetDebugInterface(IID_PPV_ARGS(&debug)))) {
            debug->EnableDebugLayer();
            debug->Release();
            dxgi_flags |= DXGI_CREATE_FACTORY_DEBUG;
        }
    }
#endif
    IDXGIFactory4* factory = nullptr;
    if (FAILED(CreateDXGIFactory2(dxgi_flags, IID_PPV_ARGS(&factory)))) return false;

    IDXGIAdapter1* adapter = nullptr;
    for (UINT i = 0; factory->EnumAdapters1(i, &adapter) != DXGI_ERROR_NOT_FOUND; ++i) {
        DXGI_ADAPTER_DESC1 desc;
        adapter->GetDesc1(&desc);
        if (desc.Flags & DXGI_ADAPTER_FLAG_SOFTWARE) continue;
        if (SUCCEEDED(D3D12CreateDevice(adapter, D3D_FEATURE_LEVEL_11_0, IID_PPV_ARGS(&g_d3d.device))))
            break;
        adapter->Release();
        adapter = nullptr;
    }
    if (!g_d3d.device) return false;

    D3D12_COMMAND_QUEUE_DESC qdesc = {};
    qdesc.Type = D3D12_COMMAND_LIST_TYPE_DIRECT;
    if (FAILED(g_d3d.device->CreateCommandQueue(&qdesc, IID_PPV_ARGS(&g_d3d.queue)))) return false;
    if (FAILED(g_d3d.device->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT,
                                                   IID_PPV_ARGS(&g_d3d.allocator))))
        return false;
    if (FAILED(g_d3d.device->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, g_d3d.allocator,
                                               nullptr, IID_PPV_ARGS(&g_d3d.cmdlist))))
        return false;
    g_d3d.cmdlist->Close();

    DXGI_SWAP_CHAIN_DESC1 scdesc = {};
    scdesc.Width = width;
    scdesc.Height = height;
    scdesc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    scdesc.SampleDesc.Count = 1;
    scdesc.BufferCount = 2;
    scdesc.SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD;

    IDXGISwapChain1* swapchain1 = nullptr;
    if (FAILED(factory->CreateSwapChainForHwnd(g_d3d.queue, hwnd, &scdesc, nullptr, nullptr,
                                               &swapchain1)))
        return false;
    swapchain1->QueryInterface(IID_PPV_ARGS(&g_d3d.swapchain));
    swapchain1->Release();
    factory->Release();

    D3D12_DESCRIPTOR_HEAP_DESC rtv_desc = {};
    rtv_desc.Type = D3D12_DESCRIPTOR_HEAP_TYPE_RTV;
    rtv_desc.NumDescriptors = 2;
    g_d3d.device->CreateDescriptorHeap(&rtv_desc, IID_PPV_ARGS(&g_d3d.rtv_heap));
    const UINT rtv_size = g_d3d.device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_RTV);
    for (int i = 0; i < 2; ++i) {
        g_d3d.swapchain->GetBuffer(i, IID_PPV_ARGS(&g_d3d.backbuffers[i]));
        g_d3d.rtv_cpu[i] = g_d3d.rtv_heap->GetCPUDescriptorHandleForHeapStart();
        g_d3d.rtv_cpu[i].ptr += rtv_size * i;
        g_d3d.device->CreateRenderTargetView(g_d3d.backbuffers[i], nullptr, g_d3d.rtv_cpu[i]);
    }
    g_d3d.width = static_cast<UINT>(width);
    g_d3d.height = static_cast<UINT>(height);

    D3D12_DESCRIPTOR_HEAP_DESC srv_desc = {};
    srv_desc.Type = D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV;
    // Slot 0 is handed to ImGui for its font atlas; slot 1 is the preview SRV.
    srv_desc.NumDescriptors = 16;
    srv_desc.Flags = D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE;
    g_d3d.device->CreateDescriptorHeap(&srv_desc, IID_PPV_ARGS(&g_d3d.srv_heap));
    g_d3d.srv_size = g_d3d.device->GetDescriptorHandleIncrementSize(
        D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
    g_d3d.srv_cpu = g_d3d.srv_heap->GetCPUDescriptorHandleForHeapStart();
    g_d3d.srv_gpu = g_d3d.srv_heap->GetGPUDescriptorHandleForHeapStart();

    g_d3d.device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&g_d3d.fence));
    g_d3d.fence_event = CreateEvent(nullptr, FALSE, FALSE, nullptr);

    return true;
}

static void d3d12_shutdown() {
    wait_gpu();
    for (int i = 0; i < 2; ++i) {
        if (g_d3d.backbuffers[i]) {
            g_d3d.backbuffers[i]->Release();
            g_d3d.backbuffers[i] = nullptr;
        }
    }
    if (g_d3d.swapchain) g_d3d.swapchain->Release();
    if (g_d3d.rtv_heap) g_d3d.rtv_heap->Release();
    if (g_d3d.srv_heap) g_d3d.srv_heap->Release();
    if (g_d3d.cmdlist) g_d3d.cmdlist->Release();
    if (g_d3d.allocator) g_d3d.allocator->Release();
    if (g_d3d.queue) g_d3d.queue->Release();
    if (g_d3d.fence) g_d3d.fence->Release();
    if (g_d3d.fence_event) CloseHandle(g_d3d.fence_event);
    if (g_d3d.device) g_d3d.device->Release();
}

static UINT texture_row_pitch(UINT width) {
    return (width * 4u + D3D12_TEXTURE_DATA_PITCH_ALIGNMENT - 1u) &
           ~(D3D12_TEXTURE_DATA_PITCH_ALIGNMENT - 1u);
}

// Recreate the swap chain buffers for a new client size. The window proc only
// records the size; resizing from inside WM_SIZE while DXGI may still be
// presenting is what triggers DXGI_ERROR_DEVICE_REMOVED.
static bool d3d12_resize_swapchain(UINT width, UINT height) {
    if (!g_d3d.device || !g_d3d.swapchain || width == 0 || height == 0) return false;
    if (width == g_d3d.width && height == g_d3d.height) return false;
    wait_gpu();
    for (int i = 0; i < 2; ++i) {
        if (g_d3d.backbuffers[i]) {
            g_d3d.backbuffers[i]->Release();
            g_d3d.backbuffers[i] = nullptr;
        }
    }
    if (FAILED(g_d3d.swapchain->ResizeBuffers(2, width, height, DXGI_FORMAT_R8G8B8A8_UNORM, 0))) {
        return false;
    }
    for (int i = 0; i < 2; ++i) {
        if (FAILED(g_d3d.swapchain->GetBuffer(i, IID_PPV_ARGS(&g_d3d.backbuffers[i])))) {
            return false;
        }
        g_d3d.device->CreateRenderTargetView(g_d3d.backbuffers[i], nullptr, g_d3d.rtv_cpu[i]);
    }
    g_d3d.width = width;
    g_d3d.height = height;
    if (g_trace) std::fprintf(stderr, "[resize] swapchain %ux%u\n", width, height);
    return true;
}

// One frame: draw ImGui into the current back buffer and, when capture_path is
// set, copy that very buffer into a readback staging resource inside the same
// command list. Recording the copy in the frame is what makes --capture
// deterministic: a flip-model back buffer read after Present comes back empty.
static void d3d12_render_frame(const std::string* capture_path, UINT capture_width,
                               UINT capture_height) {
    wait_gpu();

    // Ask DXGI which buffer we may render into. With a flip-model swap chain the
    // rotating index is authoritative; assuming 0,1,0,1 (or caching the pointer
    // from creation) eventually writes to a buffer DXGI already owns, which
    // comes back as DXGI_ERROR_DEVICE_REMOVED.
    const UINT frame_index = g_d3d.swapchain->GetCurrentBackBufferIndex();
    g_d3d.allocator->Reset();
    g_d3d.cmdlist->Reset(g_d3d.allocator, nullptr);

    D3D12_RESOURCE_BARRIER barrier = {};
    barrier.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
    barrier.Transition.pResource = g_d3d.backbuffers[frame_index];
    barrier.Transition.StateBefore = D3D12_RESOURCE_STATE_PRESENT;
    barrier.Transition.StateAfter = D3D12_RESOURCE_STATE_RENDER_TARGET;
    barrier.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
    g_d3d.cmdlist->ResourceBarrier(1, &barrier);

    g_d3d.cmdlist->OMSetRenderTargets(1, &g_d3d.rtv_cpu[frame_index], FALSE, nullptr);
    const float clear[4] = {0.06f, 0.06f, 0.07f, 1.0f};
    g_d3d.cmdlist->ClearRenderTargetView(g_d3d.rtv_cpu[frame_index], clear, 0, nullptr);

    ID3D12DescriptorHeap* heaps[] = {g_d3d.srv_heap};
    g_d3d.cmdlist->SetDescriptorHeaps(1, heaps);

    ImDrawData* draw_data = ImGui::GetDrawData();
    if (g_trace && draw_data != nullptr) {
        static int dd_dbg = 0;
        if (dd_dbg < 3) {
            std::fprintf(stderr, "[drawdata] disp=%.0fx%.0f fbscale=%.3fx%.3f lists=%d vtx=%d idx=%d\n",
                         draw_data->DisplaySize.x, draw_data->DisplaySize.y,
                         draw_data->FramebufferScale.x, draw_data->FramebufferScale.y,
                         draw_data->CmdListsCount, draw_data->TotalVtxCount,
                         draw_data->TotalIdxCount);
            for (int i = 0; i < draw_data->CmdListsCount && i < 2; ++i) {
                const ImDrawList* cl = draw_data->CmdLists[i];
                if (cl->CmdBuffer.Size > 0) {
                    const ImDrawCmd& cmd = cl->CmdBuffer[cl->CmdBuffer.Size - 1];
                    std::fprintf(stderr, "[drawdata] list%d last cmd clip=%.0f,%.0f..%.0f,%.0f\n", i,
                                 cmd.ClipRect.x, cmd.ClipRect.y, cmd.ClipRect.z, cmd.ClipRect.w);
                }
            }
            ++dd_dbg;
        }
    }
    ImGui_ImplDX12_RenderDrawData(draw_data, g_d3d.cmdlist);

    ID3D12Resource* staging = nullptr;
    if (g_trace) {
        std::fprintf(stderr, "[capture] frame=%u preview_tex=%p %dx%d\n",
                     static_cast<unsigned>(frame_index), (void*)g_preview_texture, g_preview_width,
                     g_preview_height);
    }
    const UINT row_pitch = texture_row_pitch(capture_width);
    if (capture_path != nullptr) {
        D3D12_RESOURCE_DESC desc = {};
        desc.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
        desc.Width = static_cast<UINT64>(row_pitch) * static_cast<UINT64>(capture_height);
        desc.Height = 1;
        desc.DepthOrArraySize = 1;
        desc.MipLevels = 1;
        desc.SampleDesc.Count = 1;
        desc.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;

        D3D12_HEAP_PROPERTIES heap = {};
        heap.Type = D3D12_HEAP_TYPE_READBACK;

        if (FAILED(g_d3d.device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &desc,
                                                         D3D12_RESOURCE_STATE_COPY_DEST, nullptr,
                                                         IID_PPV_ARGS(&staging)))) {
            staging = nullptr;
        }
    }

    if (staging != nullptr) {
        barrier.Transition.StateBefore = D3D12_RESOURCE_STATE_RENDER_TARGET;
        barrier.Transition.StateAfter = D3D12_RESOURCE_STATE_COPY_SOURCE;
        g_d3d.cmdlist->ResourceBarrier(1, &barrier);

        D3D12_TEXTURE_COPY_LOCATION dst = {};
        dst.pResource = staging;
        dst.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
        dst.PlacedFootprint.Offset = 0;
        dst.PlacedFootprint.Footprint.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
        dst.PlacedFootprint.Footprint.Width = capture_width;
        dst.PlacedFootprint.Footprint.Height = capture_height;
        dst.PlacedFootprint.Footprint.Depth = 1;
        dst.PlacedFootprint.Footprint.RowPitch = row_pitch;

        D3D12_TEXTURE_COPY_LOCATION src = {};
        src.pResource = g_d3d.backbuffers[frame_index];
        src.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
        src.SubresourceIndex = 0;

        g_d3d.cmdlist->CopyTextureRegion(&dst, 0, 0, 0, &src, nullptr);

        barrier.Transition.StateBefore = D3D12_RESOURCE_STATE_COPY_SOURCE;
        barrier.Transition.StateAfter = D3D12_RESOURCE_STATE_PRESENT;
        g_d3d.cmdlist->ResourceBarrier(1, &barrier);
    } else {
        barrier.Transition.StateBefore = D3D12_RESOURCE_STATE_RENDER_TARGET;
        barrier.Transition.StateAfter = D3D12_RESOURCE_STATE_PRESENT;
        g_d3d.cmdlist->ResourceBarrier(1, &barrier);
    }
    g_d3d.cmdlist->Close();

    ID3D12CommandList* lists[] = {g_d3d.cmdlist};
    g_d3d.queue->ExecuteCommandLists(1, lists);

    const HRESULT present_hr = g_d3d.swapchain->Present(1, 0);
    if (FAILED(present_hr)) {
        std::fprintf(stderr, "present failed hr=0x%08lx\n",
                     static_cast<unsigned long>(present_hr));
    }
    g_d3d.frame_index = static_cast<int>(frame_index);

    if (staging == nullptr) return;

    wait_gpu();

    void* mapped = nullptr;
    // nullptr read range == "read the whole resource"; a tight range is also
    // accepted but some drivers validate it strictly, so ask for everything.
    const HRESULT map_hr = staging->Map(0, nullptr, &mapped);
    if (SUCCEEDED(map_hr) && mapped != nullptr) {
        sbp::ImageBuffer image;
        image.width = capture_width;
        image.height = capture_height;
        const size_t tight = static_cast<size_t>(capture_width) * 4u;
        image.pixels.resize(tight * static_cast<size_t>(capture_height));
        const unsigned char* src_bytes = static_cast<const unsigned char*>(mapped);
        for (UINT y = 0; y < capture_height; ++y) {
            std::memcpy(image.pixels.data() + tight * y, src_bytes + static_cast<size_t>(row_pitch) * y,
                        tight);
        }
        D3D12_RANGE written{0, 0};
        staging->Unmap(0, &written);

        auto saved = sbp::write_image(image, *capture_path);
        if (saved.ok()) {
            std::fprintf(stderr, "capture: wrote %s (%ux%u)\n", capture_path->c_str(),
                         capture_width, capture_height);
        } else {
            std::fprintf(stderr, "capture: write_image failed: %s\n",
                         saved.error().message.c_str());
        }
    } else {
        std::fprintf(stderr, "capture: staging map failed hr=0x%08lx\n",
                     static_cast<unsigned long>(map_hr));
    }
    staging->Release();
}

// ---------------------------------------------------------------------------
// Window proc + main
// ---------------------------------------------------------------------------

static LRESULT WINAPI wnd_proc(HWND hwnd, UINT msg, WPARAM wparam, LPARAM lparam) {
    if (ImGui_ImplWin32_WndProcHandler(hwnd, msg, wparam, lparam)) return true;
    switch (msg) {
        case WM_SIZE:
            if (g_d3d.device && wparam != SIZE_MINIMIZED) {
                g_pending_width = LOWORD(lparam);
                g_pending_height = HIWORD(lparam);
            }
            return 0;
        case WM_DROPFILES: {
            HDROP drop = reinterpret_cast<HDROP>(wparam);
            const UINT count = DragQueryFileW(drop, 0xFFFFFFFF, nullptr, 0);
            // The first usable entry wins: a dropped texture opens the set that
            // owns it, a dropped folder is scanned. A multi-selection is not
            // merged, because the sidebar shows exactly one library at a time.
            for (UINT i = 0; i < count; ++i) {
                wchar_t wide[2048];
                if (DragQueryFileW(drop, i, wide, static_cast<UINT>(sizeof(wide) / sizeof(wide[0]))) == 0) {
                    continue;
                }
                char narrow[2048];
                WideCharToMultiByte(CP_UTF8, 0, wide, -1, narrow, sizeof(narrow), nullptr, nullptr);
                open_path(app(), narrow);
                break;
            }
            DragFinish(drop);
            return 0;
        }
        case WM_DESTROY: {
            // Stop a batch and a scan before the worker pools die with the
            // process; a scan in flight would otherwise touch freed state.
            AppState& state = app();
            state.batch_cancel.store(true, std::memory_order_relaxed);
            state.scan_cancel.store(true, std::memory_order_relaxed);
            if (state.batch_thread.joinable()) state.batch_thread.join();
            if (state.scan_thread.joinable()) state.scan_thread.join();
            PostQuitMessage(0);
            return 0;
        }
    }
    return DefWindowProcW(hwnd, msg, wparam, lparam);
}

static void parse_cli(int argc, char** argv) {
    for (int i = 1; i < argc; ++i) {
        const std::string arg = argv[i];
        if (arg == "--capture" && i + 1 < argc) {
            g_capture_path = argv[++i];
        } else if (arg == "--capture-size" && i + 1 < argc) {
            int w = 0, h = 0;
            if (std::sscanf(argv[++i], "%dx%d", &w, &h) == 2) {
                g_capture_width = w;
                g_capture_height = h;
            }
        } else if (arg == "--frames" && i + 1 < argc) {
            g_capture_frames = std::atoi(argv[++i]);
        } else if (arg == "--drag-test" && i + 1 < argc) {
            g_drag_test_frames = std::atoi(argv[++i]);
        } else if (arg == "--checker" && i + 1 < argc) {
            g_initial_checker = std::atoi(argv[++i]) != 0;
        } else if (arg == "--exit-after" && i + 1 < argc) {
            g_exit_after = std::atof(argv[++i]);
        } else if (arg == "--trace") {
            g_trace = true;
        } else if (arg == "--open" && i + 1 < argc) {
            g_open_path = argv[++i];
        } else if (arg == "--batch-all" && i + 1 < argc) {
            g_batch_all_dir = argv[++i];
        } else if (arg == "--library" && i + 1 < argc) {
            g_initial_library = argv[++i];
            std::snprintf(app().path_buffer, sizeof(app().path_buffer), "%s",
                          g_initial_library.c_str());
        } else if (arg == "--backend" && i + 1 < argc) {
            g_initial_backend = argv[++i];
        } else if (arg == "--preset" && i + 1 < argc) {
            g_initial_preset = argv[++i];
        } else if (arg == "--settings" && i + 1 < argc) {
            g_initial_settings = argv[++i];
        }
    }
    if (g_trace) {
        sbp::Logger::set_level(sbp::LogLevel::Trace);
    }
}

int WINAPI WinMain(HINSTANCE hinstance, HINSTANCE, LPSTR, int) {
    CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);

    int argc = 0;
    LPWSTR* argvw = CommandLineToArgvW(GetCommandLineW(), &argc);
    std::vector<std::string> args;
    if (argvw) {
        for (int i = 0; i < argc; ++i) {
            char narrow[2048];
            WideCharToMultiByte(CP_UTF8, 0, argvw[i], -1, narrow, 2048, nullptr, nullptr);
            args.push_back(narrow);
        }
        LocalFree(argvw);
    }
    std::vector<char*> argv_ptrs;
    for (auto& a : args) argv_ptrs.push_back(a.data());
    parse_cli(static_cast<int>(argv_ptrs.size()), argv_ptrs.data());

    const bool capturing = !g_capture_path.empty();
    // Client-area size. CreateWindowW takes the *window* rect, so grow it by the
    // frame: the swap chain and the captured back buffer must match the client
    // area, otherwise the screenshot is offset by the title bar and borders.
    const int win_w = capturing ? g_capture_width : 1680;
    const int win_h = capturing ? g_capture_height : 950;
    RECT frame_rect = {0, 0, win_w, win_h};
    AdjustWindowRect(&frame_rect, WS_OVERLAPPEDWINDOW, FALSE);

    WNDCLASSEXW wc = {sizeof(wc), CS_CLASSDC, wnd_proc, 0L, 0L, hinstance, nullptr, nullptr,
                      nullptr, nullptr, L"ShaderBallPreview", nullptr};
    RegisterClassExW(&wc);
    HWND hwnd = CreateWindowW(wc.lpszClassName, L"ShaderBall Preview", WS_OVERLAPPEDWINDOW, 100,
                              100, frame_rect.right - frame_rect.left,
                              frame_rect.bottom - frame_rect.top, nullptr, nullptr, wc.hInstance,
                              nullptr);
    g_main_window = hwnd;

    if (!d3d12_init(hwnd, win_w, win_h)) {
        MessageBoxW(hwnd, L"D3D12 init failed.", L"Error", MB_OK);
        return 1;
    }

    IMGUI_CHECKVERSION();
    ImGui::CreateContext();
    ImGuiIO& io = ImGui::GetIO();
    io.ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard;
    io.IniFilename = nullptr;

    ImGui_ImplWin32_Init(hwnd);

    ImGui_ImplDX12_InitInfo init_info = {};
    init_info.Device = g_d3d.device;
    init_info.CommandQueue = g_d3d.queue;
    init_info.NumFramesInFlight = 2;
    init_info.RTVFormat = DXGI_FORMAT_R8G8B8A8_UNORM;
    init_info.DSVFormat = DXGI_FORMAT_UNKNOWN;
    init_info.SrvDescriptorHeap = g_d3d.srv_heap;
    init_info.SrvDescriptorAllocFn = [](ImGui_ImplDX12_InitInfo*,
                                        D3D12_CPU_DESCRIPTOR_HANDLE* out_cpu,
                                        D3D12_GPU_DESCRIPTOR_HANDLE* out_gpu) {
        *out_cpu = g_d3d.srv_cpu;
        *out_gpu = g_d3d.srv_gpu;
    };
    init_info.SrvDescriptorFreeFn = [](ImGui_ImplDX12_InitInfo*, D3D12_CPU_DESCRIPTOR_HANDLE,
                                       D3D12_GPU_DESCRIPTOR_HANDLE) {};
    ImGui_ImplDX12_Init(&init_info);

    sync_theme();
    g_language.store(ui::load_language(PRIMARYLANGID(GetUserDefaultUILanguage()) == LANG_CHINESE),
                     std::memory_order_relaxed);
    update_window_title();
    load_fonts();
    init_app(app());
    // --open runs the same folder-scan-and-focus path as a dropped texture or
    // the 选择图片 dialog.
    if (!g_open_path.empty()) {
        if (g_trace) std::fprintf(stderr, "[cli] open=%s\n", g_open_path.c_str());
        open_path(app(), g_open_path);
    }
    if (!g_batch_all_dir.empty()) {
        std::snprintf(app().batch_dir, sizeof(app().batch_dir), "%s", g_batch_all_dir.c_str());
        // --open scans on a worker thread, so the set list is still empty here;
        // the batch starts once the first scan result has been applied.
        g_batch_pending = true;
        g_batch_exit_when_done = true;
    }

    ShowWindow(hwnd, SW_SHOWDEFAULT);
    UpdateWindow(hwnd);
    // Textures and folders can be dropped on the window; WM_DROPFILES routes
    // them through open_path().
    DragAcceptFiles(hwnd, TRUE);

    bool done = false;
    int rendered_frames = 0;
    bool captured = false;
    const double started_at = ImGui::GetTime();
    const int settle_frames = capturing ? (g_capture_frames > 0 ? g_capture_frames : 10) : 0;
    while (!done) {
        MSG msg;
        while (PeekMessage(&msg, nullptr, 0U, 0U, PM_REMOVE)) {
            TranslateMessage(&msg);
            DispatchMessage(&msg);
            if (msg.message == WM_QUIT) done = true;
        }
        if (done) break;

        if (!capturing && g_pending_width > 0 && g_pending_height > 0) {
            d3d12_resize_swapchain(g_pending_width, g_pending_height);
            g_pending_width = 0;
            g_pending_height = 0;
        }

        ImGui_ImplDX12_NewFrame();
        ImGui_ImplWin32_NewFrame();
        ImGui::NewFrame();

        AppState& state = app();
        // Only a batch that actually started may end the run: the flag is set
        // before the deferred start, when nothing is running yet.
        if (g_batch_exit_when_done && g_batch_started &&
            !state.batch_running.load(std::memory_order_relaxed)) {
            {
                std::lock_guard<std::mutex> lock(state.batch_mutex);
                if (!state.batch_message.empty()) {
                    std::fprintf(stderr, "[batch] %s\n", state.batch_message.c_str());
                }
            }
            done = true;
            break;
        }
        process_frames(state);
        schedule_renders(state);
        draw_app(state);
        // A finished worker stays joinable until reap_scan consumes its result.
        if (g_batch_pending && !state.scan_thread.joinable() && !state.scan_next_pending) {
            g_batch_pending = false;
            g_batch_started = true;
            start_batch(state);
        }

        ImGui::Render();

        // Wait for a real preview frame (fonts loaded, first full-quality render
        // finished) so the screenshot is not taken mid-flight.
        const bool capture_now = capturing && !captured && rendered_frames >= settle_frames &&
                                 state.have_image && !state.worker.busy();
        d3d12_render_frame(capture_now ? &g_capture_path : nullptr, static_cast<UINT>(win_w),
                           static_cast<UINT>(win_h));
        ++rendered_frames;
        if (capture_now) {
            captured = true;
            done = true;
        } else if (capturing && rendered_frames >= settle_frames + 600) {
            std::fprintf(stderr, "capture: gave up waiting for a preview frame\n");
            done = true;
        }

        if (g_drag_test_frames > 0 && ImGui::GetTime() > 1.0) {
            static int frames_left = g_drag_test_frames;
            if (frames_left > 0) {
                // Nudge a real setting so the draft-then-full path runs, which
                // is what a slider drag does.
                state.settings.exposure =
                    1.4f + 0.01f * static_cast<float>(frames_left % 7);
                state.dirty = true;
                state.force_render = false;
                --frames_left;
            }
        }

        if (g_exit_after > 0.0 && ImGui::GetTime() - started_at >= g_exit_after) done = true;
    }

    shutdown_gui(app());
    d3d12_shutdown();
    CoUninitialize();
    return 0;
}
