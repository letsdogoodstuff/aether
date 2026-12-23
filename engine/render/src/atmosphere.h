#pragma once

#include "aether/core/math.h"

// Sunlight through the air, on the CPU: the same air as in shaders/atmosphere.slang. Tests hold both against
// tests/render/sky_reference.py.
namespace aether::render::atmosphere {

// The sine of the elevation at which the horizon is seen from the sky's eye height.
float horizon();

// Light at the ground relative to that above the air, from a sun at this sine of elevation, down to the horizon.
Vec3 transmittance(float sine);

struct Sunlight {
    Vec3 whole;    // from the whole disk, relative to a sun overhead
    Vec3 visible;  // from the part of the disk above the horizon
};
Sunlight sunlight(float sine, float angular_radius);

// A power of ten that brings the sky's radiance, which falls a millionfold in twilight, into the range of half floats.
float stored_scale(float sine);

}  // namespace aether::render::atmosphere
