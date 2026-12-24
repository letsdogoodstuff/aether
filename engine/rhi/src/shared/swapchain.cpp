#include "internal.h"

// Swapchains, but for what is the system's: DeviceState::open, configure, next_image, show, take_timings and close.

namespace aether::rhi {
namespace detail {

void destroy(DeviceState& d, SwapchainHandle h) {
    if (auto swapchain = d.swapchains.remove(h)) {
        d.close(*swapchain);  // now, since the layer may get another swapchain
        if (swapchain->image) destroy(d, swapchain->image);
        {
            const std::lock_guard lock(d.submit_mutex);
            d.layers.erase(swapchain->desc.native_layer);
        }
        d.retire(std::move(swapchain));
    }
    d.collect();
}

namespace {

// Whether a submitted list has used the image that is waiting for present.
bool used(DeviceState& d, const Swapchain& s) {
    const auto texture = d.textures.get(s.image);
    const std::lock_guard lock(d.submit_mutex);
    return texture && texture->uses[0] != Use::none;
}

Result<void> check(const SwapchainDesc& d) {
    const auto bad = [](std::string_view path, std::string message) {
        return fail(Error{.code = ErrorCode::invalid_value, .message = std::move(message), .path = std::string(path)});
    };
    if (!is_layer(d.native_layer)) return bad("native_layer", std::format("native_layer is not {}", kLayer));
    if (d.frame_latency != 1 && d.frame_latency != 2) return bad("frame_latency", std::format("an image is offered 1 or 2 frames ahead, not {}", d.frame_latency));
    if (d.width == 0 || d.height == 0) return bad("width", std::format("a swapchain cannot be {}x{}", d.width, d.height));
    const bool wide = d.format == Format::rgba16_float || d.format == Format::rgb10a2_unorm;
    if (!wide && d.format != Format::bgra8_srgb && d.format != Format::bgra8_unorm) return bad("format", std::format("a layer cannot show {}", to_string(d.format)));
    if (d.hdr && !wide) return bad("format", std::format("HDR needs rgba16_float or rgb10a2_unorm, not {}", to_string(d.format)));
    return {};
}

}  // namespace
}  // namespace detail

using namespace detail;

Result<Owned<SwapchainHandle>> Device::create_swapchain(const SwapchainDesc& desc) {
    if (auto ok = check(desc); !ok) return state_->failure("create swapchain", std::move(ok.error()));
    {
        // The two would share the layer's images and residency set. DXGI allows no second one either.
        const std::lock_guard lock(state_->submit_mutex);
        if (!state_->layers.insert(desc.native_layer).second)
            return state_->failure("create swapchain", Error{.code = ErrorCode::conflict, .message = "the layer has a swapchain already", .path = "native_layer",
                                                             .hint = "use configure_swapchain, or destroy the old one first"});
    }
    auto swapchain = std::make_shared<Swapchain>();
    swapchain->created = now();
    swapchain->desc = desc;
    if (auto ok = state_->open(*swapchain); !ok) {
        const std::lock_guard lock(state_->submit_mutex);
        state_->layers.erase(desc.native_layer);
        return state_->failure("create swapchain", std::move(ok.error()));
    }
    return Owned<SwapchainHandle>(state_, state_->swapchains.insert(std::move(swapchain)));
}

Result<void> Device::configure_swapchain(SwapchainHandle handle, const SwapchainDesc& desc) {
    const auto swapchain = state_->swapchains.get(handle);
    if (!swapchain) return state_->failure("configure swapchain", stale(handle, "swapchain"));
    if (auto ok = check(desc); !ok) return state_->failure("configure swapchain", std::move(ok.error()));
    const SwapchainDesc& before = swapchain->desc;
    if (desc.native_layer != before.native_layer)
        return state_->failure("configure swapchain", Error{.code = ErrorCode::invalid_value, .message = "another layer needs another swapchain", .path = "native_layer"});
    const bool only_pace = before.vsync && desc.vsync && desc.format == before.format && desc.width == before.width && desc.height == before.height && desc.hdr == before.hdr;
    if (!only_pace && swapchain->image) {
        if (used(*state_, *swapchain)) return state_->failure("configure swapchain", Error{.code = ErrorCode::conflict, .message = "the last image was not presented"});
        destroy(*state_, std::exchange(swapchain->image, {}));
    }
    if (auto ok = state_->configure(*swapchain, desc, only_pace); !ok) return state_->failure("configure swapchain", std::move(ok.error()));
    swapchain->desc = desc;
    return {};
}

Result<TextureHandle> Device::acquire(SwapchainHandle handle) {
    const auto swapchain = state_->swapchains.get(handle);
    if (!swapchain) return state_->failure("acquire", stale(handle, "swapchain"));
    if (auto ok = state_->alive("acquire"); !ok) return std::unexpected(std::move(ok.error()));
    if (swapchain->image) {
        if (used(*state_, *swapchain)) return state_->failure("acquire", Error{.code = ErrorCode::conflict, .message = "the last image was not presented"});
        return swapchain->image;
    }
    auto image = state_->next_image(*swapchain);
    if (!image) return state_->failure("acquire", std::move(image.error()));
    if (!*image)  // not logged: a hidden window would fill the log
        return fail(Error{.code = ErrorCode::timeout, .message = "no back buffer: the window is hidden or the GPU is behind", .retryable = true});
    swapchain->acquired = now();
    swapchain->image = state_->textures.insert(std::move(*image));
    return swapchain->image;
}

Result<std::uint64_t> Device::present(SwapchainHandle handle) {
    const auto swapchain = state_->swapchains.get(handle);
    if (!swapchain) return state_->failure("present", stale(handle, "swapchain"));
    if (auto ok = state_->alive("present"); !ok) return std::unexpected(std::move(ok.error()));
    const auto texture = state_->textures.get(swapchain->image);
    if (!texture) return state_->failure("present", Error{.code = ErrorCode::conflict, .message = "no image was acquired"});
    {
        const std::lock_guard lock(state_->submit_mutex);
        if (texture->uses[0] != Use::present)
            return state_->failure("present", Error{.code = ErrorCode::conflict,
                                                    .message = std::format("the back buffer is in use {}, not present", to_string(texture->uses[0]))});
    }
    ++swapchain->frames;
    const auto shown = state_->show(*swapchain);
    destroy(*state_, std::exchange(swapchain->image, {}));
    if (!shown) return state_->failure("present", shown.error());
    return swapchain->frames;
}

Result<std::vector<PresentTiming>> Device::present_timings(SwapchainHandle handle) {
    const auto swapchain = state_->swapchains.get(handle);
    if (!swapchain) return state_->failure("present timings", stale(handle, "swapchain"));
    return state_->take_timings(*swapchain);
}

}  // namespace aether::rhi
