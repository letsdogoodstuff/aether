#include "alias_table.h"

namespace aether::radiance {

AliasTable make_alias_table(std::span<const double> weights) {
    AliasTable t;
    for (const double w : weights) t.total += w;
    if (!(t.total > 0)) {
        t.total = 0;
        return t;
    }
    const std::size_t n = weights.size();
    std::vector<double> scaled(n);
    std::vector<std::uint32_t> small, large;
    t.keep.assign(n, 1.0f);
    t.alias.resize(n);
    std::size_t heaviest = 0;
    for (std::size_t i = 0; i < n; ++i) {
        t.alias[i] = static_cast<std::uint32_t>(i);
        scaled[i] = weights[i] / t.total * static_cast<double>(n);
        (scaled[i] < 1 ? small : large).push_back(static_cast<std::uint32_t>(i));
        if (weights[i] > weights[heaviest]) heaviest = i;
    }
    while (!small.empty() && !large.empty()) {
        const std::uint32_t s = small.back(), l = large.back();
        small.pop_back();
        t.keep[s] = static_cast<float>(scaled[s]);
        t.alias[s] = l;
        scaled[l] -= 1 - scaled[s];
        if (scaled[l] < 1) {
            large.pop_back();
            small.push_back(l);
        }
    }
    // What rounding left over keeps its index, but nothing of zero weight may ever be chosen.
    for (const std::uint32_t s : small) {
        if (weights[s] > 0) continue;
        t.keep[s] = 0;
        t.alias[s] = static_cast<std::uint32_t>(heaviest);
    }
    return t;
}

}  // namespace aether::radiance
