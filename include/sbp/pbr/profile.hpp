// SPDX-License-Identifier: MIT
#pragma once

#include <string>
#include <vector>

#include "sbp/core/result.hpp"
#include "sbp/pbr/material.hpp"

namespace sbp {

/// One recognition rule inside a naming profile.
///
/// Rules are data, not code: a new vendor dialect is added by shipping a JSON
/// profile, without recompiling. Rules are evaluated in descending `priority`.
struct RoleRule {
    std::string id;                 // unique within the profile, e.g. "polyhaven.diff"
    TextureRole role = TextureRole::Unknown;
    std::string pattern;            // ECMAScript regex, matched against the filename stem
    int priority = 0;               // higher wins
    float weight = 1.0f;            // contribution to confidence
    ColorSpace colorspace = ColorSpace::Linear;
    bool anchors_stem = true;       // pattern must cover the trailing token of the stem
    std::uint32_t channel_mask = 0xF;
    /// Packed composite maps (ORM / ARM / RMA). When set, detection emits one
    /// MapBinding per channel instead of a single binding for `role`.
    /// Format: "R=AmbientOcclusion,G=Roughness,B=Metallic"
    std::string packed_channels;
    std::string note;               // human-readable rationale, surfaced in detection evidence
};

/// A vendor dialect: how one marketplace/author names its texture sets.
struct NamingProfile {
    /// Rule-file id. Fallback only: the keyword table in `name_match.hpp` runs
    /// first and needs no profile, so these never gate which names may match.
    std::string id;
    std::string display_name;
    int priority = 0;               // profile-level tie-break when two profiles match equally
    std::string layout_hint;        // e.g. "textures/<asset>_<map>_<res>.ext"
    std::vector<std::string> map_tokens;   // tokens stripped when deriving the set name
    std::vector<RoleRule> rules;           // ordered by priority descending
    std::vector<std::string> aliases;      // extra free tokens, fuzzy-matched
    bool split_packed_maps = false;        // ORM / ARM / RMA composite handling
    float profile_bonus = 0.0f;            // added to confidence when layout_hint matches

    /// Compile the regexes once; returns an error naming the offending pattern.
    [[nodiscard]] Result<bool> validate() const;
};

/// Built-in profiles, compiled from the embedded JSON in profiles/.
[[nodiscard]] Result<std::vector<NamingProfile>> builtin_profiles();

/// Load a profile from disk (user override / vendor extension).
[[nodiscard]] Result<NamingProfile> load_profile(const std::string& json_path);

}  // namespace sbp
