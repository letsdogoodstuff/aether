#include "aether/render/loading.h"

#include "overlay.h"

namespace aether::render {

using namespace rhi;

LoadingScreen::LoadingScreen(Device& device, std::filesystem::path shaders)
    : device_(&device), overlay_(std::make_unique<OverlayPass>(device, std::move(shaders), Format::bgra8_unorm)) {}
LoadingScreen::~LoadingScreen() = default;

Result<bool> LoadingScreen::show(SwapchainHandle swapchain, std::array<float, 3> ground, std::shared_ptr<const ui::Overlay> overlay) {
    const auto image = device_->acquire(swapchain);
    if (!image) {
        if (image.error().front().retryable) return false;
        return std::unexpected(image.error());
    }
    auto list = device_->begin_commands(QueueType::graphics, "loading");
    if (!list) return std::unexpected(list.error());
    if (auto ok = overlay_->prepare(*list, std::move(overlay)); !ok) return std::unexpected(ok.error());
    list->barrier(*image, Use::none, Use::color_target);
    list->begin_rendering({.colors = {{.texture = *image, .clear = {ground[0], ground[1], ground[2], 1}}}});
    if (overlay_->any()) overlay_->draw(*list);
    list->end_rendering();
    list->barrier(*image, Use::color_target, Use::present);
    if (auto done = device_->submit(std::move(*list)); !done) return std::unexpected(done.error());
    if (auto shown = device_->present(swapchain); !shown) return std::unexpected(shown.error());
    return true;
}

}  // namespace aether::render
