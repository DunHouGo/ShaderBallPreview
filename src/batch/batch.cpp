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
#include "sbp/render/output_name.hpp"

namespace fs = std::filesystem;

namespace sbp {

namespace {

/// Different folders routinely share a display name ("wood", "brick", "concrete"),
/// so `{set_name}_preview{ext}` silently made later sets overwrite earlier ones.
/// Only the colliding names get a suffix, keeping other paths unchanged.
///
/// Resolution happens in path space, not name space: two sets may legitimately
/// produce the same file name in different folders when output_beside_material
/// is set, and only the full path decides whether they collide.
std::string disambiguate_path(const fs::path& dir, const std::string& file,
                              const MaterialSet& material, std::size_t index,
                              std::set<std::string>& used) {
    const fs::path path = path_from_utf8(file);
    const std::string ext = path_utf8(path.extension());
    const std::string stem = path_utf8(path.stem());

    // Ordinal suffixes are what a person expects to see next to a preview
    // (wood_preview_2.png); the set id only steps in when the folder already
    // has thousands of same-named files and the ordinal walk gives up.
    unsigned salt = 2;
    std::string candidate = path_utf8(dir / path_from_utf8(stem + "_" + std::to_string(salt) + ext));
    while (!used.insert(candidate).second) {
        if (salt > 999) {
            const std::string tag =
                material.id.size() >= 8 ? material.id.substr(0, 8) : std::to_string(index + 1);
            candidate = path_utf8(dir / path_from_utf8(stem + "_" + tag + ext));
            if (used.insert(candidate).second) break;
            candidate = path_utf8(dir / path_from_utf8(stem + "_" + tag + "_" +
                                                       std::to_string(salt) + ext));
            ++salt;
            continue;
        }
        ++salt;
        candidate = path_utf8(dir / path_from_utf8(stem + "_" + std::to_string(salt) + ext));
    }
    return candidate;
}

/// A resumed run must not skip a file that a previous crash left truncated.
/// Cheap checks only: readable size, plus container signatures when applicable.
bool existing_output_looks_complete(const fs::path& path) {
    std::error_code ec;
    const std::uintmax_t size = fs::file_size(path, ec);
    if (ec || size < 12) return false;

    std::string ext = path_utf8(path.extension());
    for (char& c : ext) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    constexpr unsigned char kPngSignature[8] = {0x89, 'P', 'N', 'G', '\r', '\n', 0x1A, '\n'};
    constexpr unsigned char kWebpSignature[12] = {'R', 'I', 'F', 'F', 0, 0, 0, 0,
                                                  'W', 'E', 'B', 'P'};
    unsigned char header[12] = {};
    std::ifstream in(path, std::ios::binary);
    if (!in) return false;
    if (ext == ".png") {
        in.read(reinterpret_cast<char*>(header), 8);
        if (in.gcount() != 8) return false;
        return std::memcmp(header, kPngSignature, 8) == 0;
    }
    if (ext == ".webp") {
        in.read(reinterpret_cast<char*>(header), 12);
        if (in.gcount() != 12) return false;
        // Bytes 4..7 are the little-endian RIFF payload size and vary.
        return std::memcmp(header, kWebpSignature, 4) == 0 &&
               std::memcmp(header + 8, kWebpSignature + 8, 4) == 0;
    }
    return true;
}

// Ordinals can change across runs, including the unsuffixed first slot. Bind
// each owner record to the actual image so a separate export invalidates it.
std::string owner_record(const MaterialSet& material, std::uint64_t fingerprint) {
    std::string record = std::to_string(fingerprint) + "\n";
    auto append = [&](const std::string& value) {
        record += std::to_string(value.size()) + ":" + value;
    };
    append(material.id);
    append(material.source_dir);
    append(material.name);
    for (const auto& map : material.maps) append(map.path);
    return record;
}

bool matches_owner(const fs::path& path, const MaterialSet& material) {
    std::ifstream in(fs::path(path) += ".sbp-owner", std::ios::binary);
    if (!in || !existing_output_looks_complete(path)) return false;
    auto hash = file_fingerprint(path);
    if (!hash.ok()) return false;
    const auto expected = owner_record(material, hash.value());
    std::string actual(expected.size(), '\0');
    return in.read(actual.data(), static_cast<std::streamsize>(actual.size())) &&
           actual == expected && in.peek() == std::char_traits<char>::eof();
}

bool save_owner(const fs::path& path, const MaterialSet& material) {
    auto hash = file_fingerprint(path);
    if (!hash.ok()) return false;
    std::ofstream out(fs::path(path) += ".sbp-owner", std::ios::binary);
    out << owner_record(material, hash.value());
    out.close();
    return out.good();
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
    const bool beside = spec_.output_beside_material;
    if (!beside && spec_.output_dir.empty()) {
        return make_error(ErrorCode::InvalidArgument, "batch has no output_dir", "BatchEngine");
    }

    std::error_code ec;
    if (!beside) {
        fs::create_directories(path_from_utf8(spec_.output_dir), ec);
        if (ec) {
            return make_error(ErrorCode::IoError, "cannot create output directory",
                              spec_.output_dir);
        }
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
        OutputNameFields fields;
        fields.set_name = material.name;
        fields.profile_id = material.profile_id;
        fields.tag = spec_.tag;
        fields.git_sha = spec_.git_sha;
        fields.width = spec_.settings.width;
        fields.height = spec_.settings.height;
        fields.extension = std::string(output_format_extension(spec_.format));
        std::string file = format_output_name(spec_.filename_pattern, fields);
        if (!path_from_utf8(file).has_extension()) {
            file += fields.extension;
        }
        // Collisions are decided on the full output path, so two sets that share
        // a name in different folders keep their own preview when writing beside
        // the material.
        const fs::path dir = (beside && !material.source_dir.empty())
                                 ? path_from_utf8(material.source_dir)
                                 : path_from_utf8(spec_.output_dir);
        if (!used_names.insert(path_utf8(dir / path_from_utf8(file))).second) {
            const std::string unique = disambiguate_path(dir, file, material, i, used_names);
            report.warnings.push_back("name-collision: " + item.set_name + " -> " + unique);
            item.output_path = unique;
        } else {
            item.output_path = path_utf8(dir / path_from_utf8(file));
        }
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
            // A stop request -- external (should_stop) or continue_on_error =
            // false after a failure -- stops scheduling further work, but items
            // already handed to other workers still finish and report.
            if (stop.load(std::memory_order_relaxed)) break;
            if (spec_.should_stop && spec_.should_stop()) {
                stop.store(true, std::memory_order_relaxed);
                break;
            }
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
                const fs::path out_path = path_from_utf8(item.output_path);
                if (spec_.skip_existing && matches_owner(out_path, material)) {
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
                                                       item.output_path);
                            if (!written.ok()) {
                                item.error = written.error();
                            } else {
                                item.ok = true;
                                if (!save_owner(out_path, material)) {
                                    std::lock_guard<std::mutex> lock(report_mutex);
                                    report.warnings.push_back("cannot save resume metadata: " + item.output_path);
                                }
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
    // cancelled rather than silently missing from the report. They stay inside
    // `failed` (the run did not deliver them) but `cancelled` separates "we
    // stopped" from "it broke", and the message names the reason.
    const bool user_cancel = spec_.should_stop && spec_.should_stop();
    for (std::size_t i = 0; i < count; ++i) {
        if (scheduled[i] != 0) continue;
        BatchItemResult& item = report.items[i];
        item.ok = false;
        item.error = make_error(ErrorCode::Cancelled,
                                user_cancel ? "not started: the batch was cancelled"
                                            : "not started: the batch stopped after an earlier failure",
                                item.output_path);
        ++report.failed;
        ++report.cancelled;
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
