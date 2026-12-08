// SPDX-License-Identifier: MIT
#include "sbp/batch/batch.hpp"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <set>
#include <string>
#include <thread>
#include <vector>

#if defined(__APPLE__) || defined(__linux__)
#include <sys/resource.h>
#elif defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <psapi.h>
#endif

#include "sbp/core/log.hpp"
#include "sbp/core/paths.hpp"
#include "sbp/pbr/serializer.hpp"

namespace fs = std::filesystem;

namespace sbp {

namespace {

std::string format_name(const std::string& pattern, const MaterialSet& set,
                        const RenderSettings& settings) {
    std::string out = pattern;
    auto replace_all = [&](const std::string& needle, const std::string& value) {
        std::size_t pos = 0;
        while ((pos = out.find(needle, pos)) != std::string::npos) {
            out.replace(pos, needle.size(), value);
            pos += value.size();
        }
    };
    // The set name is UTF-8 (it may come from a CJK folder) but the result is a
    // native path handed to std::ofstream, which takes ANSI on Windows.
    replace_all("{set_name}", set.name.empty() ? "material" : utf8_to_native(set.name));
    replace_all("{w}", std::to_string(settings.width));
    replace_all("{h}", std::to_string(settings.height));
    replace_all("{profile}", set.profile_id.empty() ? "generic" : utf8_to_native(set.profile_id));
    return out;
}

std::string extension_for(OutputFormat format) {
    switch (format) {
        case OutputFormat::Jpeg: return ".jpg";
        case OutputFormat::Exr: return ".exr";
        case OutputFormat::Png: break;
    }
    return ".png";
}

/// Different folders routinely share a display name ("wood", "brick", "concrete"),
/// so `{set_name}_{w}x{h}.png` silently made later sets overwrite earlier ones.
/// Only the colliding names get a suffix, which keeps every non-colliding output
/// path — and therefore resume behaviour — byte-identical to before.
std::string disambiguate_name(const std::string& file, const MaterialSet& material,
                              std::size_t index, std::set<std::string>& used) {
    const fs::path path(file);
    const std::string ext = path.extension().string();
    const std::string stem = path.stem().string();
    const fs::path dir = path.parent_path();
    const std::string tag =
        material.id.size() >= 8 ? material.id.substr(0, 8) : std::to_string(index + 1);

    std::string candidate = (dir / (stem + "_" + tag + ext)).string();
    unsigned salt = 2;
    while (!used.insert(candidate).second) {
        candidate = (dir / (stem + "_" + tag + "_" + std::to_string(salt) + ext)).string();
        ++salt;
    }
    return candidate;
}

/// A resumed run must not skip a file that a previous crash left truncated.
/// Cheap checks only: readable size, plus the PNG signature when applicable.
bool existing_output_looks_complete(const fs::path& path) {
    std::error_code ec;
    const std::uintmax_t size = fs::file_size(path, ec);
    if (ec || size < 8) return false;

    std::string ext = path.extension().string();
    for (char& c : ext) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    if (ext == ".png") {
        constexpr unsigned char kSignature[8] = {0x89, 'P', 'N', 'G', '\r', '\n', 0x1A, '\n'};
        unsigned char header[8] = {};
        std::ifstream in(path, std::ios::binary);
        if (!in) return false;
        in.read(reinterpret_cast<char*>(header), 8);
        if (in.gcount() != 8) return false;
        return std::memcmp(header, kSignature, 8) == 0;
    }
    return true;
}

/// Bounds how many materials are prepared (and therefore resident) at once.
class InFlightGate {
public:
    explicit InFlightGate(std::size_t permits) : permits_(permits == 0 ? 1 : permits) {}
    InFlightGate(const InFlightGate&) = delete;
    InFlightGate& operator=(const InFlightGate&) = delete;

