#pragma once

#include <cstdint>
#include <span>
#include <vector>

namespace aether::radiance {

// Picks an index in proportion to its weight with two random numbers (Vose 1991).
struct AliasTable {
    std::vector<float> keep;           // probability of staying with the uniformly chosen index
    std::vector<std::uint32_t> alias;  // the other choice
    double total = 0;                  // sum of the weights; 0 leaves both lists empty
};
AliasTable make_alias_table(std::span<const double> weights);

}  // namespace aether::radiance
