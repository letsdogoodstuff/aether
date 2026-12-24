#pragma once

#include "aether/render/renderer.h"

namespace benchmarks {

// A capture that can be compared with the path tracer's picture: linear, without a lens and grading, and without air in front
// of surfaces. The light is the game's own, so the sky keeps its clouds and its haze. tests/render/reference_view_test.cpp checks both.
inline aether::render::RenderRequest as_the_path_tracer(aether::render::RenderRequest request) {
    using namespace aether::render;
    Settings& s = request.settings;
    s.mode = Mode::radiance;
    s.tone_curve = ToneCurve::linear;
    s.bloom = s.local_exposure = s.vignette = s.exposure_compensation = 0;
    request.without_air = true;
    request.buffers = {Buffer::hdr};
    return request;
}

}  // namespace benchmarks
