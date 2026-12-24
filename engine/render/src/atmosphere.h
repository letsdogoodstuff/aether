#pragma once

#include "aether/core/math.h"

// Sunlight through the air, on the CPU: the same air as in shaders/atmosphere.slang. Tests hold both against
// tests/render/sky_reference.py.
namespace aether::render::atmosphere {

// Extinction per km that haze has to add to clean air at the ground, at 550 nm, for this visual range in metres (Koschmieder:
// 2 % of the contrast is left after an optical depth of 3.912). `haze` below is this number.
float haze_of(float visual_range);

// The sine of the elevation at which the horizon is seen from the sky's eye height.
float horizon();

// Light at the ground relative to that above the air, from a sun at this sine of elevation, down to the horizon.
Vec3 transmittance(float sine, float haze);

// The luminance of what reaches the ground from a white sun overhead, relative to that above the air. Suns are authored
// as they shine down from there, so this is what an authored light is divided by above the air.
float overhead(float haze);

struct Sunlight {
    Vec3 whole;    // at the ground from the whole disk, relative to the authored light: reddish even from overhead, luminance 1
    Vec3 visible;  // from the part of the disk above the horizon
};
Sunlight sunlight(float sine, float angular_radius, float haze);

// The light haze near the ground that a computed sky has in a scene without a HeightFog: extinction per km at height 0, height in km over which it
// falls to 1/e, and distance in km up to which there is none, so that rooms stay clear; from five times that on it is whole.
// The first two are measured on the default level of Unreal 5.8: docs/research/default-look.md.
inline constexpr float kLowHaze = 0.8f, kLowHazeHeight = 0.07f, kLowHazeStart = 0.015f;

// A power of ten that brings the sky's radiance, which falls a millionfold in twilight, into the range of half floats.
float stored_scale(float sine);

}  // namespace aether::render::atmosphere
