// Tells a light that is switched from one that never rests, such as a sun that turns or a lamp that flickers.
#pragma once
#include <algorithm>
#include <cstdint>
#include <map>
#include <utility>

namespace aether::radiance {

class Unrest {
public:
    enum class Kind : std::uint8_t { light, sun, sky, glow };
    static constexpr std::uint32_t kRest = 8;  // so many frames without a change, and a light is at rest

    // Once a frame, before its changes. True if something that had changed again and again has come to rest: until then the image
    // kept its long average, so it is behind now.
    bool settle(std::uint32_t frame) {
        bool rested = false;
        std::erase_if(lately_, [&](const auto& at) {
            if (frame - at.second.last <= kRest) return false;
            rested |= at.second.again;
            return true;
        });
        return rested;
    }
    // A change of a light by `strength`, 0 to 1. True if it is a switch: the light was at rest, or it changed by far more than it did
    // all the time.
    bool stir(Kind kind, std::uint64_t id, float strength, std::uint32_t frame) {
        const auto [at, fresh] = lately_.try_emplace({kind, id}, Change{frame, strength, false});
        if (fresh) return true;
        Change& c = at->second;
        const bool leaps = strength > std::max(2 * c.usual, 0.2f), again = c.last != frame;
        c = {frame, std::max(again ? 0.98f * c.usual : c.usual, strength), c.again || again};
        return leaps;
    }
    void clear() { lately_.clear(); }

private:
    struct Change {
        std::uint32_t last;
        float usual;  // the strongest change, and older ones count less and less
        bool again;   // it changed in more than one frame
    };
    std::map<std::pair<Kind, std::uint64_t>, Change> lately_;
};

}  // namespace aether::radiance
