#pragma once
// What automatic exposure makes of a picture. It is how Unreal 5.8 does it by default, measured on 21 glowing panels and checked on 12 of
// its own pictures (docs/research/default-look.md): of all that is not black, the darkest and the brightest tenth are left out, and the
// mean of the rest in stops is shown as middle grey. Two things are choices of ours, for night and for lamps.
#include <algorithm>
#include <cmath>
#include <optional>
#include <span>
#include <vector>

namespace aether::render::metering {

constexpr float kDarkEnd = -9;  // log2 of nits, EV100 -6: what is darker does not count. The panels put it between -10 and -8
constexpr float kNothing = -60;  // log2 of nits: no light at all
constexpr float kLeftOut = 0.1f;  // of what counts, at either end
// Below kEvening, a dim room of about 150 lux, exposure follows only in part where there is a night (see night_of in renderer.cpp), so that
// it looks darker than day: a lamplit street by a stop, moonlight by three, and starlight is black.
constexpr float kDarkest = -5.464f, kBrightest = 18.536f, kEvening = 5.316f, kFollowsNight = 0.7f;
constexpr float kLampStops = 2.464f;  // above middle grey, where light sources are all there is to see

inline float follows_at(float night) { return std::lerp(1.0f, kFollowsNight, night); }
// The panels were read without a vignette. With one, pictures as a whole would be darker than Unreal's, so they are exposed by this many stops more, times
// the share of the falloff: measured on seven pictures of three scenes beside Unreal's (docs/research/default-look.md).
constexpr float kThroughLens = 0.2f;
// How many stops above middle grey a grey card is meant to be at what automatic exposure chose.
inline float meant(float ev100, float night) { return -std::max(kEvening - ev100, 0.0f) * (1 / follows_at(night) - 1); }

// `cells`: pairs of log2 of the brightness in nits, and 1 for a light source or 0. Nothing if all of it is black.
inline std::optional<float> ev100_of(std::span<const float> cells, float night) {
    std::vector<float> stops;
    stops.reserve(cells.size() / 2);
    std::size_t lit = 0;
    bool any = false;
    for (std::size_t i = 0; i + 1 < cells.size(); i += 2) {
        any = any || cells[i] > kNothing;
        if (!(cells[i] > kDarkEnd) || !std::isfinite(cells[i])) continue;
        stops.push_back(cells[i]);
        lit += cells[i + 1] < 0.5f ? 1 : 0;
    }
    const auto shown = [&](float ev100) { return ev100 < kEvening ? kEvening + (ev100 - kEvening) * follows_at(night) : ev100; };
    // Everything is darker than what counts, as under a sky without a moon: as dark as exposure goes, which is where it got to on the way there.
    if (stops.empty()) return any ? std::optional(shown(kDarkest)) : std::nullopt;
    const auto out = static_cast<std::ptrdiff_t>(static_cast<float>(stops.size()) * kLeftOut);
    const auto first = stops.begin() + out, last = std::max(stops.end() - out, first + 1);
    std::nth_element(stops.begin(), first, stops.end());
    std::nth_element(first, last - 1, stops.end());
    double sum = 0;
    for (auto i = first; i != last; ++i) sum += static_cast<double>(*i);
    float ev100 = static_cast<float>(sum / static_cast<double>(last - first)) - std::log2(0.18f * 1.2f);
    // A lamp alone in the dark is shown as a lamp, not as a grey ball: one twentieth of the picture that is lit is enough to go by.
    ev100 -= kLampStops * (1 - std::min(static_cast<float>(lit) / (0.05f * static_cast<float>(cells.size() / 2)), 1.0f));
    return shown(std::clamp(ev100, kDarkest, kBrightest));
}

}  // namespace aether::render::metering
