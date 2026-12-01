#pragma once

#include <array>
#include <string_view>

namespace orchard::config {

using str = std::string_view;

inline constexpr std::string_view project_manifest_filename = "build";

// Canonical extension. orchard::dot requires exactly ".orchard"
// (load_path rejects anything else), so ".orch" is legacy only.
inline constexpr auto project_manifest_extensions =
    std::to_array<str>({".orchard"});

inline constexpr auto pit_extensions = std::to_array<str>({".pit"});

} // namespace orchard::config
