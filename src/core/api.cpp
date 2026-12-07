// SPDX-License-Identifier: MIT
#include "sbp/api.hpp"

#include <algorithm>
#include <filesystem>
#include <fstream>
#include <memory>
#include <string>

#include "sbp/core/log.hpp"
#include "sbp/pbr/detector.hpp"
#include "sbp/pbr/serializer.hpp"
#include "sbp/render/backend.hpp"

namespace fs = std::filesystem;

namespace sbp {

Result<DetectReport> detect_folder(const std::string& root, const DetectOptions& options) {
    const fs::path path(root);
    std::error_code ec;
    if (!fs::exists(path, ec)) {
        return make_error(ErrorCode::NotFound, "path does not exist", root);
    }

    auto profiles = builtin_profiles();
    if (!profiles.ok()) {
        return make_error(profiles.error().code,
                          "cannot load naming profiles: " + profiles.error().message,
                          profiles.error().context);
    }

    std::vector<NamingProfile> selected = std::move(profiles.value());
    if (!options.profile_ids.empty()) {
        std::vector<NamingProfile> filtered;
        for (auto& profile : selected) {
            for (const auto& id : options.profile_ids) {
                if (profile.id == id) {
                    filtered.push_back(std::move(profile));
                    break;
                }
            }
        }
        if (filtered.empty()) {
            std::string requested;
            for (const auto& id : options.profile_ids) requested += id + " ";
            return make_error(ErrorCode::InvalidArgument,
                              "unknown profile requested: " + requested,
                              "detect_folder");
        }
        selected = std::move(filtered);
    }

    Detector detector(std::move(selected), options);
    return detector.detect_tree(path);
}

Result<PreviewResult> render_preview(const PreviewRequest& request,
                                     const BackendSelection& selection) {
    auto backend = create_backend(selection);
    if (!backend.ok()) return backend.error();

    auto prepared = backend.value()->prepare(request.material, request.settings);
    if (!prepared.ok()) return prepared.error();

    auto rendered = backend.value()->render(request.settings);
    if (!rendered.ok()) return rendered.error();

    PreviewResult result = std::move(rendered.value());
    if (!selection.preference.empty() && selection.preference.front() != "cpu" &&
        !backend.value()->is_gpu()) {
        result.stats.fell_back = true;
        result.stats.fallback_reason =
            "GPU backend not available in this build; rendered on the CPU backend";
    }

    if (!request.output_path.empty()) {
        auto written = write_image(result.image, request.output_path);
        if (!written.ok()) {
            return make_error(written.error().code,
                              "cannot write preview: " + written.error().message,
                              request.output_path);
        }
    }
    return result;
}

Result<BatchReport> run_batch(const BatchSpec& spec, const ProgressCallback& on_progress) {
    BatchEngine engine(spec);
    return engine.run(on_progress);
}

}  // namespace sbp
