#pragma once

// A picture without a renderer: a plain ground and what a ui::Overlay draws on it, straight to a window. For the time in
// which a renderer is being made and has nothing to show yet.

#include <array>
#include <filesystem>
#include <memory>

#include "aether/rhi/device.h"
#include "aether/ui/overlay.h"

namespace aether::render {

class OverlayPass;

class LoadingScreen {
public:
    // `shaders`: the directory with the compiled packages. The swapchains it draws to are bgra8_unorm.
    LoadingScreen(rhi::Device& device, std::filesystem::path shaders);
    ~LoadingScreen();

    // Draws and presents one picture; `ground` as the display shows it. False if the system had no image for it.
    Result<bool> show(rhi::SwapchainHandle swapchain, std::array<float, 3> ground, std::shared_ptr<const ui::Overlay> overlay);

private:
    rhi::Device* device_;
    std::unique_ptr<OverlayPass> overlay_;
};

}  // namespace aether::render
