#pragma once

#include <algorithm>
#include <string_view>
#include <utility>
#include <vector>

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

}  // namespace aether::nexus
