#include "reflected.h"

#include <utility>

namespace aether::render {

Result<void> Reflected::prepare(rhi::Device& device, const radiance::RtScene& scene, const radiance::RealtimeGi& gi, std::uint32_t width, std::uint32_t height,
                                const Settings& settings, std::function<Result<rhi::ShaderProgram>(std::string_view)> load) {
    if (!settings.reflections || (settings.stylized.enabled && settings.stylized.reflection_detail == 0)) {
        reset();
        return {};
    }
    if (made_) return {};
    // Nothing is left out silently: without them metal would show the sky indoors.
    const auto refuse = [](auto error) {
        error.front().message = "the reflections of radiance mode could not be made: " + error.front().message + ". The setting reflections=false renders without them";
        return std::unexpected(std::move(error));
    };
    auto made = radiance::Reflections::create(device, scene, gi, {.width = width, .height = height, .load = std::move(load)});
    if (!made) return refuse(std::move(made.error()));
    const auto result = device.texture_descriptor(made->result());
    if (!result) return refuse(std::move(result.error()));
    made_.emplace(std::move(*made));
    result_ = *result;
    return {};
}

Result<void> Reflected::record(rhi::CommandList& list, const radiance::RtFrame& frame, const radiance::GiInputs& inputs, const Settings& settings) {
    made_->settings().fewer_rays = settings.fewer_rays;
    made_->settings().detail = settings.stylized.enabled ? settings.stylized.reflection_detail : 1.0f;
    return made_->record(list, frame, {.surfaces = inputs.surfaces, .view = inputs.view, .cut = inputs.cut});
}

}  // namespace aether::render