    void acquire() {
        std::unique_lock<std::mutex> lock(mutex_);
        ready_.wait(lock, [this] { return used_ < permits_; });
        ++used_;
    }
    void release() {
        {
            std::lock_guard<std::mutex> lock(mutex_);
            if (used_ > 0) --used_;
        }
        ready_.notify_one();
    }

private:
    std::size_t permits_;
    std::size_t used_ = 0;
    std::mutex mutex_;
    std::condition_variable ready_;
};

class GateGuard {
public:
    explicit GateGuard(InFlightGate& gate) : gate_(gate) { gate_.acquire(); }
    GateGuard(const GateGuard&) = delete;
    GateGuard& operator=(const GateGuard&) = delete;
    ~GateGuard() { gate_.release(); }

private:
    InFlightGate& gate_;
};

std::uint64_t peak_rss_bytes() {
#if defined(__APPLE__)
    struct rusage usage {};
    if (getrusage(RUSAGE_SELF, &usage) == 0) {
        return static_cast<std::uint64_t>(usage.ru_maxrss);   // bytes on macOS
    }
#elif defined(__linux__)
    struct rusage usage {};
    if (getrusage(RUSAGE_SELF, &usage) == 0) {
        return static_cast<std::uint64_t>(usage.ru_maxrss) * 1024ull;   // KiB on Linux
    }
#elif defined(_WIN32)
    PROCESS_MEMORY_COUNTERS counters{};
    if (::GetProcessMemoryInfo(::GetCurrentProcess(), &counters, sizeof(counters)) != 0) {
        return static_cast<std::uint64_t>(counters.PeakWorkingSetSize);
    }
#endif
    return 0;
}

}  // namespace

BatchEngine::BatchEngine(BatchSpec spec) : spec_(std::move(spec)) {}

Result<BatchReport> BatchEngine::run(const ProgressCallback& on_progress) const {
    ScopedTimer total_timer;
    BatchReport report;

    if (spec_.materials.empty()) {
        report.total_ms = 0.0;
        report.peak_rss_bytes = peak_rss_bytes();
        return report;
    }
    if (spec_.output_dir.empty()) {
        return make_error(ErrorCode::InvalidArgument, "batch has no output_dir", "BatchEngine");
    }

    std::error_code ec;
    fs::create_directories(spec_.output_dir, ec);
    if (ec) {
        return make_error(ErrorCode::IoError, "cannot create output directory", spec_.output_dir);
    }

    const std::size_t count = spec_.materials.size();
    report.items.resize(count);
    // Pre-fill identity fields so every material is addressable even when the
    // run stops early (continue_on_error = false).
    std::set<std::string> used_names;
    for (std::size_t i = 0; i < count; ++i) {
        const MaterialSet& material = spec_.materials[i];
        BatchItemResult& item = report.items[i];
        item.set_id = material.id;
        item.set_name = material.name;
        std::string file = format_name(spec_.filename_pattern, material, spec_.settings);
        if (!fs::path(file).has_extension()) file += extension_for(spec_.format);
        if (!used_names.insert(file).second) {
            const std::string unique = disambiguate_name(file, material, i, used_names);
            report.warnings.push_back("name-collision: " + item.set_name + " -> " + unique);
            file = unique;
        }
        item.output_path = (fs::path(spec_.output_dir) / file).string();
    }

    unsigned workers = spec_.workers;
    if (workers == 0) {
        workers = std::min(4u, std::max(1u, std::thread::hardware_concurrency()));
    }
    workers = static_cast<unsigned>(std::min<std::size_t>(workers, count));

    std::size_t in_flight_limit = spec_.max_in_flight;
    if (in_flight_limit == 0 || in_flight_limit > workers) in_flight_limit = workers;
    InFlightGate gate(in_flight_limit);

    std::atomic<std::size_t> next{0};
    std::atomic<std::size_t> done{0};
    std::atomic<bool> stop{false};
    std::mutex report_mutex;
    std::mutex progress_mutex;
    std::vector<std::uint8_t> scheduled(count, 0);

    auto worker = [&]() {
        // One backend per worker: backend instances are not thread-safe.
        std::string fallback_reason;
        auto backend = create_backend(spec_.backend, &fallback_reason);

        for (;;) {
            // continue_on_error = false stops scheduling further work, but items
            // already handed to other workers still finish and report.
            if (!spec_.continue_on_error && stop.load(std::memory_order_relaxed)) break;
            const std::size_t index = next.fetch_add(1);
            if (index >= count) break;

            const MaterialSet& material = spec_.materials[index];
            BatchItemResult& item = report.items[index];
            ScopedTimer item_timer;
            bool failed = false;

            {
                std::lock_guard<std::mutex> lock(report_mutex);
                scheduled[index] = 1;
            }

            if (!backend.ok()) {
                item.error = backend.error();
                failed = true;
            } else {
                const fs::path out_path(item.output_path);
                std::error_code exists_ec;
                if (spec_.skip_existing && fs::exists(out_path, exists_ec) &&
                    existing_output_looks_complete(out_path)) {
                    item.ok = true;
                    item.skipped = true;
                } else {
                    GateGuard guard(gate);
                    auto prepared = backend.value()->prepare(material, spec_.settings);
                    if (!prepared.ok()) {
                        item.error = prepared.error();
                    } else {
                        auto rendered = backend.value()->render(spec_.settings);
                        if (!rendered.ok()) {
                            item.error = rendered.error();
                        } else {
                            auto written = write_image(rendered.value().image,
                                                       out_path.string());
                            if (!written.ok()) {
                                item.error = written.error();
                            } else {
                                item.ok = true;
                                item.stats = rendered.value().stats;
                                if (!backend.value()->is_gpu() && !fallback_reason.empty()) {
                                    item.stats.fell_back = true;
                                    item.stats.fallback_reason = fallback_reason;
                                }
                            }
                        }
                        backend.value()->release_material();
                    }
                }
                if (!item.ok) failed = true;
            }

            item.elapsed_ms = item_timer.elapsed_ms();
            {
                std::lock_guard<std::mutex> lock(report_mutex);
                if (item.ok) {
                    if (item.skipped) ++report.skipped;
                    else ++report.succeeded;
                } else {
                    ++report.failed;
                }
                report.peak_vram_bytes =
                    std::max(report.peak_vram_bytes, item.stats.vram_bytes);
            }

            const std::size_t finished = done.fetch_add(1) + 1;
            if (on_progress) {
                // Serialised: the callback may format lines or push to a queue.
                std::lock_guard<std::mutex> lock(progress_mutex);
                on_progress(finished, count, item);
            }
            if (failed && !spec_.continue_on_error) stop.store(true);
        }
    };

    std::vector<std::thread> pool;
    pool.reserve(workers);
    for (unsigned i = 0; i < workers; ++i) pool.emplace_back(worker);
    for (auto& thread : pool) thread.join();

    // Items that were never picked up still get exactly one entry, flagged as
    // cancelled rather than silently missing from the report.
    for (std::size_t i = 0; i < count; ++i) {
        if (scheduled[i] != 0) continue;
        BatchItemResult& item = report.items[i];
        item.ok = false;
        item.error = make_error(ErrorCode::Cancelled,
                                "not started: the batch stopped after an earlier failure",
                                item.output_path);
        ++report.failed;
    }

    report.total_ms = total_timer.elapsed_ms();
    // Throughput counts only freshly rendered images: skipped entries did no work.
    report.throughput_per_s =
        report.total_ms > 0.0
            ? static_cast<double>(report.succeeded) / (report.total_ms / 1000.0)
            : 0.0;
    report.peak_rss_bytes = peak_rss_bytes();
    return report;
}

}  // namespace sbp
