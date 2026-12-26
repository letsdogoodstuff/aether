#pragma once

// What tiles of the picture remember of the lamps that can be seen from them (shaders/direct_rays.slang), as far as the CPU has a part in it:
// it numbers the lamps, says which of them every tile has to look for anew, and where things moved that throw shadows.

#include <array>
#include <cstdint>
#include <map>
#include <span>
#include <utility>
#include <vector>

#include "aether/render/render_scene.h"

namespace aether::render {

class LampMemory {
public:
    static constexpr std::uint32_t kMostLamps = 256, kWords = kMostLamps / 32, kNone = ~0u;
    using Bits = std::array<std::uint32_t, kWords>;

    // The lights as the GPU has them. A lamp keeps its bit for as long as it exists, so what is known of the others stays when one comes or
    // goes. True if numbers() is another.
    bool number(std::span<const RenderLight> lights);

    // Which light each bit stands for, then those that have none: every pixel asks for them. kNone where there is nothing.
    const std::vector<std::uint32_t>& numbers() const { return numbers_; }
    std::uint32_t lamps() const { return lamps_; }              // that have a bit
    std::uint32_t others() const { return others_; }
    std::uint32_t words() const { return words_; }              // that hold all bits in use
    const Bits& used() const { return used_; }
    // Lamps that may be seen where they were not since the last call: new, moved, turned, wider, or lit after being dark.
    Bits take_fresh();
    void all_fresh() { fresh_ = used_; }

private:
    struct Known {
        std::uint32_t bit = 0;
        RenderLight light;
        bool here = false;
    };
    std::map<std::pair<std::uint64_t, std::uint32_t>, Known> known_;  // by entity and kind, and the how many-th with those
    std::vector<std::uint32_t> numbers_;
    std::uint32_t lamps_ = 0, others_ = 0, words_ = 0;
    Bits used_{}, fresh_{};
};

// At most `most` boxes that cover all of `boxes`: those that lie together become one.
std::vector<Bounds> few_boxes(std::vector<Bounds> boxes, std::size_t most);

}  // namespace aether::render
