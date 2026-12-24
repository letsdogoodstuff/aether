#include "atmosphere.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <numbers>

#include "vec.h"

namespace aether::render::atmosphere {
namespace {

// Kilometres. See shaders/atmosphere.slang for where the values come from.
constexpr double kGround = 6360, kTop = 6460, kEyeHeight = 0.1;
constexpr std::array<double, 3> kRayleigh{7.182e-3, 13.736e-3, 32.225e-3}, kOzone{2.488e-3, 1.794e-3, 0};
constexpr std::array<double, 3> kMie{0.820, 1.044, 1.330};  // per that at 550 nm
constexpr double kGreen = 1.010;  // the same for green light in a short stretch of air

}  // namespace

float haze_of(float visual_range) {
    return static_cast<float>(std::max(3912 / static_cast<double>(std::max(visual_range, 1.0f)) - kRayleigh[1], 0.0) / kGreen);
}

float horizon() {
    const double r = kGround + kEyeHeight;
    return static_cast<float>(-std::sqrt(1 - kGround / r * (kGround / r)));
}

Vec3 transmittance(float sine, float haze) {
    const double r = kGround + kEyeHeight, mu = static_cast<double>(std::max(sine, horizon()));
    const double end = -r * mu + std::sqrt(r * r * (mu * mu - 1) + kTop * kTop);
    constexpr int kSteps = 256;
    double rayleigh = 0, mie = 0, ozone = 0;
    for (int i = 0; i < kSteps; ++i) {
        // Short steps near the eye, where the air is dense.
        const double x = (i + 0.5) / kSteps, t = end * x * x, dt = 2 * end * x / kSteps;
        const double height = std::max(std::sqrt(r * r + t * t + 2 * r * mu * t) - kGround, 0.0);
        rayleigh += std::exp(-height / 8) * dt;
        mie += static_cast<double>(haze) * std::exp(-height / 1.2) * dt;
        ozone += std::max(0.0, 1 - std::fabs(height - 25) / 15) * dt;
    }
    const auto passes = [&](std::size_t c) { return static_cast<float>(std::exp(-(kRayleigh[c] * rayleigh + kMie[c] * mie + kOzone[c] * ozone))); };
    return {passes(0), passes(1), passes(2)};
}

float overhead(float haze) { return luminance(transmittance(1, haze)); }

Sunlight sunlight(float sine, float angular_radius, float haze) {
    const Vec3 whole = transmittance(sine, haze) * (1 / overhead(haze));
    // The share of a disk above a straight horizon.
    const float above = std::asin(std::clamp(sine, -1.0f, 1.0f)) - std::asin(horizon());
    const float x = std::clamp(above / std::max(angular_radius, 1e-5f), -1.0f, 1.0f);
    const float share = x <= -1 ? 0 : x >= 1 ? 1 : 0.5f + (x * std::sqrt(1 - x * x) + std::asin(x)) / std::numbers::pi_v<float>;
    return {whole, {whole.x * share, whole.y * share, whole.z * share}};
}

float stored_scale(float sine) {
    const float below = -std::asin(std::clamp(sine, -1.0f, 1.0f)) * 180 / std::numbers::pi_v<float>;
    return std::pow(10.0f, 0.45f * std::clamp(below, 0.0f, 18.0f));
}

}  // namespace aether::render::atmosphere
