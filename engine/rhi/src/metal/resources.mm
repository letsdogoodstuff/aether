#include <algorithm>
#include <format>
#include <mutex>
#include <vector>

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
        case Format::bc1_unorm: return MTLPixelFormatBC1_RGBA;
        case Format::bc1_srgb: return MTLPixelFormatBC1_RGBA_sRGB;
        case Format::bc3_unorm: return MTLPixelFormatBC3_RGBA;
        case Format::bc3_srgb: return MTLPixelFormatBC3_RGBA_sRGB;
        case Format::bc4_unorm: return MTLPixelFormatBC4_RUnorm;
        case Format::bc5_unorm: return MTLPixelFormatBC5_RGUnorm;
        case Format::bc6h_ufloat: return MTLPixelFormatBC6H_RGBUfloat;
        case Format::bc6h_float: return MTLPixelFormatBC6H_RGBFloat;
        case Format::bc7_unorm: return MTLPixelFormatBC7_RGBAUnorm;
        case Format::bc7_srgb: return MTLPixelFormatBC7_RGBAUnorm_sRGB;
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
    buffer->allocation = allocate(buffer->metal, d.category, buffer->metal.allocatedSize);
    return buffer;
}

std::shared_ptr<Texture> wrap(id<MTLTexture> metal, const TextureDesc& desc) {
    auto texture = std::make_shared<Texture>();
    metal.label = ns(desc.label);
    texture->metal = metal;
    texture->desc = desc;
    texture->uses.assign(desc.mips, Use::none);
    return texture;
}

}  // namespace detail

using namespace detail;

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
        heap->allocation = state_->allocate(heap->metal, desc.category, heap->metal.currentAllocatedSize);
        return Owned<HeapHandle>(state_, state_->heaps.insert(std::move(heap)));
    }
}

Result<Footprint> Device::footprint(const TextureDesc& desc) {
    @autoreleasepool {
        if (auto ok = check(*state_, desc); !ok) return state_->failure("footprint", std::move(ok.error()));
        const MTLSizeAndAlign size = [state_->metal heapTextureSizeAndAlignWithDescriptor:to_metal(desc)];
        return Footprint{size.size, size.align};
    }
}

Result<Owned<TextureHandle>> Device::create_texture(const TextureDesc& desc) {
    @autoreleasepool {
        if (auto ok = check(*state_, desc); !ok) return state_->failure("create texture", std::move(ok.error()));
        const id<MTLTexture> metal = [state_->metal newTextureWithDescriptor:to_metal(desc)];
        if (metal == nil)
            return state_->failure("create texture", Error{.code = ErrorCode::limit_exceeded, .message = std::format("out of memory for texture '{}'", desc.label)});
        auto texture = wrap(metal, desc);
        texture->allocation = state_->allocate(metal, desc.category, metal.allocatedSize);
        return Owned<TextureHandle>(state_, state_->textures.insert(std::move(texture)));
    }
}

Result<Owned<TextureHandle>> Device::create_placed_texture(const TextureDesc& desc, HeapHandle heap_handle, std::uint64_t offset) {
    @autoreleasepool {
        const auto heap = state_->heaps.get(heap_handle);
        if (!heap) return state_->failure("create placed texture", stale(heap_handle, "heap"));
        const auto size = footprint(desc);
        if (!size) return std::unexpected(size.error());
        if (offset % size->alignment != 0 || offset > heap->desc.size || size->size > heap->desc.size - offset)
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
        const auto mode = [](AddressMode a) {
            return a == AddressMode::repeat   ? MTLSamplerAddressModeRepeat
                   : a == AddressMode::mirror ? MTLSamplerAddressModeMirrorRepeat
                                              : MTLSamplerAddressModeClampToEdge;
        };
        d.sAddressMode = mode(desc.address.u);
        d.tAddressMode = d.rAddressMode = mode(desc.address.v);
        d.maxAnisotropy = desc.max_anisotropy;
        d.compareFunction = to_metal(desc.compare);
        d.label = ns(desc.label);
        auto sampler = std::make_shared<Sampler>();
        sampler->metal = [state_->metal newSamplerStateWithDescriptor:d];
        if (sampler->metal == nil) return state_->failure("create sampler", Error{.message = "Metal refused the sampler"});
        return Owned<SamplerHandle>(state_, state_->samplers.insert(std::move(sampler)));
    }
}

