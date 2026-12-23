#include <algorithm>
#include <bit>
#include <format>

#include "internal.h"

namespace aether::rhi {
namespace detail {

NSString* ns(std::string_view text) {
    NSString* s = [[NSString alloc] initWithBytes:text.data() length:text.size() encoding:NSUTF8StringEncoding];
    return s != nil ? s : @"(invalid UTF-8)";
}

MTLPixelFormat to_metal(Format format) {
    switch (format) {
        case Format::r8_unorm: return MTLPixelFormatR8Unorm;
        case Format::rg8_unorm: return MTLPixelFormatRG8Unorm;
        case Format::rgba8_unorm: return MTLPixelFormatRGBA8Unorm;
        case Format::rgba8_srgb: return MTLPixelFormatRGBA8Unorm_sRGB;
        case Format::bgra8_unorm: return MTLPixelFormatBGRA8Unorm;
        case Format::bgra8_srgb: return MTLPixelFormatBGRA8Unorm_sRGB;
        case Format::rgb10a2_unorm: return MTLPixelFormatRGB10A2Unorm;
        case Format::rg11b10_float: return MTLPixelFormatRG11B10Float;
        case Format::r16_float: return MTLPixelFormatR16Float;
        case Format::rg16_float: return MTLPixelFormatRG16Float;
        case Format::rgba16_float: return MTLPixelFormatRGBA16Float;
        case Format::r32_float: return MTLPixelFormatR32Float;
        case Format::rg32_float: return MTLPixelFormatRG32Float;
        case Format::rgba32_float: return MTLPixelFormatRGBA32Float;
        case Format::r8_uint: return MTLPixelFormatR8Uint;
        case Format::r16_uint: return MTLPixelFormatR16Uint;
        case Format::r32_uint: return MTLPixelFormatR32Uint;
        case Format::rg32_uint: return MTLPixelFormatRG32Uint;
        case Format::rgba32_uint: return MTLPixelFormatRGBA32Uint;
        case Format::d32_float: return MTLPixelFormatDepth32Float;
        case Format::undefined:
        case Format::count: break;
    }
    return MTLPixelFormatInvalid;
}

MTLCompareFunction to_metal(CompareOp op) {
    // Same order in both enumerations.
    static_assert(static_cast<int>(CompareOp::always) == static_cast<int>(MTLCompareFunctionAlways));
    static_assert(static_cast<int>(CompareOp::greater) == static_cast<int>(MTLCompareFunctionGreater));
    return static_cast<MTLCompareFunction>(op);
}

MTLTextureDescriptor* to_metal(const TextureDesc& desc) {
    MTLTextureDescriptor* d = [MTLTextureDescriptor new];
    switch (desc.kind) {
        case TextureKind::d2: d.textureType = MTLTextureType2D; break;
        case TextureKind::d2_array: d.textureType = MTLTextureType2DArray; d.arrayLength = desc.depth_or_layers; break;
        case TextureKind::cube: d.textureType = MTLTextureTypeCube; break;
        case TextureKind::d3: d.textureType = MTLTextureType3D; d.depth = desc.depth_or_layers; break;
    }
    d.pixelFormat = to_metal(desc.format);
    d.width = desc.width;
    d.height = desc.height;
    d.mipmapLevelCount = desc.mips;
    d.storageMode = MTLStorageModePrivate;
    d.hazardTrackingMode = MTLHazardTrackingModeUntracked;
    MTLTextureUsage usage = 0;
    if (has(desc.usage, TextureUsage::sampled)) usage |= MTLTextureUsageShaderRead;
    // Slang turns every RWTexture into access::read_write, so storage always needs read as well.
    if (has(desc.usage, TextureUsage::storage)) usage |= MTLTextureUsageShaderRead | MTLTextureUsageShaderWrite;
    if (has(desc.usage, TextureUsage::attachment)) usage |= MTLTextureUsageRenderTarget;
    if (has(desc.usage, TextureUsage::storage_atomic))
        usage |= MTLTextureUsageShaderRead | MTLTextureUsageShaderWrite | MTLTextureUsageShaderAtomic;
    d.usage = usage;
    return d;
}

Result<std::shared_ptr<Buffer>> DeviceState::make_buffer(const BufferDesc& d) {
    if (d.size == 0 || d.size > limits.max_buffer_size)
        return fail(Error{.code = d.size == 0 ? ErrorCode::invalid_value : ErrorCode::limit_exceeded,
                          .message = std::format("buffer '{}' has size {}, allowed is 1 to {}", d.label, d.size, limits.max_buffer_size),
                          .path = "size"});
    const MTLResourceOptions options = MTLResourceHazardTrackingModeUntracked |
        (d.memory == MemoryType::gpu ? MTLResourceStorageModePrivate : MTLResourceStorageModeShared);
    auto buffer = std::make_shared<Buffer>();
    buffer->metal = [metal newBufferWithLength:d.size options:options];
    if (buffer->metal == nil)
        return fail(Error{.code = ErrorCode::limit_exceeded, .message = std::format("out of memory for buffer '{}' of {} bytes", d.label, d.size)});
    buffer->metal.label = ns(d.label);
    buffer->desc = d;
    buffer->allocation = std::make_unique<Allocation>(*this, buffer->metal, d.category, buffer->metal.allocatedSize);
    return buffer;
}

Result<BumpAllocator::Slice> BumpAllocator::allocate(DeviceState& device, std::uint64_t size, std::uint64_t alignment) {
    for (Block& block : blocks_) {
        const std::uint64_t offset = (block.used + alignment - 1) / alignment * alignment;
        if (offset + size > block.buffer->desc.size) continue;
        block.used = offset + size;
        return Slice{block.buffer, offset};
    }
    auto buffer = device.make_buffer({.size = std::max(size, block_size_), .memory = memory_, .category = MemoryCategory::staging,
                                      .label = memory_ == MemoryType::gpu ? "scratch" : "upload"});
    if (!buffer) return std::unexpected(std::move(buffer.error()));
    blocks_.push_back({*buffer, size});
    return Slice{std::move(*buffer), 0};
}

void BumpAllocator::recycle() {
    std::uint64_t kept = 0;
    std::vector<Block> keep;
    for (Block& block : blocks_) {
        if (kept + block.buffer->desc.size > keep_size_) continue;
        kept += block.buffer->desc.size;
        keep.push_back({std::move(block.buffer), 0});
    }
    blocks_ = std::move(keep);
}

namespace {

template <class H>
Error stale(H handle, std::string_view kind) {
    return {.code = ErrorCode::not_found,
            .message = std::format("stale or invalid {} handle (index {}, generation {})", kind, handle.index, handle.generation)};
}

template <class H, class T>
void drop(DeviceState& device, HandleTable<H, T>& table, H handle) {
    if (auto object = table.remove(handle)) {
        std::uint64_t bytes = 0;
        if constexpr (requires { object->allocation; }) bytes = object->allocation ? object->allocation->bytes : 0;
        device.retire(std::move(object), bytes);
    }
    device.collect();
}

Result<void> check(const TextureDesc& d, const Limits& limits) {
    const auto bad = [&](std::string_view path, std::string message) {
        return fail(Error{.code = ErrorCode::invalid_value, .message = std::format("texture '{}': {}", d.label, message), .path = std::string(path)});
    };
    if (to_metal(d.format) == MTLPixelFormatInvalid) return bad("format", "no format");
    const std::uint32_t max = d.kind == TextureKind::d3 ? 2048 : limits.max_texture_size_2d;
    if (d.width == 0 || d.height == 0 || d.depth_or_layers == 0 || d.width > max || d.height > max || d.depth_or_layers > 2048)
        return bad("width", std::format("size {}x{}x{} is outside 1 to {}", d.width, d.height, d.depth_or_layers, max));
    if (d.kind == TextureKind::d2 && d.depth_or_layers != 1) return bad("depth_or_layers", "a 2D texture has one layer");
    if (d.kind == TextureKind::cube && (d.depth_or_layers != 6 || d.width != d.height)) return bad("depth_or_layers", "a cube has six square layers");
    const std::uint32_t largest = std::max({d.width, d.height, d.kind == TextureKind::d3 ? d.depth_or_layers : 1u});
    if (d.mips == 0 || d.mips > static_cast<std::uint32_t>(std::bit_width(largest))) return bad("mips", std::format("{} mips do not fit", d.mips));
    if (static_cast<unsigned>(d.usage) == 0) return bad("usage", "no usage");
    if (has(d.usage, TextureUsage::storage_atomic) && d.format != Format::r32_uint) return bad("usage", "atomics need r32_uint");
    if (has(d.usage, TextureUsage::storage) && (is_depth(d.format) || d.format == Format::rgba8_srgb || d.format == Format::bgra8_srgb))
        return bad("usage", std::format("{} cannot be a storage texture", to_string(d.format)));
    return {};
}

std::shared_ptr<Texture> wrap(id<MTLTexture> metal, const TextureDesc& desc) {
    auto texture = std::make_shared<Texture>();
    metal.label = ns(desc.label);
    texture->metal = metal;
    texture->desc = desc;
    texture->uses.assign(desc.mips, Use::none);
    return texture;
}

template <class T>
Result<void> change_residency(DeviceState& device, std::shared_ptr<T> object, bool resident) {
    Allocation* const allocation = object->allocation.get();
    if (allocation == nullptr)
        return device.failure("set resident", Error{.code = ErrorCode::invalid_value, .message = "a placed texture follows its heap"});
    if (resident) {
        allocation->restore();
    } else if (const std::uint64_t ticket = allocation->request_eviction(); ticket != 0) {
        device.retire(std::move(object), 0, [allocation, ticket] { allocation->evict(ticket); });
        device.collect();
    }
    return {};
}

}  // namespace

void destroy(DeviceState& d, BufferHandle h) { drop(d, d.buffers, h); }
void destroy(DeviceState& d, TextureHandle h) { drop(d, d.textures, h); }
void destroy(DeviceState& d, HeapHandle h) { drop(d, d.heaps, h); }
void destroy(DeviceState& d, AccelHandle h) { drop(d, d.accels, h); }
void destroy(DeviceState& d, SamplerHandle h) { drop(d, d.samplers, h); }
void destroy(DeviceState& d, PipelineHandle h) { drop(d, d.pipelines, h); }
void destroy(DeviceState& d, UpscalerHandle h) { drop(d, d.upscalers, h); }
void destroy(DeviceState& d, SwapchainHandle h) {
    if (const auto swapchain = d.swapchains.get(h)) {
        if (swapchain->image) destroy(d, swapchain->image);
        const std::lock_guard lock(d.submit_mutex);
        [d.queues[0].metal removeResidencySet:swapchain->layer.residencySet];
    }
    drop(d, d.swapchains, h);
}

}  // namespace detail

using namespace detail;

Result<Owned<BufferHandle>> Device::create_buffer(const BufferDesc& desc) {
    @autoreleasepool {
        auto buffer = state_->make_buffer(desc);
        if (!buffer) return state_->failure("create buffer", std::move(buffer.error()));
        return Owned<BufferHandle>(state_, state_->buffers.insert(std::move(*buffer)));
    }
}

Result<std::span<std::byte>> Device::map(BufferHandle handle) {
    const auto buffer = state_->buffers.get(handle);
    if (!buffer) return state_->failure("map", stale(handle, "buffer"));
    if (buffer->desc.memory == MemoryType::gpu)
        return state_->failure("map", Error{.code = ErrorCode::invalid_value, .message = std::format("buffer '{}' is in GPU memory", buffer->desc.label)});
    return std::span(static_cast<std::byte*>(buffer->metal.contents), buffer->desc.size);
}

Result<Owned<HeapHandle>> Device::create_heap(const HeapDesc& desc) {
    @autoreleasepool {
        MTLHeapDescriptor* d = [MTLHeapDescriptor new];
        d.type = MTLHeapTypePlacement;
        d.storageMode = MTLStorageModePrivate;
        d.hazardTrackingMode = MTLHazardTrackingModeUntracked;
        d.size = desc.size;
        auto heap = std::make_shared<Heap>();
        heap->metal = desc.size == 0 ? nil : [state_->metal newHeapWithDescriptor:d];
        if (heap->metal == nil)
            return state_->failure("create heap", Error{.code = ErrorCode::limit_exceeded,
                                                        .message = std::format("cannot allocate heap '{}' of {} bytes", desc.label, desc.size)});
        heap->metal.label = ns(desc.label);
        heap->desc = desc;
        {
            const std::lock_guard lock(state_->memory_mutex);
            [state_->kept_heaps addObject:heap->metal];
        }
        heap->allocation = std::make_unique<Allocation>(*state_, heap->metal, desc.category, heap->metal.currentAllocatedSize);
        return Owned<HeapHandle>(state_, state_->heaps.insert(std::move(heap)));
    }
}

Result<Footprint> Device::footprint(const TextureDesc& desc) {
    @autoreleasepool {
        if (auto ok = check(desc, state_->limits); !ok) return state_->failure("footprint", std::move(ok.error()));
        const MTLSizeAndAlign size = [state_->metal heapTextureSizeAndAlignWithDescriptor:to_metal(desc)];
        return Footprint{size.size, size.align};
    }
}

Result<Owned<TextureHandle>> Device::create_texture(const TextureDesc& desc) {
    @autoreleasepool {
        if (auto ok = check(desc, state_->limits); !ok) return state_->failure("create texture", std::move(ok.error()));
        const id<MTLTexture> metal = [state_->metal newTextureWithDescriptor:to_metal(desc)];
        if (metal == nil)
            return state_->failure("create texture", Error{.code = ErrorCode::limit_exceeded, .message = std::format("out of memory for texture '{}'", desc.label)});
        auto texture = wrap(metal, desc);
        texture->allocation = std::make_unique<Allocation>(*state_, metal, desc.category, metal.allocatedSize);
        return Owned<TextureHandle>(state_, state_->textures.insert(std::move(texture)));
    }
}

Result<Owned<TextureHandle>> Device::create_placed_texture(const TextureDesc& desc, HeapHandle heap_handle, std::uint64_t offset) {
    @autoreleasepool {
        const auto heap = state_->heaps.get(heap_handle);
        if (!heap) return state_->failure("create placed texture", stale(heap_handle, "heap"));
        const auto size = footprint(desc);
        if (!size) return std::unexpected(size.error());
        if (offset % size->alignment != 0 || offset + size->size > heap->desc.size)
            return state_->failure("create placed texture",
                Error{.code = ErrorCode::invalid_value, .message = std::format("texture '{}' needs {} bytes aligned to {}; offset {} does not fit heap '{}' of {}", desc.label,
                                             size->size, size->alignment, offset, heap->desc.label, heap->desc.size), .path = "offset"});
        const id<MTLTexture> metal = [heap->metal newTextureWithDescriptor:to_metal(desc) offset:offset];
        if (metal == nil) return state_->failure("create placed texture", Error{.message = std::format("Metal refused texture '{}'", desc.label)});
        auto texture = wrap(metal, desc);
        texture->heap = heap;
        return Owned<TextureHandle>(state_, state_->textures.insert(std::move(texture)));
    }
}

Result<Owned<SamplerHandle>> Device::create_sampler(const SamplerDesc& desc) {
    @autoreleasepool {
        if (desc.max_anisotropy < 1 || desc.max_anisotropy > 16)
            return state_->failure("create sampler", Error{.code = ErrorCode::invalid_value, .message = "anisotropy must be 1 to 16", .path = "max_anisotropy"});
        MTLSamplerDescriptor* d = [MTLSamplerDescriptor new];
        d.supportArgumentBuffers = YES;
        d.minFilter = d.magFilter = desc.min_mag == Filter::linear ? MTLSamplerMinMagFilterLinear : MTLSamplerMinMagFilterNearest;
        d.mipFilter = desc.mip == Filter::linear ? MTLSamplerMipFilterLinear : MTLSamplerMipFilterNearest;
        const MTLSamplerAddressMode mode = desc.address == AddressMode::repeat   ? MTLSamplerAddressModeRepeat
                                           : desc.address == AddressMode::mirror ? MTLSamplerAddressModeMirrorRepeat
                                                                                 : MTLSamplerAddressModeClampToEdge;
        d.sAddressMode = d.tAddressMode = d.rAddressMode = mode;
        d.maxAnisotropy = desc.max_anisotropy;
        d.compareFunction = to_metal(desc.compare);
        d.label = ns(desc.label);
        auto sampler = std::make_shared<Sampler>();
        sampler->metal = [state_->metal newSamplerStateWithDescriptor:d];
        if (sampler->metal == nil) return state_->failure("create sampler", Error{.message = "Metal refused the sampler"});
        return Owned<SamplerHandle>(state_, state_->samplers.insert(std::move(sampler)));
    }
}

Result<Descriptor> Device::buffer_descriptor(BufferHandle handle, std::uint64_t offset) {
    const auto buffer = state_->buffers.get(handle);
    if (!buffer) return state_->failure("buffer descriptor", stale(handle, "buffer"));
    if (offset >= buffer->desc.size || offset % 4 != 0)
        return state_->failure("buffer descriptor", Error{.code = ErrorCode::invalid_value, .message = std::format("offset {} is unaligned or outside buffer '{}'", offset, buffer->desc.label), .path = "offset"});
    return Descriptor{buffer->metal.gpuAddress + offset};
}

namespace {
Result<Descriptor> view(DeviceState& device, const std::shared_ptr<Texture>& texture, std::uint32_t first, std::uint32_t count) {
    const std::uint32_t mips = texture->desc.mips;
    if (count == kAllMips && first < mips) count = mips - first;
    if (first >= mips || count == 0 || count > mips - first)
        return device.failure("texture descriptor", Error{.code = ErrorCode::invalid_value, .message = std::format("mips {}+{} are outside texture '{}' with {}", first, count, texture->desc.label, mips), .path = "first_mip"});
    const auto id_of = [](id<MTLTexture> t) { return Descriptor{t.gpuResourceID._impl}; };
    if (first == 0 && count == mips) return id_of(texture->metal);
    const std::lock_guard lock(texture->views_mutex);
    id<MTLTexture> __strong& cached = texture->views[{first, count}];
    if (cached == nil) {
        const NSUInteger slices = texture->desc.kind == TextureKind::d3 ? 1 : texture->desc.depth_or_layers;
        cached = [texture->metal newTextureViewWithPixelFormat:texture->metal.pixelFormat textureType:texture->metal.textureType
                                                        levels:NSMakeRange(first, count) slices:NSMakeRange(0, slices)];
        if (cached == nil) return device.failure("texture descriptor", Error{.message = "Metal refused the texture view"});
        cached.label = [NSString stringWithFormat:@"%s mips %u+%u", texture->desc.label.c_str(), first, count];
    }
    return id_of(cached);
}
}  // namespace

Result<Descriptor> Device::texture_descriptor(TextureHandle handle, std::uint32_t first_mip, std::uint32_t mip_count) {
    @autoreleasepool {
        const auto texture = state_->textures.get(handle);
        if (!texture) return state_->failure("texture descriptor", stale(handle, "texture"));
        if (!rhi::has(texture->desc.usage, TextureUsage::sampled))
            return state_->failure("texture descriptor", Error{.code = ErrorCode::invalid_value, .message = std::format("texture '{}' lacks sampled usage", texture->desc.label), .path = "usage"});
        return view(*state_, texture, first_mip, mip_count);
    }
}

Result<Descriptor> Device::storage_descriptor(TextureHandle handle, std::uint32_t mip) {
    @autoreleasepool {
        const auto texture = state_->textures.get(handle);
        if (!texture) return state_->failure("storage descriptor", stale(handle, "texture"));
        if (!rhi::has(texture->desc.usage, TextureUsage::storage) && !rhi::has(texture->desc.usage, TextureUsage::storage_atomic))
            return state_->failure("storage descriptor", Error{.code = ErrorCode::invalid_value, .message = std::format("texture '{}' lacks storage usage", texture->desc.label), .path = "usage"});
        return view(*state_, texture, mip, 1);
    }
}

Result<Descriptor> Device::sampler_descriptor(SamplerHandle handle) {
    const auto sampler = state_->samplers.get(handle);
    if (!sampler) return state_->failure("sampler descriptor", stale(handle, "sampler"));
    return Descriptor{sampler->metal.gpuResourceID._impl};
}

Result<void> Device::set_resident(BufferHandle handle, bool resident) {
    auto buffer = state_->buffers.get(handle);
    if (!buffer) return state_->failure("set resident", stale(handle, "buffer"));
    return change_residency(*state_, std::move(buffer), resident);
}

Result<void> Device::set_resident(TextureHandle handle, bool resident) {
    auto texture = state_->textures.get(handle);
    if (!texture) return state_->failure("set resident", stale(handle, "texture"));
    return change_residency(*state_, std::move(texture), resident);
}

Result<Owned<UpscalerHandle>> Device::create_upscaler(const UpscalerDesc& desc) {
    @autoreleasepool {
        if (auto ok = state_->need(Capability::temporal_upscaler, "an upscaler"); !ok) return state_->failure("create upscaler", std::move(ok.error()));
        const bool sized = desc.input_width > 0 && desc.input_height > 0 && desc.output_width >= desc.input_width && desc.output_height >= desc.input_height;
        MTLFXTemporalScalerDescriptor* d = [MTLFXTemporalScalerDescriptor new];
        d.colorTextureFormat = to_metal(desc.color);
        d.depthTextureFormat = to_metal(desc.depth);
        d.motionTextureFormat = to_metal(desc.motion);
        d.outputTextureFormat = to_metal(desc.output);
        d.inputWidth = desc.input_width;
        d.inputHeight = desc.input_height;
        d.outputWidth = desc.output_width;
        d.outputHeight = desc.output_height;
        d.autoExposureEnabled = desc.auto_exposure;
        d.requiresSynchronousInitialization = YES;  // otherwise the first frames run a slower interim version
        auto upscaler = std::make_shared<Upscaler>();
        upscaler->desc = desc;
        upscaler->fence = [state_->metal newFence];
        upscaler->metal = sized ? [d newTemporalScalerWithDevice:state_->metal compiler:state_->compiler] : nil;
        if (upscaler->metal == nil)
            return state_->failure("create upscaler", Error{.code = ErrorCode::invalid_value,
                .message = std::format("no scaler for {}x{} {} to {}x{} {}", desc.input_width, desc.input_height, to_string(desc.color),
                                       desc.output_width, desc.output_height, to_string(desc.output))});
        return Owned<UpscalerHandle>(state_, state_->upscalers.insert(std::move(upscaler)));
    }
}

Result<Owned<SwapchainHandle>> Device::create_swapchain(const SwapchainDesc& desc) {
    @autoreleasepool {
        if (desc.native_layer == nullptr || desc.width == 0 || desc.height == 0)
            return state_->failure("create swapchain", Error{.code = ErrorCode::invalid_value, .message = "needs a CAMetalLayer and a size"});
        const id layer = (__bridge id)desc.native_layer;
        if (![layer isKindOfClass:[CAMetalLayer class]])
            return state_->failure("create swapchain", Error{.code = ErrorCode::invalid_value, .message = "native_layer is not a CAMetalLayer", .path = "native_layer"});
        if (desc.format != Format::bgra8_srgb && desc.format != Format::bgra8_unorm && desc.format != Format::rgb10a2_unorm && desc.format != Format::rgba16_float)
            return state_->failure("create swapchain", Error{.code = ErrorCode::invalid_value, .message = std::format("a layer cannot show {}", to_string(desc.format)), .path = "format"});
        auto swapchain = std::make_shared<Swapchain>();
        swapchain->layer = layer;
        swapchain->desc = desc;
        swapchain->layer.device = state_->metal;
        swapchain->layer.pixelFormat = to_metal(desc.format);
        swapchain->layer.drawableSize = CGSizeMake(desc.width, desc.height);
        swapchain->layer.displaySyncEnabled = desc.vsync;
        const std::lock_guard lock(state_->submit_mutex);
        [state_->queues[0].metal addResidencySet:swapchain->layer.residencySet];
        return Owned<SwapchainHandle>(state_, state_->swapchains.insert(std::move(swapchain)));
    }
}

Result<TextureHandle> Device::acquire(SwapchainHandle handle) {
    @autoreleasepool {
        const auto swapchain = state_->swapchains.get(handle);
        if (!swapchain) return state_->failure("acquire", stale(handle, "swapchain"));
        if (swapchain->image) return state_->failure("acquire", Error{.code = ErrorCode::conflict, .message = "the last image was not presented"});
        swapchain->drawable = [swapchain->layer nextDrawable];
        if (swapchain->drawable == nil)
            return state_->failure("acquire", Error{.code = ErrorCode::timeout, .message = "no back buffer became free", .retryable = true});
        {
            const std::lock_guard lock(state_->submit_mutex);
            [state_->queues[0].metal waitForDrawable:swapchain->drawable];
        }
        const id<MTLTexture> metal = swapchain->drawable.texture;
        auto texture = wrap(metal, {.format = swapchain->desc.format, .width = static_cast<std::uint32_t>(metal.width),
                                    .height = static_cast<std::uint32_t>(metal.height), .usage = TextureUsage::attachment, .label = "back buffer"});
        swapchain->image = state_->textures.insert(std::move(texture));
        return swapchain->image;
    }
}

Result<void> Device::present(SwapchainHandle handle) {
    @autoreleasepool {
        const auto swapchain = state_->swapchains.get(handle);
        if (!swapchain) return state_->failure("present", stale(handle, "swapchain"));
        const auto texture = state_->textures.get(swapchain->image);
        if (!texture) return state_->failure("present", Error{.code = ErrorCode::conflict, .message = "no image was acquired"});
        {
            const std::lock_guard lock(state_->submit_mutex);
            if (texture->uses[0] != Use::present)
                return state_->failure("present", Error{.code = ErrorCode::conflict,
                                                        .message = std::format("the back buffer is in use {}, not present", to_string(texture->uses[0]))});
            [state_->queues[0].metal signalDrawable:swapchain->drawable];
        }
        [swapchain->drawable present];
        destroy(*state_, std::exchange(swapchain->image, {}));
        swapchain->drawable = nil;
        return {};
    }
}

}  // namespace aether::rhi
