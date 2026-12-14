// SPDX-License-Identifier: MIT
#pragma once

#include <filesystem>
#include <fstream>
#include <string>

#include "sbp/core/paths.hpp"
#include "sbp/render/preset.hpp"

namespace ui {

enum class Language { Chinese, English };

inline std::filesystem::path language_file_path() {
    const std::filesystem::path presets = sbp::path_from_utf8(sbp::user_presets_dir());
    return presets.parent_path() / "ui-language.txt";
}

inline Language load_language(bool system_prefers_chinese) {
    std::ifstream input(language_file_path());
    std::string value;
    if (input >> value) {
        if (value == "zh") return Language::Chinese;
        if (value == "en") return Language::English;
    }
    return system_prefers_chinese ? Language::Chinese : Language::English;
}

inline void save_language(Language language) {
    const std::filesystem::path path = language_file_path();
    std::error_code error;
    std::filesystem::create_directories(path.parent_path(), error);
    if (error) return;
    std::ofstream output(path, std::ios::trunc);
    if (output) output << (language == Language::Chinese ? "zh\n" : "en\n");
}

}  // namespace ui
