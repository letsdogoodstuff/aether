// What to answer when a reference names no file and nothing that is built in.
#pragma once

#include <algorithm>
#include <cctype>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "aether/render/material.h"
#include "aether/render/mesh.h"

namespace aether::nexus {

// How many letters must be added, dropped or changed.
inline std::size_t letters_apart(std::string_view a, std::string_view b) {
    std::vector<std::size_t> row(b.size() + 1);
    for (std::size_t j = 0; j < row.size(); ++j) row[j] = j;
    for (std::size_t i = 0; i < a.size(); ++i) {
        std::size_t corner = std::exchange(row[0], i + 1);
        for (std::size_t j = 0; j < b.size(); ++j) corner = std::exchange(row[j + 1], std::min({row[j + 1] + 1, row[j] + 1, corner + (a[i] == b[j] ? 0u : 1u)}));
    }
    return row.back();
}

// Empty if `reference` is built in, or names a file: those have a dot, a slash or a part after '#'.
inline std::string unknown_builtin(std::string_view reference) {
    std::vector<std::string_view> names(render::builtin_mesh_names().begin(), render::builtin_mesh_names().end());
    names.push_back(render::kTiles);
    if (reference.empty() || reference.find_first_of("./#") != std::string_view::npos || std::ranges::contains(names, reference)) return {};
    constexpr std::string_view kPrefix = "asset:";
    std::string wanted(reference.starts_with(kPrefix) ? reference.substr(kPrefix.size()) : reference);
    std::ranges::transform(wanted, wanted.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    std::string_view nearest;
    std::size_t least = (wanted.size() + 1) / 3 + 1;  // further away it is another word
    std::string all;
    for (const std::string_view name : names) {
        if (wanted.size() < 32)
            if (const std::size_t apart = letters_apart(wanted, name.substr(kPrefix.size())); apart < least) least = apart, nearest = name;
        if (name != render::kTiles) all += (all.empty() ? "" : ", ") + std::string(name);
    }
    return "nothing built in has this name" + (nearest.empty() ? std::string(".") : "; did you mean " + std::string(nearest) + "?") +
           " Built in are the meshes " + all + " and the base_color_texture " + std::string(render::kTiles);
}

}  // namespace aether::nexus
