// SPDX-License-Identifier: MIT
#include "sbp/batch/batch.hpp"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <filesystem>
#include <mutex>
#include <thread>
#include <vector>

#include "sbp/core/log.hpp"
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
    replace_all("{set_name}", set.name.empty() ? "material" : set.name);
    replace_all("{w}", std::to_string(settings.width));
    replace_all("{h}", std::to_string(settings.height));
    replace_all("{profile}", set.profile_id.empty() ? "generic" : set.profile_id);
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

}  // namespace

BatchEngine::BatchEngine(BatchSpec spec) : spec_(std::move(spec)) {}

Result<BatchReport> BatchEngine::run(const ProgressCallback& on_progress) const {
    ScopedTimer total_timer;
    BatchReport report;

    if (spec_.materials.empty()) {
        report.total_ms = 0.0;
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

    unsigned workers = spec_.workers;
    if (workers == 0) {
        workers = std::min(4u, std::max(1u, std::thread::hardware_concurrency()));
    }
    workers = static_cast<unsigned>(std::min<std::size_t>(workers, count));

    std::atomic<std::size_t> next{0};
    std::atomic<std::size_t> done{0};
    std::mutex report_mutex;

    auto worker = [&]() {
        // One backend per worker: backend instances are not thread-safe.
        auto backend = create_backend(spec_.backend);
        for (;;) {
            const std::size_t index = next.fetch_add(1);
            if (index >= count) break;

            const MaterialSet& material = spec_.materials[index];
            BatchItemResult item;
            item.set_id = material.id;
            item.set_name = material.name;
            ScopedTimer item_timer;

            if (backend.ok()) {
                std::string file = format_name(spec_.filename_pattern, material,
                                               spec_.settings);
                // The pattern may already carry an extension; never double it up.
                if (!fs::path(file).has_extension()) file += extension_for(spec_.format);
                const fs::path out_path = fs::path(spec_.output_dir) / file;
                item.output_path = out_path.string();

                std::error_code exists_ec;
                if (spec_.skip_existing && fs::exists(out_path, exists_ec)) {
                    item.ok = true;
                    item.skipped = true;
                } else {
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
                            }
                        }
                        backend.value()->release_material();
                    }
                }
            } else {
                item.error = backend.error();
            }

            item.elapsed_ms = item_timer.elapsed_ms();
            {
                std::lock_guard<std::mutex> lock(report_mutex);
                report.items[index] = item;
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
            if (on_progress) on_progress(finished, count, item);
            if (!item.ok && !spec_.continue_on_error) break;
        }
    };

    std::vector<std::thread> pool;
    pool.reserve(workers);
    for (unsigned i = 0; i < workers; ++i) pool.emplace_back(worker);
    for (auto& thread : pool) thread.join();

    report.total_ms = total_timer.elapsed_ms();
    // Throughput counts only freshly rendered images: skipped entries did no work.
    report.throughput_per_s =
        report.total_ms > 0.0
            ? static_cast<double>(report.succeeded) / (report.total_ms / 1000.0)
            : 0.0;
    return report;
}

}  // namespace sbp