Result<Descriptor> Device::buffer_descriptor(BufferHandle handle, std::uint64_t offset, std::uint32_t stride) {
    const auto buffer = state_->buffers.get(handle);
    if (!buffer) return state_->failure("buffer descriptor", stale(handle, "buffer"));
    if (auto wrong = check_buffer_view(buffer->desc, offset, stride)) return state_->failure("buffer descriptor", std::move(*wrong));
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

// MetalFX never frees a temporal scaler: it and its filter hold each other (docs/architecture/rhi.md). So the next one of the
// same kind is one that was given back. These are weak: whoever frees scalers, a later macOS for one, leaves nothing here.
namespace {

struct SpareScaler {
    __weak id<MTL4FXTemporalScaler> metal;
    __weak id<MTLDevice> device;
    std::shared_ptr<std::atomic<int>> in_flight;
    std::shared_ptr<std::atomic<bool>> stuck;
    UpscalerDesc desc;
};

std::mutex spare_mutex;
std::vector<SpareScaler>& spare_scalers() {
    static std::vector<SpareScaler>& all = *new std::vector<SpareScaler>;  // for upscalers that go after the static objects
    return all;
}

id<MTL4FXTemporalScaler> spare_scaler(id<MTLDevice> device, const UpscalerDesc& d) {
    const std::lock_guard lock(spare_mutex);
    auto& all = spare_scalers();
    std::erase_if(all, [](const SpareScaler& s) { return s.metal == nil || s.device == nil || *s.stuck; });
    const auto found = std::ranges::find_if(all, [&](const SpareScaler& s) {
        const UpscalerDesc& o = s.desc;
        return s.device == device && *s.in_flight == 0 && o.color == d.color && o.depth == d.depth && o.motion == d.motion && o.output == d.output && o.input_width == d.input_width &&
               o.input_height == d.input_height && o.output_width == d.output_width && o.output_height == d.output_height && o.auto_exposure == d.auto_exposure;
    });
    if (found == all.end()) return nil;
    const id<MTL4FXTemporalScaler> metal = found->metal;
    all.erase(found);
    return metal;
}

}  // namespace

// One that was given back, or a new one. Nil if MetalFX refuses.
id<MTL4FXTemporalScaler> detail::DeviceState::make_scaler(const UpscalerDesc& desc) {
    if (const id<MTL4FXTemporalScaler> spare = spare_scaler(metal, desc); spare != nil) return spare;
    if (desc.input_width == 0 || desc.input_height == 0 || desc.output_width < desc.input_width || desc.output_height < desc.input_height) return nil;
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
    const auto turn = compile_turn();
    const auto note = [&] {
        const std::lock_guard lock(feedback->mutex);
        feedback->scaler_made = now();
    };
    note();
    const id<MTL4FXTemporalScaler> made = [d newTemporalScalerWithDevice:metal compiler:compiler];
    if (made != nil) note();
    return made;
}

detail::Upscaler::~Upscaler() {
    @autoreleasepool {
        if (metal == nil || !failure.empty() || *stuck) return;  // after a failure its encoder may still be open
        // It would keep the pictures as well.
        metal.colorTexture = metal.depthTexture = metal.motionTexture = metal.outputTexture = metal.exposureTexture = nil;
        metal.fence = nil;
        const std::lock_guard lock(spare_mutex);
        spare_scalers().push_back({.metal = metal, .device = device, .in_flight = in_flight, .stuck = stuck, .desc = desc});
    }
}

Result<Owned<UpscalerHandle>> Device::create_upscaler(const UpscalerDesc& desc) {
    @autoreleasepool {
        if (auto ok = state_->alive("create upscaler"); !ok) return std::unexpected(std::move(ok.error()));  // MetalFX may use the GPU for it
        if (auto ok = state_->need(Capability::temporal_upscaler, "an upscaler"); !ok) return state_->failure("create upscaler", std::move(ok.error()));
        if (no_more_scalers)
            return state_->failure("create upscaler", Error{.code = ErrorCode::capability_missing, .message = "MetalFX is not used any more: " + why_no_more_scalers()});
        const auto plain = [](Format f) { return f != Format::undefined && f < Format::count && !is_depth(f) && !is_block(f) && !is_integer(f); };
        if (!plain(desc.color) || !plain(desc.output) || !plain(desc.motion) || !(is_depth(desc.depth) || desc.depth == Format::r32_float))
            return state_->failure("create upscaler", Error{.code = ErrorCode::invalid_value, .message = std::format("cannot scale {} with depth {} and motion {} to {}", to_string(desc.color), to_string(desc.depth),
                                                                                                              to_string(desc.motion), to_string(desc.output)), .path = "color"});
        auto upscaler = std::make_shared<Upscaler>();
        upscaler->desc = desc;
        upscaler->fence = [state_->metal newFence];
        upscaler->device = state_->metal;
        upscaler->metal = state_->make_scaler(desc);
        if (upscaler->metal == nil)
            return state_->failure("create upscaler", Error{.code = ErrorCode::invalid_value,
                .message = std::format("no scaler for {}x{} {} to {}x{} {}", desc.input_width, desc.input_height, to_string(desc.color),
                                       desc.output_width, desc.output_height, to_string(desc.output))});
        return Owned<UpscalerHandle>(state_, state_->upscalers.insert(std::move(upscaler)));
    }
}

}  // namespace aether::rhi
