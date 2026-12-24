// The built-in clips, made here from noise and sines: no recordings. Mono, 48 kHz, the same every time.

#include <algorithm>
#include <cmath>
#include <map>
#include <numbers>

#include "aether/audio/mixer.h"

namespace aether::audio {
namespace {

constexpr auto kHz = static_cast<float>(aether::audio::kRate);
using Wave = std::vector<float>;

struct Noise {
    std::uint32_t state = 0x2545f491u;
    float operator()() {  // -1 to 1
        state = state * 1664525u + 1013904223u;
        return static_cast<float>(state >> 8) / static_cast<float>(1u << 23) - 1.0f;
    }
};

// One pole: what is below `hz`.
struct Low {
    float held = 0;
    float operator()(float in, float hz) {
        held += (1.0f - std::exp(-2.0f * std::numbers::pi_v<float> * hz / kHz)) * (in - held);
        return held;
    }
};

// A sine whose pitch may change from sample to sample.
struct Tone {
    float phase = 0;
    float operator()(float hz) {
        phase += 2.0f * std::numbers::pi_v<float> * hz / kHz;
        return std::sin(phase);
    }
};

template <class F>
Wave made(float seconds, F&& at) {
    Wave out(static_cast<std::size_t>(seconds * kHz));
    for (std::size_t i = 0; i < out.size(); ++i) out[i] = at(static_cast<float>(i) / kHz);
    return out;
}

float fade(float t, float attack, float decay) { return std::min(t / attack, 1.0f) * std::exp(-t / decay); }

Wave step() {
    Noise noise;
    Low soft, deeper;
    Tone thump;
    return made(0.18f, [&](float t) {
        return deeper(soft(noise(), 1800), 1800) * fade(t, 0.004f, 0.035f) * 2 + thump(95 - 150 * t) * fade(t, 0.003f, 0.04f) * 0.8f;
    });
}

Wave hit() {
    Noise noise;
    Low high, low;
    Tone thump;
    return made(0.28f, [&](float t) {
        const float n = noise();
        return (high(n, 4000) - low(n, 500)) * fade(t, 0.001f, 0.025f) * 1.5f + thump(60 + 120 * std::exp(-t / 0.03f)) * fade(t, 0.001f, 0.07f);
    });
}

Wave door() {
    Noise noise, thud_noise;
    Low body, wander, muffled;
    Tone thud;
    float phase = 0;
    return made(1.15f, [&](float t) {
        // A hinge: a slow, uneven saw that sticks and slips, then the leaf falls to.
        const float w = wander(noise(), 9) * 14;
        phase += (105 + 35 * std::sin(5.0f * t) + 40 * w) / kHz;
        const float saw = 2 * (phase - std::floor(phase)) - 1;
        const float creak = (body(saw, 1400) - 0.3f * saw) * std::clamp(t / 0.1f, 0.0f, 1.0f) * std::clamp((0.85f - t) / 0.15f, 0.0f, 1.0f);
        const float since = t - 0.85f;
        const float shut = since < 0 ? 0.0f : thud(70) * fade(since, 0.002f, 0.07f) * 1.6f + muffled(thud_noise(), 900) * fade(since, 0.001f, 0.04f) * 2;
        return creak * 0.6f + shut;
    });
}

Wave coin() {
    Tone one, two, three;
    return made(0.5f, [&](float t) {
        const float hz = t < 0.07f ? 988.0f : 1319.0f;
        const float level = t < 0.07f ? fade(t, 0.002f, 0.4f) : fade(t - 0.07f, 0.002f, 0.12f);
        return (one(hz) + 0.35f * two(hz * 2) + 0.15f * three(hz * 3)) * level;
    });
}

Wave click() {
    Tone tone;
    return made(0.04f, [&](float t) { return tone(2000) * fade(t, 0.0005f, 0.006f); });
}

Wave whoosh() {
    Noise noise;
    Low first, second, below;
    return made(0.5f, [&](float t) {
        const float swell = std::pow(std::sin(std::numbers::pi_v<float> * std::min(t / 0.5f, 1.0f)), 2.0f);
        const float band = second(first(noise(), 300 + 2700 * swell), 300 + 2700 * swell);
        return (band - below(band, 200)) * swell;
    });
}

Wave explosion() {
    Noise noise;
    Low first, second;
    Tone boom;
    return made(2.0f, [&](float t) {
        const float hz = 90 + 4000 * std::exp(-t / 0.15f);
        const float roar = second(first(noise(), hz), hz * 1.5f) * fade(t, 0.002f, 0.45f) * 3;
        return std::tanh(roar + boom(38 + 50 * std::exp(-t / 0.2f)) * fade(t, 0.004f, 0.5f));
    });
}

// Four seconds that go round without a seam: a low roar and crackles.
Wave fire() {
    constexpr float kLong = 4.0f, kOver = 0.5f;
    Noise noise, snaps, when;
    Low rumble, air, under, crackle;
    float left = 0, loud = 0;
    Wave all = made(kLong + kOver, [&](float) {
        const float n = noise();
        const float roar = rumble(n, 250) * 1.4f + (air(n, 2500) - under(n, 900)) * 0.12f;
        if (left <= 0 && std::abs(when()) < 9.0f / kHz) left = 1, loud = 0.3f + 0.9f * std::abs(when());  // about nine a second
        const float snap = left > 0 ? (snaps() - crackle(snaps(), 1500)) * loud * left : 0.0f;
        left -= 1.0f / (0.006f * kHz);
        return roar + snap;
    });
    const auto length = static_cast<std::size_t>(kLong * kHz), over = static_cast<std::size_t>(kOver * kHz);
    for (std::size_t i = 0; i < over; ++i) {
        const float a = static_cast<float>(i) / static_cast<float>(over) * std::numbers::pi_v<float> / 2;
        all[i] = all[i] * std::sin(a) + all[length + i] * std::cos(a);
    }
    all.resize(length);
    return all;
}

struct Recipe {
    Wave (*make)();
    float peak;    // of full scale
    bool ends;     // fade the last 5 ms: not for what goes round
};

// Peaks: -3 dB for an explosion down to -18 dB for the fire that goes on and on.
const std::map<std::string_view, Recipe> kRecipes{
    {"step", {&step, 0.25f, true}},      {"hit", {&hit, 0.5f, true}},           {"door", {&door, 0.35f, true}},
    {"coin", {&coin, 0.3f, true}},       {"click", {&click, 0.25f, true}},      {"whoosh", {&whoosh, 0.3f, true}},
    {"explosion", {&explosion, 0.7f, true}}, {"fire", {&fire, 0.125f, false}},
};

}  // namespace

std::vector<std::string_view> builtin_clip_names() {
    std::vector<std::string_view> out;
    for (const auto& [name, recipe] : kRecipes) out.push_back(name);
    return out;
}

std::shared_ptr<const Clip> builtin_clip(std::string_view name) {
    const auto found = kRecipes.find(name);
    if (found == kRecipes.end()) return nullptr;
    const Recipe& recipe = found->second;
    Wave wave = recipe.make();
    float most = 1e-6f;
    for (const float v : wave) most = std::max(most, std::abs(v));
    const std::size_t tail = kRate / 200;
    auto clip = std::make_shared<Clip>();
    clip->samples.reserve(wave.size());
    for (std::size_t i = 0; i < wave.size(); ++i) {
        const float end = recipe.ends ? std::min(1.0f, static_cast<float>(wave.size() - 1 - i) / static_cast<float>(tail)) : 1.0f;
        clip->samples.push_back(static_cast<std::int16_t>(std::lround(wave[i] / most * recipe.peak * end * 32767.0f)));
    }
    return clip;
}

}  // namespace aether::audio
