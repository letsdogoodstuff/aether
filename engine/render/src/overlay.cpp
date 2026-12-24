#include "overlay.h"

#include <algorithm>
#include <cstring>
#include <span>

#include "aether/shader/package.h"
#include "blocks.h"

namespace aether::render {

using namespace rhi;

Result<void> OverlayPass::prepare(CommandList& list, std::shared_ptr<const ui::Overlay> overlay) {
    current_ = std::move(overlay);
    if (!any()) return {};
    if (!pipeline_) {
        auto program = shader::load_package(shaders_ / "overlay.shader");
        if (!program) return fail(std::move(program.error()));
        if (auto same = blocks::check<blocks::Overlay>(*program); !same) return same;
        auto made = device_->create_graphics_pipeline(*program, {.vertex = "place", .fragment = "shade", .colors = {{Format::rgba8_unorm, BlendMode::premultiplied}}, .cull = CullMode::none, .label = "ui"});
        if (!made) return fail(std::move(made.error()));
        pipeline_ = std::move(*made);
    }
    // The atlas changes when a glyph is seen for the first time. A text of rectangles has none, but the binding needs one.
    const std::shared_ptr<const ui::Atlas>& atlas = current_->atlas;
    if (!atlas_ || (atlas && atlas != uploaded_)) {
        static const ui::Atlas kNone{.side = 1, .coverage = {0}};
        const ui::Atlas& from = atlas ? *atlas : kNone;
        auto texture = device_->create_texture({.kind = TextureKind::d2, .format = Format::r8_unorm, .width = from.side, .height = from.side,
                                                .usage = TextureUsage::sampled, .category = MemoryCategory::texture, .label = "glyphs"});
        if (!texture) return fail(std::move(texture.error()));
        auto read = device_->texture_descriptor(*texture);
        if (!read) return fail(std::move(read.error()));
        // A new texture each time, so that pictures under way keep theirs.
        list.barrier(*texture, Use::none, Use::copy_write);
        list.upload_texture(*texture, 0, 0, std::as_bytes(std::span(from.coverage)));
        list.barrier(*texture, Use::copy_write, Use::fragment_read);
        atlas_ = std::move(*texture);
        atlas_read_ = *read;
        uploaded_ = atlas;
    }
    if (held_ == current_) return {};
    const std::uint64_t size = current_->quads.size() * sizeof(ui::Quad);
    auto buffer = device_->create_buffer({.size = std::max<std::uint64_t>(size, 256), .memory = MemoryType::upload, .label = "ui quads"});
    if (!buffer) return fail(std::move(buffer.error()));
    auto mapped = device_->map(*buffer);
    if (!mapped) return fail(std::move(mapped.error()));
    std::memcpy(mapped->data(), current_->quads.data(), size);
    auto read = device_->buffer_descriptor(*buffer);
    if (!read) return fail(std::move(read.error()));
    quads_ = std::move(*buffer);
    quads_read_ = *read;
    held_ = current_;
    return {};
}

void OverlayPass::draw(CommandList& list) {
    if (!any()) return;
    list.bind_pipeline(pipeline_);
    list.bind_block(0, blocks::Overlay{.quads = quads_read_, .atlas = atlas_read_,
                                       .size = {static_cast<float>(current_->width), static_cast<float>(current_->height)}});
    list.draw({.vertex_count = 6, .instance_count = static_cast<std::uint32_t>(current_->quads.size())});
}

}  // namespace aether::render
