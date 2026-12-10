// SPDX-License-Identifier: MIT
#include "sbp/pbr/serializer.hpp"

#include <cerrno>
#include <chrono>
#include <cstdio>
#include <fstream>
#include <system_error>

#include "nlohmann/json.hpp"
#include "sbp/api.hpp"
#include "sbp/core/log.hpp"
#include "sbp/core/paths.hpp"

namespace fs = std::filesystem;
using json = nlohmann::json;

namespace sbp {

namespace {

constexpr int kSchemaVersion = 1;

std::int64_t now_epoch() {
    return static_cast<std::int64_t>(
        std::chrono::duration_cast<std::chrono::seconds>(
            std::chrono::system_clock::now().time_since_epoch())
            .count());
}

std::string iso8601(std::int64_t epoch) {
    const std::time_t t = static_cast<std::time_t>(epoch);
    std::tm tm{};
#if defined(_WIN32)
    gmtime_s(&tm, &t);
#else
    gmtime_r(&t, &tm);
#endif
    char buffer[32] = {0};
    std::strftime(buffer, sizeof(buffer), "%Y-%m-%dT%H:%M:%SZ", &tm);
    return buffer;
}

std::uint64_t fnv1a(const std::uint8_t* data, std::size_t size, std::uint64_t seed) {
    std::uint64_t hash = seed;
    for (std::size_t i = 0; i < size; ++i) {
        hash ^= data[i];
        hash *= 1099511628211ull;
    }
    return hash;
}

}  // namespace

Result<std::uint64_t> file_fingerprint(const fs::path& path) {
    std::error_code ec;
    const auto size = fs::file_size(path, ec);
    if (ec) return make_error(ErrorCode::NotFound, "cannot stat file", path_utf8(path));

    std::ifstream in(path, std::ios::binary);
    if (!in) return make_error(ErrorCode::IoError, "cannot open file", path_utf8(path));

    // Sample up to three 64 KiB blocks: head, middle, tail. Enough to detect edits
    // without reading multi-megabyte textures on every batch run.
    constexpr std::size_t kBlock = 64 * 1024;
    std::vector<std::uint8_t> buffer(kBlock);
    std::uint64_t hash = 1469598103934665603ull ^ size;

    auto read_at = [&](std::uint64_t offset) {
        in.clear();
        in.seekg(static_cast<std::streamoff>(offset), std::ios::beg);
        in.read(reinterpret_cast<char*>(buffer.data()), static_cast<std::streamsize>(kBlock));
        const auto got = static_cast<std::size_t>(in.gcount());
        if (got > 0) hash = fnv1a(buffer.data(), got, hash);
    };
    read_at(0);
    if (size > kBlock * 3) {
        read_at(size / 2 - kBlock / 2);
        read_at(size - kBlock);
    }
    return hash;
}

namespace {

TextureFingerprint fingerprint_of(const fs::path& absolute, const std::string& relative) {
    TextureFingerprint fp;
    fp.relative_path = relative;
    std::error_code ec;
    fp.size = fs::file_size(absolute, ec);
    const auto mtime = fs::last_write_time(absolute, ec);
    if (!ec) {
        fp.mtime_ns = static_cast<std::int64_t>(
            std::chrono::duration_cast<std::chrono::nanoseconds>(mtime.time_since_epoch()).count());
    }
    auto hash = file_fingerprint(absolute);
    fp.hash64 = hash.ok() ? hash.value() : 0;
    return fp;
}

json set_to_json(const MaterialSet& set, const SerializeOptions& options) {
    json doc;
    doc["schema_version"] = kSchemaVersion;
    doc["generator"] = {{"name", kProjectName}, {"version", kVersion}};
    doc["detected_at"] = iso8601(set.detected_at_epoch != 0 ? set.detected_at_epoch : now_epoch());

    // source_dir is stored as "." when the sidecar sits inside the set folder,
    // which keeps the committed sidecar portable across machines.
    std::string source_dir = set.source_dir;
    std::error_code dir_ec;
    const fs::path parent = path_from_utf8(set.sidecar_path).parent_path();
    if (!parent.empty() && !set.source_dir.empty()) {
        const auto canon_parent = fs::weakly_canonical(parent, dir_ec);
        std::error_code ec2;
        const auto canon_source = fs::weakly_canonical(path_from_utf8(set.source_dir), ec2);
        if (!dir_ec && !ec2 && canon_parent == canon_source) source_dir = ".";
    }

    doc["set"] = {
        {"id", set.id},
        {"name", set.name},
        {"source_dir", source_dir},
        {"profile", set.profile_id},
        {"model", to_string(set.model)},
        {"confidence", set.confidence},
        {"required_coverage", 1.0f},
    };

    json maps = json::array();
    for (const auto& binding : set.maps) {
        json m;
        m["role"] = to_string(binding.role);
        m["path"] = binding.relative_path;
        m["colorspace"] = to_string(binding.colorspace);
        m["confidence"] = binding.confidence;
        m["rule"] = binding.matched_rule;
        m["channel"] = binding.channel_mask == 0xF ? "RGB"
                       : binding.channel_mask == 0x1 ? "R"
                       : binding.channel_mask == 0x2 ? "G"
                       : binding.channel_mask == 0x4 ? "B"
                                                     : "A";
        if (options.write_evidence) m["evidence"] = binding.evidence;
        if (binding.resolution > 0) m["resolution"] = binding.resolution;
        if (binding.role == TextureRole::Normal) {
            const std::string ev = binding.evidence + binding.relative_path;
            const bool dx = ev.find("dx") != std::string::npos ||
                            ev.find("directx") != std::string::npos;
            m["normal_convention"] = dx ? "directx" : "opengl";
        }
        maps.push_back(std::move(m));
    }
    doc["maps"] = std::move(maps);
    doc["warnings"] = set.warnings;

    if (options.write_fingerprints && !set.fingerprints.empty()) {
        json fps = json::array();
        for (const auto& fp : set.fingerprints) {
            char hash_text[24] = {0};
            std::snprintf(hash_text, sizeof(hash_text), "%016llx",
                          static_cast<unsigned long long>(fp.hash64));
            fps.push_back({{"path", fp.relative_path},
                           {"size", fp.size},
                           {"mtime_ns", fp.mtime_ns},
                           {"hash64", hash_text}});
        }
        doc["fingerprints"] = std::move(fps);
    }
    return doc;
}

}  // namespace

Result<bool> write_sidecar_to(const MaterialSet& set, const fs::path& path,
                              const SerializeOptions& options) {
    MaterialSet copy = set;
    if (copy.detected_at_epoch == 0) copy.detected_at_epoch = now_epoch();
    copy.sidecar_path = path_utf8(path);

    // Refresh fingerprints for every referenced texture.
    if (options.write_fingerprints) {
        copy.fingerprints.clear();
        for (const auto& binding : copy.maps) {
            fs::path absolute = path_from_utf8(binding.path);
            if (absolute.is_relative()) {
                absolute = path_from_utf8(copy.source_dir) / path_from_utf8(binding.path);
            }
            std::error_code ec;
            if (!fs::exists(absolute, ec)) continue;
            const std::string relative = binding.relative_path.empty()
                                             ? path_utf8(absolute.filename())
                                             : binding.relative_path;
            // Packed maps share one file: record each texture once.
            bool already = false;
            for (const auto& existing : copy.fingerprints) {
                if (existing.relative_path == relative) {
                    already = true;
                    break;
                }
            }
            if (!already) copy.fingerprints.push_back(fingerprint_of(absolute, relative));
        }
    }

    const json doc = set_to_json(copy, options);
    const std::string text = options.pretty ? doc.dump(2) : doc.dump();

    // Atomic write: temp file in the same directory, then rename.
    fs::path tmp = path;
    tmp += ".tmp";
    {
        std::ofstream out(tmp, std::ios::binary | std::ios::trunc);
        if (!out) {
            return make_error(ErrorCode::IoError,
                              std::string("cannot open for write (errno ") + std::to_string(errno) + ")",
                              path_utf8(tmp));
        }
        out << text << '\n';
        if (!out) return make_error(ErrorCode::IoError, "write failed", path_utf8(tmp));
    }
    std::error_code ec;
    fs::rename(tmp, path, ec);
    if (ec) {
        fs::remove(tmp, ec);
        return make_error(ErrorCode::IoError, "rename failed", path_utf8(path));
    }
    return true;
}

Result<std::string> write_sidecar(const MaterialSet& set, const SerializeOptions& options) {
    if (set.source_dir.empty()) {
        return make_error(ErrorCode::InvalidArgument, "set has no source_dir", set.name);
    }
    const std::string name = set.name.empty() ? "material" : set.name;
    const fs::path path = path_from_utf8(set.source_dir) / (name + ".pbr.json");
    auto written = write_sidecar_to(set, path, options);
    if (!written.ok()) return written.error();
    return path_utf8(path);
}

Result<MaterialSet> read_sidecar(const fs::path& path) {
    std::ifstream in(path, std::ios::binary);
    if (!in) return make_error(ErrorCode::NotFound, "cannot open sidecar", path_utf8(path));

    json doc;
    try {
        doc = json::parse(in);
    } catch (const std::exception& e) {
        return make_error(ErrorCode::ParseError, std::string("invalid JSON: ") + e.what(),
                          path_utf8(path));
    }

    const int schema = doc.value("schema_version", 0);
    if (schema > kSchemaVersion) {
        return make_error(ErrorCode::Unsupported,
                          "sidecar schema_version " + std::to_string(schema) +
                              " is newer than this build",
                          path_utf8(path));
    }
    if (schema < 1) {
        return make_error(ErrorCode::ParseError, "sidecar has no schema_version", path_utf8(path));
    }

    MaterialSet set;
    try {
        const auto& s = doc.at("set");
        set.id = s.value("id", "");
        set.name = s.value("name", "");
        set.source_dir = s.value("source_dir", ".");
        if (set.source_dir == "." || set.source_dir.empty()) {
            set.source_dir = path_utf8(path.parent_path());
        }
        set.profile_id = s.value("profile", "generic");
        set.confidence = s.value("confidence", 0.0f);
        if (const auto model = model_from_string(s.value("model", "MetallicRoughness"));
            model.has_value()) {
            set.model = *model;
        }
        set.detected_at_epoch = 0;
        set.sidecar_path = path_utf8(path);

        if (doc.contains("maps")) {
            for (const auto& m : doc.at("maps")) {
                MapBinding binding;
                const auto role = role_from_string(m.value("role", "Unknown"));
                if (!role.has_value()) continue;
                binding.role = *role;
                binding.relative_path = m.value("path", "");
                binding.path = binding.relative_path;
                if (!binding.relative_path.empty() &&
                    path_from_utf8(binding.relative_path).is_relative()) {
                    binding.path = path_utf8(path_from_utf8(set.source_dir) /
                                             path_from_utf8(binding.relative_path));
                }
                if (const auto cs = colorspace_from_string(m.value("colorspace", "Linear"));
                    cs.has_value()) {
                    binding.colorspace = *cs;
                }
                binding.confidence = m.value("confidence", 0.0f);
                binding.matched_rule = m.value("rule", "");
                binding.evidence = m.value("evidence", "");
                binding.resolution = m.value("resolution", 0);
                const std::string channel = m.value("channel", "RGB");
                binding.channel_mask = channel == "R"   ? 0x1
                                       : channel == "G" ? 0x2
                                       : channel == "B" ? 0x4
                                       : channel == "A" ? 0x8
                                                        : 0xF;
                set.maps.push_back(std::move(binding));
            }
        }
        if (doc.contains("warnings")) set.warnings = doc.at("warnings").get<std::vector<std::string>>();

        if (doc.contains("fingerprints")) {
            for (const auto& f : doc.at("fingerprints")) {
                TextureFingerprint fp;
                fp.relative_path = f.value("path", "");
                fp.size = f.value("size", 0ull);
                fp.mtime_ns = f.value("mtime_ns", 0ll);
                const std::string hash_text = f.value("hash64", "0");
                fp.hash64 = std::strtoull(hash_text.c_str(), nullptr, 16);
                set.fingerprints.push_back(std::move(fp));
            }
        }
    } catch (const std::exception& e) {
        return make_error(ErrorCode::ParseError, std::string("schema error: ") + e.what(),
                          path_utf8(path));
    }

    if (set.name.empty()) {
        return make_error(ErrorCode::ParseError, "sidecar has no set name", path_utf8(path));
    }
    return set;
}

Result<bool> sidecar_is_fresh(const MaterialSet& cached) {
    if (cached.fingerprints.empty()) return true;  // hand-written sidecar: trust it
    for (const auto& fp : cached.fingerprints) {
        fs::path absolute = path_from_utf8(fp.relative_path);
        if (absolute.is_relative()) {
            absolute = path_from_utf8(cached.source_dir) / path_from_utf8(fp.relative_path);
        }
        std::error_code ec;
        if (!fs::exists(absolute, ec)) return false;
        if (static_cast<std::uint64_t>(fs::file_size(absolute, ec)) != fp.size) return false;
        if (fp.mtime_ns != 0) {
            const auto mtime = fs::last_write_time(absolute, ec);
            if (!ec) {
                const auto ns = static_cast<std::int64_t>(
                    std::chrono::duration_cast<std::chrono::nanoseconds>(mtime.time_since_epoch())
                        .count());
                if (ns != fp.mtime_ns) return false;
            }
        }
    }
    return true;
}

}  // namespace sbp
