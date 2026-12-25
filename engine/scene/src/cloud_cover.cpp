#include "aether/scene/cloud_cover.h"

#include <algorithm>
#include <array>

namespace aether::scene {
namespace {

struct Pair {
    float share, level;
};
// Both rise all the way. 16,000 rays through the layer, weighted as level ground sees the sky; standard error at most 0.003. The default, 0.16, is a pair of its own, so that
// it is exactly the level at which the clouds were set beside Unreal's.
constexpr std::array kPairs{
    Pair{0.0f, 0.0f},      Pair{0.0023f, 0.1f},   Pair{0.0069f, 0.15f}, Pair{0.0169f, 0.2f},  Pair{0.0334f, 0.25f}, Pair{0.0598f, 0.3f},
    Pair{0.1005f, 0.35f},  Pair{0.16f, 0.4f},     Pair{0.2343f, 0.45f}, Pair{0.324f, 0.5f},   Pair{0.423f, 0.55f},  Pair{0.5261f, 0.6f},
    Pair{0.6207f, 0.65f},  Pair{0.6967f, 0.7f},   Pair{0.7504f, 0.75f}, Pair{0.7823f, 0.8f},  Pair{0.8015f, 0.9f},  Pair{0.8021f, 1.0f},
    Pair{0.8286f, 1.05f},  Pair{0.8547f, 1.1f},   Pair{0.8801f, 1.15f}, Pair{0.9045f, 1.2f},  Pair{0.9274f, 1.25f}, Pair{0.9483f, 1.3f},
    Pair{0.966f, 1.35f},   Pair{0.9794f, 1.4f},   Pair{0.9885f, 1.45f}, Pair{0.994f, 1.5f},   Pair{0.9986f, 1.6f},  Pair{1.0f, 1.75f}};

float along(float value, float Pair::* from, float Pair::* to) {
    if (!(value > kPairs.front().*from)) return kPairs.front().*to;
    const auto above = std::ranges::find_if(kPairs, [&](const Pair& p) { return p.*from >= value; });
    if (above == kPairs.end()) return kPairs.back().*to;
    if ((*above).*from == value) return (*above).*to;  // to the bit
    const Pair &a = *(above - 1), &b = *above;
    return a.*to + (b.*to - a.*to) * (value - a.*from) / (b.*from - a.*from);
}

}  // namespace

float cloud_level(float share) { return along(share, &Pair::share, &Pair::level); }
float cloud_share(float level) { return along(level, &Pair::level, &Pair::share); }

}  // namespace aether::scene
