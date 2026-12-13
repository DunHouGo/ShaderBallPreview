// SPDX-License-Identifier: MIT
//
// Batch engine contract tests (M3):
//   - every material produces exactly one result entry
//   - one broken material never cancels the rest (continue_on_error)
//   - with continue_on_error = false, unscheduled items are reported, not lost
//   - a second run skips 100% of completed outputs, and only complete ones
//   - a truncated leftover output is re-rendered instead of skipped
//   - should_stop cancels scheduling and reports the rest as cancelled
//   - output_beside_material writes {set_name}_preview next to each set

#include <atomic>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <set>
#include <string>
#include <vector>

#include "sbp/api.hpp"
#include "test_scratch.hpp"

namespace fs = std::filesystem;
using sbp::test::scratch_dir;

namespace {

int g_failures = 0;

void check(bool condition, const std::string& what) {
    if (!condition) {
        std::fprintf(stderr, "FAIL: %s\n", what.c_str());
        ++g_failures;
    } else {
        std::printf("ok   : %s\n", what.c_str());
    }
}

sbp::MaterialSet make_set(const std::string& name) {
    sbp::MaterialSet material;
    material.name = name;
    material.id = "id-" + name;
    material.profile_id = "generic";
    material.confidence = 1.0f;
    return material;
}

sbp::MaterialSet make_set_with_map(const std::string& name, const std::string& path) {
    sbp::MaterialSet material = make_set(name);
    sbp::MapBinding binding;
    binding.role = sbp::TextureRole::BaseColor;
    binding.path = path;
    binding.relative_path = fs::path(path).filename().string();
    binding.colorspace = sbp::ColorSpace::Srgb;
    binding.confidence = 1.0f;
    material.maps.push_back(binding);
    return material;
}

struct ProgressLog {
    std::vector<std::size_t> done;
    std::vector<std::string> names;
};

}  // namespace

