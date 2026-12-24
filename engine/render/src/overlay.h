#pragma once

// Draws a ui::Overlay onto a finished picture.

#include <filesystem>
#include <memory>

#include "aether/rhi/device.h"
#include "aether/ui/overlay.h"

namespace aether::render {

class OverlayPass {
public:
    OverlayPass(rhi::Device& device, std::filesystem::path shaders) : device_(&device), shaders_(std::move(shaders)) {}

    // Uploads what drawing needs. Outside a render pass, once for each picture that draw() follows.
    Result<void> prepare(rhi::CommandList& list, std::shared_ptr<const ui::Overlay> overlay);
    // Between begin_rendering over an rgba8_unorm target and end_rendering.
    void draw(rhi::CommandList& list);
    bool any() const { return current_ && !current_->quads.empty(); }

private:
    rhi::Device* device_;
    std::filesystem::path shaders_;
    rhi::Owned<rhi::PipelineHandle> pipeline_;
    rhi::Owned<rhi::TextureHandle> atlas_;
    rhi::Descriptor atlas_read_{};
    std::shared_ptr<const ui::Atlas> uploaded_;
    // Kept while the overlay stays the same: a still HUD costs no upload. The device keeps what pictures under way use.
    rhi::Owned<rhi::BufferHandle> quads_;
    rhi::Descriptor quads_read_{};
    std::shared_ptr<const ui::Overlay> current_, held_;
};

}  // namespace aether::render
