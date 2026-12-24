// Tells a light that is switched from one that never rests, such as a sun that turns or a lamp that flickers: in every frame, in steps
// a few times a second, or in gusts with pauses between them.
#pragma once
#include <algorithm>
#include <cstdint>
#include <map>
#include <utility>

namespace aether::radiance {

class Unrest {
public:
    enum class Kind : std::uint8_t { light, sun, sky, glow };
    static constexpr std::uint32_t kRest = 8;      // so many frames without a change, and a light is at rest
    static constexpr std::uint32_t kHabit = 2;     // unless it has stirred again after so many rests: then it is one of those with pauses
    static constexpr std::uint32_t kMemory = 600;  // frames after which its habits are forgotten

    // Once a frame, before its changes. True if something that had changed again and again has come to rest: until then the image
    // kept its long average, so it is behind now.
    bool settle(std::uint32_t frame) {
        bool rested = false;
        for (auto& [id, c] : lately_) {
            const std::uint32_t quiet = c.pauses > kHabit ? std::max(kRest, 2 * c.longest) : kRest;
            if (!c.again || frame - c.last <= quiet) continue;
            rested |= quiet <= kBehind;
            c.again = false;
        }
        std::erase_if(lately_, [&](const auto& at) { return frame - at.second.last > kMemory; });
        return rested;
    }
    // A change of a light by `strength`, 0 to 1. True if it is a switch: the light was at rest, or it changed by far more than it did
    // all the time. A light with pauses is only switched if it changes by far more than usual, or by more than half.
    bool stir(Kind kind, std::uint64_t id, float strength, std::uint32_t frame) {
        const auto [at, fresh] = lately_.try_emplace({kind, id}, Change{frame, strength});
        if (fresh) return true;
        Change& c = at->second;
        const std::uint32_t since = frame - c.last;
        const bool leaps = strength > std::max(2 * c.usual, 0.2f);
        c.last = frame;
        if (since > kRest) {
            c.longest = std::max(c.longest * 9 / 10, since);
            if (++c.pauses <= kHabit || leaps || strength > 0.5f) {
                c.usual = strength, c.again = false;
                return true;
            }
        }
        c.usual = std::max(since > 0 ? 0.98f * c.usual : c.usual, strength);
        c.again |= since > 0;
        return leaps;
    }
    void clear() { lately_.clear(); }

private:
    static constexpr std::uint32_t kBehind = 60;  // later than this the image has caught up by itself
    struct Change {
        std::uint32_t last;
        float usual;                // the strongest change, and older ones count less and less
        bool again = false;         // it changed in more than one frame since it was at rest
        std::uint32_t pauses = 0;   // how often it stirred again after a rest
        std::uint32_t longest = 0;  // of those rests in frames, and older ones count less and less
    };
    std::map<std::pair<Kind, std::uint64_t>, Change> lately_;
};

}  // namespace aether::radiance
