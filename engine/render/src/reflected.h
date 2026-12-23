#pragma once

// What surfaces show of their surroundings in radiance mode: owns the reflections and keeps them in step with the settings.

#include <cstdint>
#include <functional>
#include <optional>
#include <string_view>

#include "aether/radiance/reflections.h"
#include "aether/render/renderer.h"

namespace aether::render {

class Reflected {
public:
    // Before the frames of a size: makes what `settings` ask for, or frees it. `scene` and `gi` must stay in place until reset().
    Result<void> prepare(rhi::Device& device, const radiance::RtScene& scene, const radiance::RealtimeGi& gi, std::uint32_t width, std::uint32_t height,
                         const Settings& settings, std::function<Result<rhi::ShaderProgram>(std::string_view)> load);
    // Call it whenever the GI goes, or changes its size.
    void reset() { made_.reset(); }
    bool on() const { return made_.has_value(); }

    // Every frame while on(), after the GI and with the same inputs.
    Result<void> record(rhi::CommandList& list, const radiance::RtFrame& frame, const radiance::GiInputs& inputs, const Settings& settings);
    // The light to multiply by Surface.reflectance, in nits. Only while on().
    rhi::Descriptor result() const { return result_; }

private:
    std::optional<radiance::Reflections> made_;
    rhi::Descriptor result_{};
};

}  // namespace aether::render
