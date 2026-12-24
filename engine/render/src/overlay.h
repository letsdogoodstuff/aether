#pragma once

// Draws a ui::Overlay onto a finished picture.

#include <filesystem>
#include <map>
#include <memory>

#include "aether/rhi/device.h"
#include "aether/ui/overlay.h"

namespace aether::render {

class OverlayPass {
public:
    OverlayPass(rhi::Device& device, std::filesystem::path shaders, rhi::Format target = rhi::Format::rgba8_unorm)
        : device_(&device), shaders_(std::move(shaders)), target_(target) {}

    // Uploads what drawing needs. Outside a render pass, once for each picture that draw() follows.
    Result<void> prepare(rhi::CommandList& list, std::shared_ptr<const ui::Overlay> overlay);
    // Between begin_rendering over a target of the format given and end_rendering.
    void draw(rhi::CommandList& list);
    bool any() const { return current_ && !current_->quads.empty(); }
    Result<void> need();  // makes the pipeline, unless it is there

private:
    rhi::Device* device_;
    std::filesystem::path shaders_;
    rhi::Format target_;
    rhi::Owned<rhi::PipelineHandle> pipeline_;
    rhi::Owned<rhi::TextureHandle> atlas_;
    rhi::Descriptor atlas_read_{};
    std::shared_ptr<const ui::Atlas> uploaded_;
    // The pictures of the overlay, each uploaded once while it is shown; and one texel for quads that show none.
    struct Image {
        std::shared_ptr<const ui::Pixels> pixels;
        rhi::Owned<rhi::TextureHandle> texture;
        rhi::Descriptor read{};
    };
    std::map<const ui::Pixels*, Image> images_;
    Image blank_;
    Result<Image> upload(rhi::CommandList& list, std::shared_ptr<const ui::Pixels> pixels);
    // Kept while the overlay stays the same: a still HUD costs no upload. The device keeps what pictures under way use.
    rhi::Owned<rhi::BufferHandle> quads_;
    rhi::Descriptor quads_read_{};
    std::shared_ptr<const ui::Overlay> current_, held_;
};

}  // namespace aether::render