int main() {
    const fs::path work = scratch_dir("sbp_batch_test");
    std::error_code ec;
    fs::remove_all(work, ec);
    fs::create_directories(work / "out", ec);

    sbp::BatchSpec spec;
    spec.settings.width = 64;
    spec.settings.height = 64;
    spec.settings.spp = 2;
    spec.output_dir = (work / "out").string();
    spec.workers = 4;
    spec.backend.preference = {"cpu"};

    for (int i = 0; i < 28; ++i) {
        char name[32];
        std::snprintf(name, sizeof(name), "set_%02d", i);
        spec.materials.push_back(make_set(name));
    }

    // ---- happy path
    ProgressLog log;
    bool total_ok = true;
    auto report = sbp::run_batch(spec, [&](std::size_t done, std::size_t total,
                                           const sbp::BatchItemResult& item) {
        log.done.push_back(done);
        log.names.push_back(item.set_name);
        if (total != spec.materials.size()) total_ok = false;
    });
    check(total_ok, "progress reports the total item count");
    check(report.ok(), "batch run returns a report");
    if (!report.ok()) return 1;
    const auto& first = report.value();
    check(first.items.size() == spec.materials.size(),
          "every material produces exactly one result entry");
    check(first.succeeded == spec.materials.size(), "all materials render");
    check(first.failed == 0, "no failures on a healthy batch");
    check(log.done.size() == spec.materials.size(), "progress fires once per material");
    bool monotonic = true;
    for (std::size_t i = 0; i < log.done.size(); ++i) {
        if (log.done[i] != i + 1) monotonic = false;
    }
    check(monotonic, "progress counters are sequential (no interleaved callbacks)");
    check(first.peak_rss_bytes > 0, "peak RSS is reported");
    check(first.throughput_per_s > 0.0, "throughput is reported");

    bool all_files_exist = true;
    bool all_items_ok = true;
    for (const auto& item : first.items) {
        if (!item.ok || item.skipped) all_items_ok = false;
        if (!fs::exists(item.output_path)) all_files_exist = false;
        if (item.stats.backend != "cpu") all_items_ok = false;
    }
    check(all_items_ok, "each item records the backend that rendered it");
    check(all_files_exist, "each item wrote its output file");

    // ---- resume: the second run must skip everything
    auto second = sbp::run_batch(spec);
    check(second.ok(), "second run returns a report");
    if (second.ok()) {
        check(second.value().skipped == spec.materials.size(), "second run skips 100% of outputs");
        check(second.value().succeeded == 0, "second run renders nothing new");
    }

    // ---- a truncated leftover must be re-rendered, not skipped
    {
        const fs::path truncated = fs::path(first.items.front().output_path);
        {
            std::FILE* fh = std::fopen(truncated.string().c_str(), "wb");
            if (fh != nullptr) {
                std::fputs("bad", fh);
                std::fclose(fh);
            }
        }
        auto third = sbp::run_batch(spec);
        bool rerendered = false;
        if (third.ok()) {
            for (const auto& item : third.value().items) {
                if (item.output_path == truncated.string()) {
                    rerendered = item.ok && !item.skipped;
                }
            }
        }
        check(rerendered, "a truncated PNG is re-rendered instead of skipped");
    }

    // ---- error isolation: 1 corrupt texture + 1 missing path among good sets
    {
        const fs::path corrupt = work / "corrupt.png";
        {
            std::FILE* fh = std::fopen(corrupt.string().c_str(), "wb");
            if (fh != nullptr) {
                std::fputs("this is not a png", fh);
                std::fclose(fh);
            }
        }
        sbp::BatchSpec mixed = spec;
        mixed.output_dir = (work / "out_mixed").string();
        mixed.max_in_flight = 0;
        mixed.materials.clear();
        for (int i = 0; i < 10; ++i) {
            char name[32];
            std::snprintf(name, sizeof(name), "good_%02d", i);
            mixed.materials.push_back(make_set(name));
        }
        mixed.materials.push_back(make_set_with_map("corrupt_map", corrupt.string()));
        mixed.materials.push_back(
            make_set_with_map("missing_map", (work / "nope" / "gone.png").string()));

        auto mixed_report = sbp::run_batch(mixed);
        check(mixed_report.ok(), "mixed batch returns a report");
        if (mixed_report.ok()) {
            const auto& r = mixed_report.value();
            check(r.items.size() == mixed.materials.size(),
                  "failed materials still appear in the report");
            check(r.succeeded == 10, "the ten healthy materials succeed despite two bad ones");
            check(r.failed == 2, "both broken materials are reported as failures");
            bool has_codes = true;
            for (const auto& item : r.items) {
                if (!item.ok && item.error.ok()) has_codes = false;
            }
            check(has_codes, "every failure carries an error code and message");
        }
    }

    // ---- stop-on-error: no material may vanish from the report
    {
        sbp::BatchSpec strict = spec;
        strict.output_dir = (work / "out_strict").string();
        strict.continue_on_error = false;
        strict.skip_existing = false;
        strict.workers = 1;
        strict.materials.clear();
        strict.materials.push_back(
            make_set_with_map("broken_first", (work / "nope" / "gone.png").string()));
        for (int i = 0; i < 12; ++i) {
            char name[32];
            std::snprintf(name, sizeof(name), "late_%02d", i);
            strict.materials.push_back(make_set(name));
        }

        auto strict_report = sbp::run_batch(strict);
        check(strict_report.ok(), "stop-on-error batch returns a report");
        if (strict_report.ok()) {
            const auto& r = strict_report.value();
            check(r.items.size() == strict.materials.size(),
                  "stop-on-error still reports one entry per material");
            std::size_t cancelled = 0;
            std::size_t failed = 0;
            for (const auto& item : r.items) {
                if (item.ok) continue;
                ++failed;
                if (item.error.code == sbp::ErrorCode::Cancelled) ++cancelled;
            }
            check(failed == r.items.size(), "the run stops before the healthy tail");
            check(cancelled == r.items.size() - 1,
                  "unscheduled materials are marked Cancelled rather than dropped");
        }
    }

    // ---- should_stop (interactive cancel): stops scheduling, keeps the report
    {
        sbp::BatchSpec cancel_spec = spec;
        cancel_spec.output_dir = (work / "out_cancel").string();
        cancel_spec.skip_existing = false;
        cancel_spec.workers = 1;
        cancel_spec.materials.clear();
        for (int i = 0; i < 6; ++i) {
            sbp::MaterialSet material = make_set("cancel_" + std::to_string(i));
            material.id = "id-cancel-" + std::to_string(i);
            cancel_spec.materials.push_back(material);
        }

        // One worker polls before each item: the first poll (0) schedules item
        // 0, the second (1) cancels, so exactly one material is attempted.
        std::atomic<int> polls{0};
        cancel_spec.should_stop = [&polls] { return polls.fetch_add(1) >= 1; };

        auto cancel_report = sbp::run_batch(cancel_spec);
        check(cancel_report.ok(), "cancelled batch still returns a report");
        if (cancel_report.ok()) {
            const auto& r = cancel_report.value();
            check(r.items.size() == cancel_spec.materials.size(),
                  "cancelled batch keeps one entry per material");
            check(r.succeeded == 1, "should_stop stops after the first scheduled item");
            check(r.cancelled == 5, "unscheduled entries are counted as cancelled");
            check(r.failed == 5, "cancelled entries stay inside failed (no silent loss)");
            std::size_t not_started = 0;
            for (const auto& item : r.items) {
                if (!item.ok && item.error.code == sbp::ErrorCode::Cancelled &&
                    item.error.message.find("cancelled") != std::string::npos) {
                    ++not_started;
                }
            }
            check(not_started == 5, "the report says the run was cancelled, not that it broke");
        }
    }

    // ---- name collisions across folders must not overwrite each other
    {
        sbp::BatchSpec collide = spec;
        collide.output_dir = (work / "out_collide").string();
        collide.skip_existing = false;
        collide.workers = 1;
        collide.materials.clear();
        for (int i = 0; i < 3; ++i) {
            sbp::MaterialSet material = make_set("wood");
            material.id = "id-wood-" + std::to_string(i);
            collide.materials.push_back(material);
        }

        auto collide_report = sbp::run_batch(collide);
        check(collide_report.ok(), "collision batch returns a report");
        if (collide_report.ok()) {
            const auto& r = collide_report.value();
            std::set<std::string> paths;
            for (const auto& item : r.items) paths.insert(item.output_path);
            check(paths.size() == collide.materials.size(),
                  "same-name sets get distinct output paths");
            bool all_exist = true;
            for (const auto& path : paths) {
                if (!fs::exists(path)) all_exist = false;
            }
            check(all_exist, "every collision-resolved output exists on disk");
            check(r.succeeded == collide.materials.size(),
                  "collisions do not turn into failures");
            bool warned = false;
            for (const auto& warning : r.warnings) {
                if (warning.find("name-collision") != std::string::npos) warned = true;
            }
            check(warned, "output-name collisions are reported as warnings");
            collide.skip_existing = true;
            auto unchanged = sbp::run_batch(collide);
            check(unchanged.ok() && unchanged.value().skipped == 3,
                  "unchanged collision group resumes all outputs");
            collide.materials.erase(collide.materials.begin() + 1);
            auto reduced = sbp::run_batch(collide);
            check(reduced.ok() && reduced.value().items[0].skipped && reduced.value().succeeded == 1,
                  "C renders again when it takes B's ordinal");
            std::swap(collide.materials[0], collide.materials[1]);
            auto reordered = sbp::run_batch(collide);
            check(reordered.ok() && reordered.value().succeeded == 2,
                  "swapping owners invalidates both slots");
            collide.materials.erase(collide.materials.begin());
            auto single = sbp::run_batch(collide);
            check(single.ok() && single.value().succeeded == 1,
                  "last remaining set cannot reuse another owner's unsuffixed image");
            const auto& image = r.items.front().output_path;
            std::ofstream(image, std::ios::binary | std::ios::app) << "changed";
            auto changed = sbp::run_batch(collide);
            check(changed.ok() && changed.value().succeeded == 1,
                  "modified image with intact signature is rendered again");
            check(fs::remove(image + ".sbp-owner", ec), "remove owner record from test output");
            auto legacy = sbp::run_batch(collide);
            check(legacy.ok() && legacy.value().succeeded == 1,
                  "legacy image without ownership metadata is rendered again");
        }
    }

    // ---- output_beside_material: one preview next to each .pbr.json
    {
        const fs::path beside_a = work / "beside_a";
        const fs::path beside_b = work / "beside_b";
        fs::create_directories(beside_a, ec);
        fs::create_directories(beside_b, ec);

        sbp::BatchSpec beside = spec;
        beside.output_dir.clear();  // meaningless when writing beside the material
        beside.output_beside_material = true;
        beside.skip_existing = false;
        beside.workers = 1;
        beside.materials.clear();
        for (const fs::path& dir : {beside_a, beside_b}) {
            sbp::MaterialSet material = make_set("wood");
            material.source_dir = dir.string();
            beside.materials.push_back(material);
        }

        auto beside_report = sbp::run_batch(beside);
        check(beside_report.ok(), "beside batch returns a report");
        if (beside_report.ok()) {
            const auto& r = beside_report.value();
            check(r.succeeded == 2, "beside batch renders every set");
            std::set<fs::path> parents;
            bool named = true;
            for (const auto& item : r.items) {
                const fs::path out(item.output_path);
                parents.insert(out.parent_path());
                if (out.filename() != "wood_preview.png") named = false;
            }
            check(named, "beside outputs use the default {set_name}_preview name");
            check(parents.size() == 2, "equal set names keep their own folder");
        }
    }

    fs::remove_all(work, ec);
    if (g_failures == 0) {
        std::printf("\nall batch checks passed\n");
        return 0;
    }
    std::fprintf(stderr, "\n%d check(s) failed\n", g_failures);
    return 1;
}
