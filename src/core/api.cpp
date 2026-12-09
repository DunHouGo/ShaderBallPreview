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

    Detector detector(options);
    return detector.detect_tree(path);
}

Result<PreviewResult> render_preview(const PreviewRequest& request,
                                     const BackendSelection& selection) {
    std::string fallback_reason;
    auto backend = create_backend(selection, &fallback_reason);
    if (!backend.ok()) return backend.error();

    auto prepared = backend.value()->prepare(request.material, request.settings);
    if (!prepared.ok()) return prepared.error();

    auto rendered = backend.value()->render(request.settings);
    if (!rendered.ok()) return rendered.error();

    PreviewResult result = std::move(rendered.value());
    if (!backend.value()->is_gpu() && !fallback_reason.empty()) {
        result.stats.fell_back = true;
        result.stats.fallback_reason = fallback_reason;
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
