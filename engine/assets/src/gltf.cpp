// glTF to Model. fastgltf parses the JSON; every byte of buffer data is read here, with our own bounds
// checks, from the bytes in the SourceBundle. fastgltf never touches the file system.

#include <meshoptimizer.h>
#include <fastgltf/core.hpp>
#include <fastgltf/types.hpp>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <exception>
#include <format>
#include <map>
#include <numbers>
#include <set>
#include <span>
#include <tuple>
#include <atomic>

#include "aether/assets/import.h"
#include "aether/assets/mesh.h"
#include "aether/assets/scene.h"
#include "aether/assets/texture.h"
#include "aether/scene/schema.h"
#include "bake.h"
#include "budget.h"
#include "hash.h"
#include "source.h"
#include "stl.h"
#include "store.h"
#include "watch.h"

namespace aether::assets {
namespace {

namespace fg = fastgltf;

// Mips above the setting are dropped (build_mips), which nobody should have to find out from the picture.
void note_reduced_size(std::vector<Warning>& warnings, std::array<std::uint32_t, 2> size, std::uint32_t most, std::string path) {
    if (std::max(size[0], size[1]) <= most) return;
    std::array<std::uint32_t, 2> to = size;
    while (std::max(to[0], to[1]) > most) to = {std::max(1u, to[0] / 2), std::max(1u, to[1] / 2)};
    warnings.push_back({"reduced_size", std::format("an image of {}x{} was reduced to {}x{}", size[0], size[1], to[0], to[1]), std::move(path)});
}

inline constexpr std::size_t kMaxWarnings = 200;
inline constexpr float kPi = std::numbers::pi_v<float>;

// Extensions whose data is used. A required extension outside this list fails the import.
constexpr std::string_view kSupported[] = {
    "KHR_lights_punctual",           "KHR_materials_emissive_strength", "KHR_materials_pbrSpecularGlossiness",
    "KHR_materials_unlit",           "KHR_mesh_quantization",           "KHR_texture_transform",
    "KHR_materials_clearcoat",       "KHR_materials_ior",               "KHR_materials_specular",
    "KHR_materials_transmission",    "KHR_materials_volume",
};
constexpr auto kParserExtensions =
    fg::Extensions::KHR_lights_punctual | fg::Extensions::KHR_materials_emissive_strength |
    fg::Extensions::KHR_materials_pbrSpecularGlossiness | fg::Extensions::KHR_materials_unlit |
    fg::Extensions::KHR_mesh_quantization | fg::Extensions::KHR_texture_transform |
    fg::Extensions::KHR_materials_clearcoat | fg::Extensions::KHR_materials_ior |
    fg::Extensions::KHR_materials_specular | fg::Extensions::KHR_materials_transmission |
    fg::Extensions::KHR_materials_volume;

inline constexpr float kNarrowestCone = 0.02f;  // radians, half angle

// SpotLight.lumens is the flux the cone emits. This is the inverse, step for step, of what the renderer
// computes from it (engine/render/src/render_scene.cpp), so the source's candela comes back.
float spot_lumens(float candela, float inner_angle, float outer_angle) {
    const float cos_outer = std::cos(outer_angle);
    const float cos_inner = std::max(std::cos(inner_angle), cos_outer + 1e-4f);
    return std::min(1e9f, candela * (2 * kPi * ((1 - cos_inner) + (cos_inner - cos_outer) / 2)));
}

float finite_or(float v, float fallback) { return std::isfinite(v) ? v : fallback; }
float clamped(float v, float low, float high, float fallback) { return std::clamp(finite_or(v, fallback), low, high); }
float unit(float v, float fallback) { return clamped(v, 0, 1, fallback); }

using Bytes = std::span<const std::byte>;
Bytes as_bytes(std::string_view s) { return std::as_bytes(std::span(s.data(), s.size())); }

// Where fastgltf puts the binary chunk and data URIs.
using Decoded = std::vector<LargeVector<std::byte>>;

fg::BufferInfo decoded_buffer(std::uint64_t size, void* user) {
    Decoded& decoded = *static_cast<Decoded*>(user);
    // Padded for the base64 decoder, which may write past the end of what it was asked for.
    decoded.emplace_back(static_cast<std::size_t>(size) + 64);
    return {decoded.back().data(), static_cast<fg::CustomBufferId>(decoded.size() - 1)};
}

// The source for fastgltf to read, with the padding its JSON parser wants. Its own GltfDataBuffer
// would leave a freed copy of the file behind.
class SourceData final : public fg::GltfDataGetter {
public:
    explicit SourceData(Bytes source) : size_(source.size()), bytes_(source.size() + 128) /* simdjson asks for 64 */ {
        std::ranges::copy(source, bytes_.begin());
    }
    void read(void* to, std::size_t count) override {
        std::memcpy(to, bytes_.data() + at_, count);
        at_ += count;
    }
    std::span<std::byte> read(std::size_t count, std::size_t) override {
        const std::span<std::byte> out(bytes_.data() + at_, count);
        at_ += count;
        return out;
    }
    void reset() override { at_ = 0; }
    std::size_t bytesRead() override { return at_; }
    std::size_t totalSize() override { return size_; }

private:
    std::size_t size_, at_ = 0;
    LargeVector<std::byte> bytes_;
};

// A rough, quick reduction (2x2 averages of the stored bytes) for textures that are decoded again later.
bool shrink_to_preview(Mip& mip, const ImportSettings& settings) {
    const std::uint32_t limit = std::min(kPreviewTextureSize, settings.max_texture_size);
    bool shrunk = false;
    while (mip.width > limit || mip.height > limit) {
        Mip half;
        half.width = std::max(1u, mip.width / 2);
        half.height = std::max(1u, mip.height / 2);
        half.bytes.resize(std::size_t{half.width} * half.height * 4);
        for (std::uint32_t y = 0; y < half.height; ++y) {
            const std::size_t rows[2] = {std::size_t{std::min(y * 2, mip.height - 1)} * mip.width,
                                         std::size_t{std::min(y * 2 + 1, mip.height - 1)} * mip.width};
            for (std::uint32_t x = 0; x < half.width; ++x) {
                const std::size_t columns[2] = {std::min(x * 2, mip.width - 1), std::min(x * 2 + 1, mip.width - 1)};
                for (std::size_t c = 0; c < 4; ++c) {
                    unsigned sum = 2;
                    for (const std::size_t row : rows) {
                        for (const std::size_t column : columns) sum += static_cast<unsigned>(mip.bytes[(row + column) * 4 + c]);
                    }
                    half.bytes[(std::size_t{y} * half.width + x) * 4 + c] = static_cast<decltype(half.bytes)::value_type>(sum / 4);
                }
            }
        }
        mip = std::move(half);
        shrunk = true;
    }
    return shrunk;
}

Warning preview_warning() {
    return {"texture_preview", "textures are shown reduced until the full ones are ready", ""};
}

// What a texture is made from and how: equal keys make equal textures, for equal compression.
std::string texture_key(const std::string& digest, const TextureData& how, bool weighted, const ImportSettings& settings) {
    return digest_of(std::format("{} {} {} {} {} {} {} {} {} {} {}", kImporterVersion, digest, static_cast<int>(how.usage),
                                 how.srgb, static_cast<int>(how.wrap_u), static_cast<int>(how.wrap_v), how.nearest,
                                 how.alpha_cutoff, weighted, settings.max_texture_size, static_cast<int>(settings.compression)));
}

struct Importer {
    const SourceBundle& bundle;
    const ImportSettings& settings;
    const ImportLimits& limits;
    JobSystem* jobs;
    const KeepUncompressed& keep_uncompressed;
    TextureStore* textures_elsewhere;  // may be null
    fg::Asset asset{};
    Model model{};
    Decoded owned{};
    std::vector<Bytes> buffers{};
    std::size_t decoded = 0;  // bytes expanded from accessors so far
    std::vector<std::int32_t> node_remap{};  // glTF node -> Model node

    void warn(std::string code, std::string message, std::string path = {}) {
        if (model.warnings.size() < kMaxWarnings) {
            model.warnings.push_back({std::move(code), std::move(message), std::move(path)});
        }
    }
    static std::unexpected<Errors> bad(std::string message, std::string path) {
        return fail(ErrorCode::invalid_value, std::move(message), std::move(path));
    }

    Result<Bytes> view_bytes(std::size_t index, const std::string& path) {
        if (index >= asset.bufferViews.size()) return bad("buffer view index is out of range", path);
        const fg::BufferView& view = asset.bufferViews[index];
        if (view.meshoptCompression) return bad("compressed buffer views are not supported", path);
        if (view.bufferIndex >= buffers.size()) return bad("buffer index is out of range", path);
        const Bytes buffer = buffers[view.bufferIndex];
        if (view.byteOffset > buffer.size() || view.byteLength > buffer.size() - view.byteOffset) {
            return bad("buffer view reaches past the end of its buffer", path);
        }
        return buffer.subspan(view.byteOffset, view.byteLength);
    }

    Bytes custom_bytes(fg::CustomBufferId id) const {
        if (id >= owned.size()) return {};
        return Bytes(owned[id].data(), owned[id].size() - 64);
    }

    Result<void> load_buffers() {
        for (std::size_t i = 0; i < asset.buffers.size(); ++i) {
            const fg::Buffer& buffer = asset.buffers[i];
            const std::string path = index_path("buffers", i);
            Bytes data;
            if (const auto* uri = std::get_if<fg::sources::URI>(&buffer.data)) {
                const auto file = bundle.files.find(std::string(uri->uri->string()));
                if (file == bundle.files.end()) return bad("buffer file was not collected", path);
                data = as_bytes(file->second);
                if (uri->fileByteOffset > data.size()) return bad("buffer offset is past the file", path);
                data = data.subspan(uri->fileByteOffset);
            } else if (const auto* array = std::get_if<fg::sources::Array>(&buffer.data)) {
                data = Bytes(array->bytes.data(), array->bytes.size());
            } else if (const auto* vector = std::get_if<fg::sources::Vector>(&buffer.data)) {
                data = Bytes(vector->bytes.data(), vector->bytes.size());
            } else if (const auto* custom = std::get_if<fg::sources::CustomBuffer>(&buffer.data)) {
                data = custom_bytes(custom->id);
            } else if (const auto* bytes = std::get_if<fg::sources::ByteView>(&buffer.data)) {
                data = Bytes(bytes->bytes.data(), bytes->bytes.size());
            } else {
                return bad("buffer has no data", path);
            }
            if (buffer.byteLength > data.size()) return bad("buffer is shorter than its byteLength (truncated)", path);
            buffers.push_back(data.first(buffer.byteLength));
        }
        return {};
    }

    static std::size_t component_size(fg::ComponentType type) {
        switch (type) {
            case fg::ComponentType::Byte:
            case fg::ComponentType::UnsignedByte: return 1;
            case fg::ComponentType::Short:
            case fg::ComponentType::UnsignedShort: return 2;
            case fg::ComponentType::UnsignedInt:
            case fg::ComponentType::Float: return 4;
            default: return 0;
        }
    }
    template <class T>
    static T load(const std::byte* p) {
        T v;
        std::memcpy(&v, p, sizeof v);
        return v;
    }
    static std::uint32_t load_uint(const std::byte* p, fg::ComponentType type) {
        if (type == fg::ComponentType::UnsignedByte) return load<std::uint8_t>(p);
        if (type == fg::ComponentType::UnsignedShort) return load<std::uint16_t>(p);
        return load<std::uint32_t>(p);
    }
    static float load_float(const std::byte* p, fg::ComponentType type, bool normalized) {
        switch (type) {
            case fg::ComponentType::Byte: {
                const float v = load<std::int8_t>(p);
                return normalized ? std::max(v / 127.0f, -1.0f) : v;
            }
            case fg::ComponentType::UnsignedByte: return load<std::uint8_t>(p) / (normalized ? 255.0f : 1.0f);
            case fg::ComponentType::Short: {
                const float v = load<std::int16_t>(p);
                return normalized ? std::max(v / 32767.0f, -1.0f) : v;
            }
            case fg::ComponentType::UnsignedShort: return load<std::uint16_t>(p) / (normalized ? 65535.0f : 1.0f);
            case fg::ComponentType::UnsignedInt: return static_cast<float>(load<std::uint32_t>(p));
            default: return load<float>(p);
        }
    }

    // Calls store(element, component, pointer) for every component, after checking that all of them
    // are inside their views. Elements without data are left to the caller's zero initialisation.
    template <class Store>
    Result<void> read_elements(const fg::Accessor& a, std::size_t components, const std::string& path, Store&& store) {
        const std::size_t size = component_size(a.componentType);
        const std::size_t element = size * components;
        if (a.bufferViewIndex) {
            auto view = view_bytes(*a.bufferViewIndex, path);
            if (!view) return std::unexpected(std::move(view.error()));
            const std::size_t stride = asset.bufferViews[*a.bufferViewIndex].byteStride.value_or(element);
            if (stride < element || stride > 65536) return bad("byte stride does not fit the element", path);
            if (a.byteOffset > view->size() || element > view->size() - a.byteOffset ||
                a.count - 1 > (view->size() - a.byteOffset - element) / stride) {
                return bad("accessor reaches past the end of its buffer view", path);
            }
            for (std::size_t i = 0; i < a.count; ++i) {
                const std::byte* p = view->data() + a.byteOffset + i * stride;
                for (std::size_t c = 0; c < components; ++c) store(i, c, p + c * size);
            }
        }
        if (!a.sparse) return {};
        const fg::SparseAccessor& s = *a.sparse;
        const fg::ComponentType index_type = s.indexComponentType;
        if (index_type != fg::ComponentType::UnsignedByte && index_type != fg::ComponentType::UnsignedShort &&
            index_type != fg::ComponentType::UnsignedInt) {
            return bad("sparse indices must be unsigned integers", path);
        }
        const std::size_t index_size = component_size(index_type);
        auto indices = view_bytes(s.indicesBufferView, path);
        if (!indices) return std::unexpected(std::move(indices.error()));
        auto values = view_bytes(s.valuesBufferView, path);
        if (!values) return std::unexpected(std::move(values.error()));
        if (s.count > a.count || s.indicesByteOffset > indices->size() || s.valuesByteOffset > values->size() ||
            s.count > (indices->size() - s.indicesByteOffset) / index_size ||
            s.count > (values->size() - s.valuesByteOffset) / element) {
            return bad("sparse data is out of range", path);
        }
        for (std::size_t i = 0; i < s.count; ++i) {
            const std::size_t at = load_uint(indices->data() + s.indicesByteOffset + i * index_size, index_type);
            if (at >= a.count) return bad("sparse index is out of range", path);
            const std::byte* p = values->data() + s.valuesByteOffset + i * element;
            for (std::size_t c = 0; c < components; ++c) store(at, c, p + c * size);
        }
        return {};
    }

    Result<const fg::Accessor*> accessor(std::size_t index, std::initializer_list<fg::AccessorType> types,
                                         const std::string& path) {
        if (index >= asset.accessors.size()) return bad("accessor index is out of range", path);
        const fg::Accessor& a = asset.accessors[index];
        if (std::ranges::find(types, a.type) == types.end()) return bad("accessor has the wrong type", path);
        if (component_size(a.componentType) == 0) return bad("accessor has an unsupported component type", path);
        const std::size_t components = fg::getNumComponents(a.type);
        if (a.count == 0 || a.count > limits.max_decoded_bytes / (components * 4)) {
            return fail(a.count == 0 ? ErrorCode::invalid_value : ErrorCode::limit_exceeded,
                        "accessor count is zero or too large", path);
        }
        decoded += a.count * components * 4;
        if (decoded > limits.max_decoded_bytes) {
            return fail(ErrorCode::limit_exceeded, "decoded geometry exceeds the limit", path);
        }
        return &a;
    }

    // count * components floats, integers normalised as the accessor says.
    Result<LargeVector<float>> floats(std::size_t index, std::initializer_list<fg::AccessorType> types,
                                      const std::string& path, std::size_t* components_out = nullptr) {
        auto a = accessor(index, types, path);
        if (!a) return std::unexpected(std::move(a.error()));
        const std::size_t components = fg::getNumComponents((*a)->type);
        if (components_out) *components_out = components;
        LargeVector<float> out((*a)->count * components);
        const fg::ComponentType type = (*a)->componentType;
        const bool normalized = (*a)->normalized;
        auto read = read_elements(**a, components, path, [&](std::size_t i, std::size_t c, const std::byte* p) {
            out[i * components + c] = load_float(p, type, normalized);
        });
        if (!read) return std::unexpected(std::move(read.error()));
        return out;
    }

    Result<LargeVector<std::uint32_t>> uints(std::size_t index, std::initializer_list<fg::AccessorType> types,
                                             const std::string& path) {
        auto a = accessor(index, types, path);
        if (!a) return std::unexpected(std::move(a.error()));
        const fg::ComponentType type = (*a)->componentType;
        if (type != fg::ComponentType::UnsignedByte && type != fg::ComponentType::UnsignedShort &&
            type != fg::ComponentType::UnsignedInt) {
            return bad("accessor must hold unsigned integers", path);
        }
        const std::size_t components = fg::getNumComponents((*a)->type);
        LargeVector<std::uint32_t> out((*a)->count * components);
        auto read = read_elements(**a, components, path, [&](std::size_t i, std::size_t c, const std::byte* p) {
            out[i * components + c] = load_uint(p, type);
        });
        if (!read) return std::unexpected(std::move(read.error()));
        return out;
    }

    // --- textures and materials ---

    struct TextureRequest {
        std::size_t image = 0;
        TextureUsage usage = TextureUsage::color;
        bool srgb = false;
        Wrap wrap_u = Wrap::repeat, wrap_v = Wrap::repeat;
        bool nearest = false;
        float cutoff = -1;
        bool weighted = false;
        auto key() const { return std::tie(image, usage, srgb, wrap_u, wrap_v, nearest, cutoff, weighted); }
    };
    std::vector<TextureRequest> requests{};
    std::map<std::tuple<std::size_t, TextureUsage, bool, Wrap, Wrap, bool, float, bool>, std::size_t> request_places{};
    std::size_t triangle_count = 0, vertex_count = 0;  // of the primitives read so far

    static Wrap to_wrap(fg::Wrap w) {
        return w == fg::Wrap::ClampToEdge ? Wrap::clamp : w == fg::Wrap::MirroredRepeat ? Wrap::mirror : Wrap::repeat;
    }

    template <class Info>
    Result<TextureRef> texture_ref(const Info& info, TextureRequest request, const std::string& path) {
        TextureRef ref;
        if (info.textureIndex >= asset.textures.size()) return bad("texture index is out of range", path);
        const fg::Texture& texture = asset.textures[info.textureIndex];
        if (!texture.imageIndex) {
            warn("unsupported_texture", "texture has no PNG or JPEG image and was ignored", path);
            return ref;
        }
        if (*texture.imageIndex >= asset.images.size()) return bad("image index is out of range", path);
        request.image = *texture.imageIndex;
        if (texture.samplerIndex) {
            if (*texture.samplerIndex >= asset.samplers.size()) return bad("sampler index is out of range", path);
            const fg::Sampler& sampler = asset.samplers[*texture.samplerIndex];
            request.wrap_u = to_wrap(sampler.wrapS);
            request.wrap_v = to_wrap(sampler.wrapT);
            request.nearest = sampler.magFilter && *sampler.magFilter == fg::Filter::Nearest;
        }
        std::size_t uv = info.texCoordIndex;
        if (info.transform) {
            if (info.transform->texCoordIndex) uv = *info.transform->texCoordIndex;
            ref.offset = {finite_or(info.transform->uvOffset.x(), 0), finite_or(info.transform->uvOffset.y(), 0)};
            ref.scale = {finite_or(info.transform->uvScale.x(), 1), finite_or(info.transform->uvScale.y(), 1)};
            ref.rotation = finite_or(info.transform->rotation, 0);
        }
        if (uv > 1) {
            warn("unsupported_uv_set", "only TEXCOORD_0 and TEXCOORD_1 are imported", path);
            uv = 1;
        }
        ref.uv_set = static_cast<std::uint8_t>(uv);
        const auto [place, added] = request_places.try_emplace(request.key(), requests.size());
        ref.texture = static_cast<std::int32_t>(place->second);
        if (added) requests.push_back(request);
        return ref;
    }

    Result<void> materials() {
        for (std::size_t i = 0; i < asset.materials.size(); ++i) {
            const fg::Material& in = asset.materials[i];
            const std::string path = index_path("materials", i);
            MaterialData m;
            m.name = std::string(in.name);
            m.alpha_mode = in.alphaMode == fg::AlphaMode::Mask    ? AlphaMode::mask
                           : in.alphaMode == fg::AlphaMode::Blend ? AlphaMode::blend
                                                                  : AlphaMode::opaque;
            m.alpha_cutoff = clamped(in.alphaCutoff, 0, 1e6f, 0.5f);
            m.double_sided = in.doubleSided;
            m.unlit = in.unlit;

            TextureRequest colour{.usage = TextureUsage::color, .srgb = true};
            colour.weighted = m.alpha_mode != AlphaMode::opaque;
            if (m.alpha_mode == AlphaMode::mask) colour.cutoff = m.alpha_cutoff;

            auto take = [&](const auto& info, const TextureRequest& request, const char* field, TextureRef& out) -> Result<void> {
                auto ref = texture_ref(info, request, path + "." + field);
                if (!ref) return std::unexpected(std::move(ref.error()));
                out = *ref;
                return {};
            };

            const fg::PBRData& pbr = in.pbrData;
            m.base_color = {unit(pbr.baseColorFactor.x(), 1), unit(pbr.baseColorFactor.y(), 1), unit(pbr.baseColorFactor.z(), 1)};
            m.opacity = unit(pbr.baseColorFactor.w(), 1);
            m.metallic = unit(pbr.metallicFactor, 1);
            m.roughness = unit(pbr.roughnessFactor, 1);
            if (pbr.baseColorTexture) {
                if (auto r = take(*pbr.baseColorTexture, colour, "baseColorTexture", m.base_color_texture); !r) return r;
            }
            if (pbr.metallicRoughnessTexture) {
                if (auto r = take(*pbr.metallicRoughnessTexture, {.usage = TextureUsage::data}, "metallicRoughnessTexture",
                                  m.metallic_roughness_texture); !r) return r;
            }
            if (in.specularGlossiness) {
                warn("approximated_material", "specular-glossiness is approximated as a dielectric", path);
                const auto& sg = *in.specularGlossiness;
                m.base_color = {unit(sg.diffuseFactor.x(), 1), unit(sg.diffuseFactor.y(), 1), unit(sg.diffuseFactor.z(), 1)};
                m.opacity = unit(sg.diffuseFactor.w(), 1);
                m.metallic = 0;
                m.roughness = 1 - unit(sg.glossinessFactor, 1);
                if (sg.diffuseTexture) {
                    if (auto r = take(*sg.diffuseTexture, colour, "diffuseTexture", m.base_color_texture); !r) return r;
                }
            }
            if (in.normalTexture) {
                m.normal_scale = clamped(in.normalTexture->scale, -100, 100, 1);
                if (auto r = take(*in.normalTexture, {.usage = TextureUsage::normal}, "normalTexture", m.normal_texture); !r) return r;
            }
            if (in.occlusionTexture) {
                m.occlusion_strength = unit(in.occlusionTexture->strength, 1);
                if (auto r = take(*in.occlusionTexture, {.usage = TextureUsage::data}, "occlusionTexture", m.occlusion_texture); !r) return r;
            }
            const Vec3 emissive{clamped(in.emissiveFactor.x(), 0, 1e6f, 0), clamped(in.emissiveFactor.y(), 0, 1e6f, 0),
                                clamped(in.emissiveFactor.z(), 0, 1e6f, 0)};
            const float peak = std::max({emissive.x, emissive.y, emissive.z});
            if (peak > 0) {
                m.emissive_color = {emissive.x / peak, emissive.y / peak, emissive.z / peak};
                m.emissive_nits = std::min(1e9f, peak * clamped(in.emissiveStrength, 0, 1e9f, 1) * settings.emissive_nits_per_unit);
                if (in.emissiveTexture) {
                    if (auto r = take(*in.emissiveTexture, {.usage = TextureUsage::color, .srgb = true}, "emissiveTexture",
                                      m.emissive_texture); !r) return r;
                }
            }
            m.ior = clamped(in.ior, 0, 100, 1.5f);
            const TextureRequest data{.usage = TextureUsage::data};
            if (in.specular) {
                const auto& s = *in.specular;
                m.specular = unit(s.specularFactor, 1);
                m.specular_color = {clamped(s.specularColorFactor.x(), 0, 1e6f, 1), clamped(s.specularColorFactor.y(), 0, 1e6f, 1),
                                    clamped(s.specularColorFactor.z(), 0, 1e6f, 1)};
                if (s.specularTexture) {
                    if (auto r = take(*s.specularTexture, data, "specularTexture", m.specular_texture); !r) return r;
                }
                if (s.specularColorTexture) {
                    if (auto r = take(*s.specularColorTexture, {.usage = TextureUsage::color, .srgb = true}, "specularColorTexture",
                                      m.specular_color_texture); !r) return r;
                }
            }
            if (in.clearcoat) {
                const auto& c = *in.clearcoat;
                m.clearcoat = unit(c.clearcoatFactor, 0);
                m.clearcoat_roughness = unit(c.clearcoatRoughnessFactor, 0);
                if (c.clearcoatTexture) {
                    if (auto r = take(*c.clearcoatTexture, data, "clearcoatTexture", m.clearcoat_texture); !r) return r;
                }
                if (c.clearcoatRoughnessTexture) {
                    if (auto r = take(*c.clearcoatRoughnessTexture, data, "clearcoatRoughnessTexture",
                                      m.clearcoat_roughness_texture); !r) return r;
                }
                if (c.clearcoatNormalTexture) {
                    m.clearcoat_normal_scale = clamped(c.clearcoatNormalTexture->scale, -100, 100, 1);
                    if (auto r = take(*c.clearcoatNormalTexture, {.usage = TextureUsage::normal}, "clearcoatNormalTexture",
                                      m.clearcoat_normal_texture); !r) return r;
                }
            }
            if (in.transmission) {
                m.transmission = unit(in.transmission->transmissionFactor, 0);
                if (in.transmission->transmissionTexture) {
                    if (auto r = take(*in.transmission->transmissionTexture, data, "transmissionTexture",
                                      m.transmission_texture); !r) return r;
                }
            }
            if (in.volume) {
                const auto& v = *in.volume;
                m.thickness = clamped(v.thicknessFactor, 0, 1e9f, 0);
                // Infinity, the default, is stored as 0.
                m.attenuation_distance = clamped(v.attenuationDistance, 0, 1e30f, 0);
                m.attenuation_color = {unit(v.attenuationColor.x(), 1), unit(v.attenuationColor.y(), 1),
                                       unit(v.attenuationColor.z(), 1)};
                if (v.thicknessTexture) {
                    if (auto r = take(*v.thicknessTexture, data, "thicknessTexture", m.thickness_texture); !r) return r;
                }
            }
            if (m.unlit) {
                // An unlit surface shows its colour and reflects nothing.
                m.emissive_color = m.base_color;
                m.emissive_nits = settings.emissive_nits_per_unit;
                m.emissive_texture = m.base_color_texture;
                m.base_color = {0, 0, 0};
                m.metallic = 0;
                m.roughness = 1;
            }
            // What is read but not drawn is said, never dropped in silence.
            std::string undrawn;
            const auto note = [&](bool there, std::string_view what) {
                if (there) undrawn += std::format("{}{}", undrawn.empty() ? "" : ", ", what);
            };
            note(in.ior != 1.5f, "KHR_materials_ior");
            note(static_cast<bool>(in.specular), "KHR_materials_specular");
            note(in.clearcoat && in.clearcoat->clearcoatFactor > 0, "KHR_materials_clearcoat");
            note(in.transmission && in.transmission->transmissionFactor > 0, "KHR_materials_transmission");
            note(static_cast<bool>(in.volume), "KHR_materials_volume");
            for (const TextureRef* t : {&m.base_color_texture, &m.metallic_roughness_texture, &m.normal_texture, &m.emissive_texture, &m.occlusion_texture})
                if (t->texture >= 0 && t->uv_set != 0) {
                    note(true, "a texture on TEXCOORD_1 (it is placed by TEXCOORD_0)");
                    break;
                }
            if (!undrawn.empty()) warn("not_drawn", "imported but not drawn: " + undrawn, path);
            model.materials.push_back(std::move(m));
        }
        return {};
    }

    Result<Bytes> image_bytes(std::size_t index) {
        const fg::Image& image = asset.images[index];
        const std::string path = index_path("images", index);
        if (const auto* uri = std::get_if<fg::sources::URI>(&image.data)) {
            const auto file = bundle.files.find(std::string(uri->uri->string()));
            if (file == bundle.files.end()) return bad("image file was not collected", path);
            const Bytes data = as_bytes(file->second);
            if (uri->fileByteOffset > data.size()) return bad("image offset is past the file", path);
            return data.subspan(uri->fileByteOffset);
        }
        if (const auto* view = std::get_if<fg::sources::BufferView>(&image.data)) return view_bytes(view->bufferViewIndex, path);
        if (const auto* array = std::get_if<fg::sources::Array>(&image.data)) return Bytes(array->bytes.data(), array->bytes.size());
        if (const auto* vector = std::get_if<fg::sources::Vector>(&image.data)) return Bytes(vector->bytes.data(), vector->bytes.size());
        if (const auto* custom = std::get_if<fg::sources::CustomBuffer>(&image.data)) return custom_bytes(custom->id);
        return bad("image has no data", path);
    }

    // Runs fn(i) for i in [0, count), on the job system if there is one.
    Result<void> for_each(std::size_t count, const std::function<void(std::size_t)>& fn) {
        if (!jobs) {
            for (std::size_t i = 0; i < count && carry_on(); ++i) fn(i);
        } else {
            Watch* const watch = Watched::current();
            auto ran = jobs->parallel_for(count, 1, [&](std::size_t begin, std::size_t end) {
                const Watched watched(watch);
                for (std::size_t i = begin; i < end && carry_on(); ++i) fn(i);
            });
            if (!ran) return ran;
        }
        if (!carry_on()) return fail(ErrorCode::limit_exceeded, "the import was ended");
        return {};
    }

    Result<void> textures() {
        TextureStore alone;
        TextureStore& shared = textures_elsewhere ? *textures_elsewhere : alone;
        std::map<std::size_t, std::string> digests;  // of each image's bytes
        std::set<std::string> counted;
        std::set<std::size_t> counted_images;
        std::map<std::pair<const void*, std::size_t>, std::string> hashed;  // images may share their bytes
        struct Slot {
            Bytes bytes;
            std::array<std::uint32_t, 2> size{};
            std::string key;
            Errors errors;
            bool reduced = false;
        };
        std::vector<Slot> slots(requests.size());
        std::size_t total = 0, unknown = 0;
        for (std::size_t i = 0; i < requests.size(); ++i) {
            if (!carry_on()) return fail(ErrorCode::limit_exceeded, "the import was ended");
            const TextureRequest& r = requests[i];
            Slot& s = slots[i];
            auto bytes = image_bytes(r.image);
            if (!bytes) return std::unexpected(std::move(bytes.error()));
            s.bytes = *bytes;
            const std::string_view text(reinterpret_cast<const char*>(bytes->data()), bytes->size());
            auto size = image_size(text, limits);
            if (!size) {
                size.error().front().path = index_path("images", r.image);
                return std::unexpected(std::move(size.error()));
            }
            s.size = *size;
            s.reduced = reduced_precision(text);
            if (counted_images.insert(r.image).second) note_reduced_size(model.warnings, s.size, settings.max_texture_size, index_path("images", r.image));
            const std::size_t rgba8 = std::size_t{s.size[0]} * s.size[1] * 4;
            total += rgba8;
            if (total > limits.max_texture_bytes) {
                return fail(ErrorCode::limit_exceeded, "decoded textures exceed the limit", index_path("images", r.image));
            }
            std::string& digest = digests[r.image];
            if (digest.empty()) {
                std::string& of_bytes = hashed[{text.data(), text.size()}];
                if (of_bytes.empty()) of_bytes = digest_of(text);
                digest = of_bytes;
            }
            s.key = texture_key(digest, {.usage = r.usage, .srgb = r.srgb, .wrap_u = r.wrap_u, .wrap_v = r.wrap_v,
                                         .nearest = r.nearest, .alpha_cutoff = r.cutoff}, r.weighted, settings);
            // What is there already costs nothing: only new textures are held for the encoder.
            if (counted.insert(s.key).second && !shared.known(s.key)) unknown += rgba8;
        }
        const bool preview = unknown != 0 && keep_uncompressed && settings.compression != TextureCompression::none &&
                             !keep_uncompressed(unknown + unknown / 3);
        std::vector<TextureStatistics> statistics(requests.size());
        model.textures.resize(requests.size());
        std::atomic<bool> previewed = false;
        auto built = for_each(requests.size(), [&](std::size_t i) {
            const TextureRequest& r = requests[i];
            Slot& s = slots[i];
            const auto make = [&]() -> Result<StoredTexture> {
                // The decoder's own buffers and the pixels, the float level and the mips.
                const std::size_t texels = std::size_t{s.size[0]} * s.size[1];
                const DecodeBudget::Hold hold(texels * 10 + s.bytes.size() * 2, limits.max_decoding_bytes);
                const std::string_view text(reinterpret_cast<const char*>(s.bytes.data()), s.bytes.size());
                auto mip = decode_image(text, limits);
                if (!mip) return std::unexpected(std::move(mip.error()));
                if (preview && shrink_to_preview(*mip, settings)) previewed = true;
                StoredTexture out;
                TextureData& t = out.texture;
                t.usage = r.usage;
                t.srgb = r.srgb;
                t.wrap_u = r.wrap_u;
                t.wrap_v = r.wrap_v;
                t.nearest = r.nearest;
                t.alpha_cutoff = r.cutoff;
                t.mips.push_back(std::move(*mip));
                build_mips(t, r.weighted, settings.max_texture_size);
                out.statistics = texture_statistics(t);
                return out;
            };
            // Reduced pictures are shared too, under a key of their own, so that a large load holds one of each: a copy
            // for every waiting model was most of its memory. A small image is the same either way.
            const bool reduced_here = preview && std::max(s.size[0], s.size[1]) > std::min(kPreviewTextureSize, settings.max_texture_size);
            Result<StoredTexture> texture = [&]() -> Result<StoredTexture> {
                if (!reduced_here) return shared.get(s.key, make);
                if (auto found = shared.find(s.key)) return std::move(*found);
                previewed = true;  // whoever made it: this model needs the full one
                return shared.get_reduced(s.key, make);
            }();
            if (!texture) {
                s.errors = std::move(texture.error());
                return;
            }
            const fg::Image& image = asset.images[r.image];
            texture->texture.name = image.name.empty() ? std::format("image{}", r.image) : std::string(image.name);
            model.textures[i] = std::move(texture->texture);
            statistics[i] = texture->statistics;
        });
        if (!built) return built;
        for (std::size_t i = 0; i < slots.size(); ++i) {
            const std::string path = index_path("images", requests[i].image);
            if (!slots[i].errors.empty()) {
                slots[i].errors.front().path = path;
                return fail(std::move(slots[i].errors));
            }
            if (slots[i].reduced) warn("reduced_precision", "16-bit image was reduced to 8 bits", path);
        }
        if (previewed) model.warnings.push_back(preview_warning());
        return for_each(model.materials.size(), [&](std::size_t i) {
            bake_hit_material(model.materials[i], model.textures, statistics);
        });
    }

    // --- meshes ---

    static const fg::Attribute* find(const fg::Primitive& p, std::string_view name) {
        const auto it = p.findAttribute(name);
        return it == p.attributes.end() ? nullptr : &*it;
    }

    template <std::size_t N, class T>
    Result<void> stream(const fg::Primitive& p, std::string_view name, std::initializer_list<fg::AccessorType> types,
                        std::size_t vertices, const std::string& path, LargeVector<T>& out, T fill) {
        const fg::Attribute* attribute = find(p, name);
        if (!attribute) return {};
        const std::string where = path + "." + std::string(name);
        std::size_t components = 0;
        auto values = floats(attribute->accessorIndex, types, where, &components);
        if (!values) return std::unexpected(std::move(values.error()));
        if (values->size() / components != vertices) return bad("attribute count differs from POSITION", where);
        out.assign(vertices, fill);
        static_assert(sizeof(T) == N * sizeof(float));
        for (std::size_t i = 0; i < vertices; ++i) {
            std::memcpy(&out[i], &(*values)[i * components], std::min(components, N) * sizeof(float));
        }
        return {};
    }

    Result<void> primitive(const fg::Primitive& p, const std::string& path, std::vector<PrimitiveInput>& out) {
        if (p.type != fg::PrimitiveType::Triangles && p.type != fg::PrimitiveType::TriangleStrip &&
            p.type != fg::PrimitiveType::TriangleFan) {
            warn("unsupported_primitive", "points and lines are not imported", path);
            return {};
        }
        const fg::Attribute* position = find(p, "POSITION");
        if (!position) {
            warn("unsupported_primitive", "primitive has no POSITION and was dropped", path);
            return {};
        }
        if (!p.targets.empty()) warn("unsupported_morph_targets", "morph targets are not imported", path);
        if (find(p, "TEXCOORD_2")) warn("unsupported_uv_set", "only TEXCOORD_0 and TEXCOORD_1 are imported", path);
        if (find(p, "JOINTS_1")) warn("unsupported_skin_weights", "only four joints per vertex are imported", path);
        if (find(p, "COLOR_1")) warn("unsupported_vertex_color", "only COLOR_0 is imported", path);
        if (find(p, "COLOR_0") && p.materialIndex && *p.materialIndex < asset.materials.size() && asset.materials[*p.materialIndex].unlit)
            warn("not_drawn", "imported but not drawn: COLOR_0 of an unlit material", path);

        PrimitiveInput in;
        if (p.materialIndex) {
            if (*p.materialIndex >= asset.materials.size()) return bad("material index is out of range", path);
            in.material = static_cast<std::int32_t>(*p.materialIndex);
        }
        if (limits.max_triangles != 0) {
            // An accessor without data costs a file nothing and can claim any count.
            const std::size_t at = position->accessorIndex, by = p.indicesAccessor ? *p.indicesAccessor : at;
            if (at < asset.accessors.size() && by < asset.accessors.size()) {
                const std::size_t vertices = asset.accessors[at].count, corners = asset.accessors[by].count;
                const std::size_t more = p.type == fg::PrimitiveType::Triangles ? corners / 3 : corners < 3 ? 0 : corners - 2;
                if (more > limits.max_triangles - triangle_count)
                    return fail(ErrorCode::limit_exceeded, std::format("it has more than {} triangles", limits.max_triangles), "meshes");
                // Primitives that share one list of vertices each have a copy of it.
                if (vertices > limits.max_triangles * 3 || vertices > limits.max_triangles * 16 - vertex_count)
                    return fail(ErrorCode::limit_exceeded, "it has too many vertices", "meshes");
                triangle_count += more;
                vertex_count += vertices;
            }
        }
        auto positions = floats(position->accessorIndex, {fg::AccessorType::Vec3}, path + ".POSITION");
        if (!positions) return std::unexpected(std::move(positions.error()));
        const std::size_t count = positions->size() / 3;
        in.positions.resize(count);
        for (std::size_t i = 0; i < count; ++i) {
            in.positions[i] = {(*positions)[i * 3] * settings.scale, (*positions)[i * 3 + 1] * settings.scale,
                               (*positions)[i * 3 + 2] * settings.scale};
        }
        using fg::AccessorType;
        Result<void> r = stream<3>(p, "NORMAL", {AccessorType::Vec3}, count, path, in.normals, Vec3{});
        if (r) r = stream<4>(p, "TANGENT", {AccessorType::Vec4}, count, path, in.tangents, Float4{});
        if (r) r = stream<2>(p, "TEXCOORD_0", {AccessorType::Vec2}, count, path, in.uv0, Vec2{});
        if (r) r = stream<2>(p, "TEXCOORD_1", {AccessorType::Vec2}, count, path, in.uv1, Vec2{});
        if (r) r = stream<4>(p, "COLOR_0", {AccessorType::Vec3, AccessorType::Vec4}, count, path, in.colors, Float4{1, 1, 1, 1});
        if (r) r = stream<4>(p, "WEIGHTS_0", {AccessorType::Vec4}, count, path, in.weights, Float4{});
        if (!r) return r;
        if (const fg::Attribute* joints = find(p, "JOINTS_0")) {
            auto values = uints(joints->accessorIndex, {AccessorType::Vec4}, path + ".JOINTS_0");
            if (!values) return std::unexpected(std::move(values.error()));
            if (values->size() != count * 4) return bad("attribute count differs from POSITION", path + ".JOINTS_0");
            in.joints.resize(count);
            for (std::size_t i = 0; i < count * 4; ++i) {
                in.joints[i / 4][i % 4] = static_cast<std::uint16_t>(std::min(65535u, (*values)[i]));
            }
        }

        LargeVector<std::uint32_t> indices;
        if (p.indicesAccessor) {
            auto values = uints(*p.indicesAccessor, {AccessorType::Scalar}, path + ".indices");
            if (!values) return std::unexpected(std::move(values.error()));
            indices = std::move(*values);
            if (std::ranges::any_of(indices, [&](std::uint32_t i) { return i >= count; })) {
                return bad("a vertex index is out of range", path + ".indices");
            }
        } else {
            indices.resize(count);
            for (std::size_t i = 0; i < count; ++i) indices[i] = static_cast<std::uint32_t>(i);
        }
        if (p.type == fg::PrimitiveType::Triangles) {
            if (indices.size() % 3 != 0) return bad("index count is not a multiple of 3", path + ".indices");
            in.indices = std::move(indices);
        } else {
            for (std::size_t i = 0; i + 2 < indices.size(); ++i) {
                if (p.type == fg::PrimitiveType::TriangleFan) {
                    in.indices.insert(in.indices.end(), {indices[i + 1], indices[i + 2], indices[0]});
                } else {
                    in.indices.insert(in.indices.end(), {indices[i], indices[i + 1 + i % 2], indices[i + 2 - i % 2]});
                }
            }
        }
        out.push_back(std::move(in));
        return {};
    }

    Result<void> meshes() {
        struct Work {
            std::string name;
            std::vector<PrimitiveInput> primitives;
            std::vector<Warning> warnings;
            Errors errors;
        };
        std::vector<Work> work(asset.meshes.size());
        std::size_t primitives = 0;
        for (std::size_t i = 0; i < asset.meshes.size(); ++i) {
            const fg::Mesh& mesh = asset.meshes[i];
            work[i].name = mesh.name.empty() ? std::format("mesh{}", i) : std::string(mesh.name);
            primitives += mesh.primitives.size();
            if (primitives > limits.max_items) return fail(ErrorCode::limit_exceeded, "too many primitives", "meshes");
            std::size_t n = 0;
            for (const fg::Primitive& p : mesh.primitives) {
                if (!carry_on()) return fail(ErrorCode::limit_exceeded, "the import was ended");
                auto r = primitive(p, index_path("meshes", i) + "." + index_path("primitives", n++), work[i].primitives);
                if (!r) return r;
            }
        }
        model.meshes.resize(work.size());
        auto built = for_each(work.size(), [&](std::size_t i) {
            auto mesh = build_mesh(work[i].name, work[i].primitives, settings, work[i].warnings, jobs);
            if (mesh) model.meshes[i] = std::move(*mesh);
            else work[i].errors = std::move(mesh.error());
        });
        if (!built) return built;
        for (std::size_t i = 0; i < work.size(); ++i) {
            if (!work[i].errors.empty()) {
                Error& error = work[i].errors.front();
                error.path = join_path(index_path("meshes", i), error.path);
                return fail(std::move(work[i].errors));
            }
            for (Warning& w : work[i].warnings) warn(w.code, w.message, join_path(index_path("meshes", i), w.path));
        }
        return {};
    }

    // --- nodes, lights, cameras ---

    Result<scene::Transform> transform(const fg::Node& node, const std::string& path) {
        scene::Transform t;
        Quat q{};
        if (const auto* trs = std::get_if<fg::TRS>(&node.transform)) {
            t.position = {trs->translation.x(), trs->translation.y(), trs->translation.z()};
            q = {trs->rotation.x(), trs->rotation.y(), trs->rotation.z(), trs->rotation.w()};
            t.scale = {trs->scale.x(), trs->scale.y(), trs->scale.z()};
        } else {
            const auto& matrix = std::get<fg::math::nmat4x4>(node.transform);
            float c[3][3];
            for (std::size_t col = 0; col < 3; ++col) {
                for (std::size_t row = 0; row < 3; ++row) c[col][row] = matrix[col][row];
            }
            t.position = {matrix[3][0], matrix[3][1], matrix[3][2]};
            float s[3];
            for (std::size_t col = 0; col < 3; ++col) {
                s[col] = std::sqrt(c[col][0] * c[col][0] + c[col][1] * c[col][1] + c[col][2] * c[col][2]);
            }
            const float det = c[0][0] * (c[1][1] * c[2][2] - c[1][2] * c[2][1]) -
                              c[1][0] * (c[0][1] * c[2][2] - c[0][2] * c[2][1]) +
                              c[2][0] * (c[0][1] * c[1][2] - c[0][2] * c[1][1]);
            if (det < 0) s[0] = -s[0];
            if (!(std::abs(s[0]) > 1e-12f && s[1] > 1e-12f && s[2] > 1e-12f) || !std::isfinite(det)) {
                warn("degenerate_transform", "node matrix cannot be decomposed; rotation and scale were reset", path);
                s[0] = s[1] = s[2] = 1;
                for (int col = 0; col < 3; ++col) {
                    for (int row = 0; row < 3; ++row) c[col][row] = col == row ? 1.0f : 0.0f;
                }
            }
            for (int col = 0; col < 3; ++col) {
                for (int row = 0; row < 3; ++row) c[col][row] /= s[col];
            }
            const auto dot = [&](int a, int b) { return c[a][0] * c[b][0] + c[a][1] * c[b][1] + c[a][2] * c[b][2]; };
            if (std::abs(dot(0, 1)) + std::abs(dot(0, 2)) + std::abs(dot(1, 2)) > 1e-3f ||
                std::abs(matrix[0][3]) + std::abs(matrix[1][3]) + std::abs(matrix[2][3]) + std::abs(matrix[3][3] - 1) > 1e-4f) {
                warn("unsupported_transform", "node matrix has shear or projection, which is dropped", path);
            }
            t.scale = {s[0], s[1], s[2]};
            // c[column][row], so m[r][c] is c[c][r].
            const float trace = c[0][0] + c[1][1] + c[2][2];
            if (trace > 0) {
                const float w = std::sqrt(trace + 1) / 2;
                q = {(c[1][2] - c[2][1]) / (4 * w), (c[2][0] - c[0][2]) / (4 * w), (c[0][1] - c[1][0]) / (4 * w), w};
            } else if (c[0][0] > c[1][1] && c[0][0] > c[2][2]) {
                const float x = std::sqrt(std::max(0.0f, 1 + c[0][0] - c[1][1] - c[2][2])) / 2;
                q = {x, (c[1][0] + c[0][1]) / (4 * x), (c[2][0] + c[0][2]) / (4 * x), (c[1][2] - c[2][1]) / (4 * x)};
            } else if (c[1][1] > c[2][2]) {
                const float y = std::sqrt(std::max(0.0f, 1 + c[1][1] - c[0][0] - c[2][2])) / 2;
                q = {(c[1][0] + c[0][1]) / (4 * y), y, (c[2][1] + c[1][2]) / (4 * y), (c[2][0] - c[0][2]) / (4 * y)};
            } else {
                const float z = std::sqrt(std::max(0.0f, 1 + c[2][2] - c[0][0] - c[1][1])) / 2;
                q = {(c[2][0] + c[0][2]) / (4 * z), (c[2][1] + c[1][2]) / (4 * z), z, (c[0][1] - c[1][0]) / (4 * z)};
            }
        }
        const float length = std::sqrt(q.x * q.x + q.y * q.y + q.z * q.z + q.w * q.w);
        t.rotation = length > 1e-6f && std::isfinite(length) ? Quat{q.x / length, q.y / length, q.z / length, q.w / length} : Quat{};
        t.position = {t.position.x * settings.scale, t.position.y * settings.scale, t.position.z * settings.scale};
        Errors errors;
        scene::validate_component(t, path, errors);
        if (!errors.empty()) return fail(std::move(errors));
        return t;
    }

    Result<void> nodes() {
        const std::size_t count = asset.nodes.size();
        std::vector<std::int64_t> parent(count, -1);
        for (std::size_t i = 0; i < count; ++i) {
            for (const std::size_t child : asset.nodes[i].children) {
                const std::string path = index_path("nodes", i) + ".children";
                if (child >= count) return bad("child index is out of range", path);
                if (child == i || parent[child] != -1) return bad("node hierarchy is not a tree", path);
                parent[child] = static_cast<std::int64_t>(i);
            }
        }
        // Breadth first from the roots puts parents before children; what is left over is in a cycle.
        std::vector<std::size_t> order, depth(count, 1);
        order.reserve(count);
        for (std::size_t i = 0; i < count; ++i) {
            if (parent[i] < 0) order.push_back(i);
        }
        for (std::size_t n = 0; n < order.size(); ++n) {
            for (const std::size_t child : asset.nodes[order[n]].children) {
                depth[child] = depth[order[n]] + 1;
                // One level is kept for the root that instantiate() adds.
                if (depth[child] >= scene::kMaxHierarchyDepth) {
                    return fail(ErrorCode::limit_exceeded, "node hierarchy is too deep", index_path("nodes", child));
                }
                order.push_back(child);
            }
        }
        if (order.size() != count) return bad("node hierarchy has a cycle", "nodes");
        node_remap.assign(count, -1);
        for (std::size_t n = 0; n < count; ++n) node_remap[order[n]] = static_cast<std::int32_t>(n);
        if (asset.scenes.size() > 1) warn("multiple_scenes", "nodes of all scenes were imported", "scenes");

        const auto index = [&](const auto& optional, std::size_t size, const std::string& path, std::int32_t& out) -> Result<void> {
            if (!optional) return {};
            if (*optional >= size) return bad("index is out of range", path);
            out = static_cast<std::int32_t>(*optional);
            return {};
        };
        for (std::size_t n = 0; n < count; ++n) {
            const std::size_t i = order[n];
            const fg::Node& in = asset.nodes[i];
            const std::string path = index_path("nodes", i);
            Node node;
            node.name = std::string(in.name);
            node.parent = parent[i] < 0 ? -1 : node_remap[static_cast<std::size_t>(parent[i])];
            auto local = transform(in, path);
            if (!local) return std::unexpected(std::move(local.error()));
            node.local = *local;
            Result<void> r = index(in.meshIndex, model.meshes.size(), path + ".mesh", node.mesh);
            if (r) r = index(in.cameraIndex, model.cameras.size(), path + ".camera", node.camera);
            if (r) r = index(in.lightIndex, model.lights.size(), path + ".light", node.light);
            if (r) r = index(in.skinIndex, asset.skins.size(), path + ".skin", node.skin);
            if (!r) return r;
            if (!in.instancingAttributes.empty()) warn("unsupported_extension", "GPU instancing is not imported", path);
            model.nodes.push_back(std::move(node));
        }
        return {};
    }

    static Vec3 colour(const fg::math::nvec3& c) { return {unit(c.x(), 1), unit(c.y(), 1), unit(c.z(), 1)}; }

    void lights_and_cameras() {
        for (const fg::Light& in : asset.lights) {
            const float intensity = clamped(in.intensity, 0, 1e9f, 0);
            // Without a range the light reaches until it falls below 0.01 lux.
            const float range = in.range ? clamped(*in.range * settings.scale, 0.01f, 1e6f, 20)
                                         : std::clamp(std::sqrt(intensity / 0.01f), 0.01f, 1e4f);
            LightData light{std::string(in.name), {}};
            if (in.type == fg::LightType::Directional) {
                light.light = scene::DirectionalLight{.color = colour(in.color), .lux = std::min(intensity, 1e7f)};
            } else if (in.type == fg::LightType::Point) {
                light.light = scene::PointLight{.color = colour(in.color), .lumens = std::min(1e9f, 4 * kPi * intensity), .range = range};
            } else {
                float outer = clamped(in.outerConeAngle ? *in.outerConeAngle : kPi / 4, 0, 1.55f, kPi / 4);
                if (outer < kNarrowestCone) {
                    warn("narrow_spot", "spot cone was widened to the narrowest the renderer can express", "lights");
                    outer = kNarrowestCone;
                }
                const float inner = clamped(in.innerConeAngle ? *in.innerConeAngle : 0.0f, 0, outer, 0);
                light.light = scene::SpotLight{.color = colour(in.color), .lumens = spot_lumens(intensity, inner, outer),
                                               .range = range, .inner_angle = inner, .outer_angle = outer};
            }
            model.lights.push_back(std::move(light));
        }
        for (const fg::Camera& in : asset.cameras) {
            CameraData camera{std::string(in.name), {}};
            scene::Camera& c = camera.camera;
            float znear = 0.1f, zfar = 10000;
            if (const auto* p = std::get_if<fg::Camera::Perspective>(&in.camera)) {
                c.fov_y = clamped(p->yfov, 0.01f, 3.1f, c.fov_y);
                znear = p->znear;
                if (p->zfar) zfar = *p->zfar;
            } else {
                const auto& o = std::get<fg::Camera::Orthographic>(in.camera);
                c.projection = scene::Projection::orthographic;
                c.ortho_height = clamped(2 * o.ymag * settings.scale, 0.001f, 1e6f, 10);
                znear = o.znear;
                zfar = o.zfar;
            }
            c.near_plane = clamped(znear * settings.scale, 0.0001f, 1e6f, 0.1f);
            c.far_plane = clamped(zfar * settings.scale, 0.001f, 1e9f, 10000);
            if (c.far_plane <= c.near_plane) c.far_plane = c.near_plane * 1000;
            model.cameras.push_back(std::move(camera));
        }
    }

    // --- skins and animations: read, not evaluated ---

    Result<void> skins() {
        for (std::size_t i = 0; i < asset.skins.size(); ++i) {
            const fg::Skin& in = asset.skins[i];
            const std::string path = index_path("skins", i);
            SkinData skin{.name = std::string(in.name)};
            if (in.joints.size() > limits.max_items) return fail(ErrorCode::limit_exceeded, "too many joints", path);
            for (const std::size_t joint : in.joints) {
                if (joint >= node_remap.size()) return bad("joint index is out of range", path);
                skin.joints.push_back(static_cast<std::uint32_t>(node_remap[joint]));
            }
            if (in.skeleton) {
                if (*in.skeleton >= node_remap.size()) return bad("skeleton index is out of range", path);
                skin.skeleton = node_remap[*in.skeleton];
            }
            skin.inverse_bind.resize(skin.joints.size());
            if (in.inverseBindMatrices) {
                auto values = floats(*in.inverseBindMatrices, {fg::AccessorType::Mat4}, path);
                if (!values) return std::unexpected(std::move(values.error()));
                if (asset.accessors[*in.inverseBindMatrices].componentType != fg::ComponentType::Float ||
                    values->size() < skin.joints.size() * 16) {
                    return bad("inverse bind matrices are too few or not floats", path);
                }
                for (std::size_t j = 0; j < skin.joints.size(); ++j) {
                    std::copy_n(values->begin() + static_cast<std::ptrdiff_t>(j * 16), 16, skin.inverse_bind[j].m.begin());
                    for (std::size_t k = 12; k < 15; ++k) skin.inverse_bind[j].m[k] *= settings.scale;
                }
            }
            model.skins.push_back(std::move(skin));
        }
        return {};
    }

    Result<void> animations() {
        std::size_t channels = 0;
        for (std::size_t i = 0; i < asset.animations.size(); ++i) {
            const fg::Animation& in = asset.animations[i];
            const std::string path = index_path("animations", i);
            AnimationData animation{.name = std::string(in.name)};
            channels += in.channels.size();
            if (channels > limits.max_items) return fail(ErrorCode::limit_exceeded, "too many animation channels", path);
            for (const fg::AnimationChannel& channel : in.channels) {
                if (!channel.nodeIndex) continue;
                if (*channel.nodeIndex >= node_remap.size() || channel.samplerIndex >= in.samplers.size()) {
                    return bad("channel refers to a missing node or sampler", path);
                }
                const fg::AnimationSampler& sampler = in.samplers[channel.samplerIndex];
                AnimationChannel out;
                out.node = static_cast<std::uint32_t>(node_remap[*channel.nodeIndex]);
                out.path = channel.path == fg::AnimationPath::Translation ? ChannelPath::translation
                           : channel.path == fg::AnimationPath::Rotation  ? ChannelPath::rotation
                           : channel.path == fg::AnimationPath::Scale     ? ChannelPath::scale
                                                                          : ChannelPath::weights;
                out.interpolation = sampler.interpolation == fg::AnimationInterpolation::Step ? Interpolation::step
                                    : sampler.interpolation == fg::AnimationInterpolation::CubicSpline ? Interpolation::cubic
                                                                                                       : Interpolation::linear;
                auto times = floats(sampler.inputAccessor, {fg::AccessorType::Scalar}, path + ".input");
                if (!times) return std::unexpected(std::move(times.error()));
                auto values = floats(sampler.outputAccessor,
                                     {fg::AccessorType::Scalar, fg::AccessorType::Vec3, fg::AccessorType::Vec4}, path + ".output");
                if (!values) return std::unexpected(std::move(values.error()));
                out.times = std::move(*times);
                out.values = std::move(*values);
                const std::size_t per_key = (out.path == ChannelPath::rotation ? 4u : out.path == ChannelPath::weights ? 1u : 3u) *
                                            (out.interpolation == Interpolation::cubic ? 3u : 1u);
                const std::size_t expected = out.times.size() * per_key;
                if (out.path == ChannelPath::weights ? out.values.size() % expected != 0 : out.values.size() != expected) {
                    return bad("animation output count does not match its input", path);
                }
                if (out.path == ChannelPath::translation) {
                    for (float& v : out.values) v *= settings.scale;
                }
                animation.channels.push_back(std::move(out));
            }
            model.animations.push_back(std::move(animation));
        }
        return {};
    }

    Result<void> run(const Json& document) {
        // Refuse oversized documents before fastgltf allocates for them.
        for (const auto& [key, value] : *document.as_object()) {
            if (value.as_array() && value.as_array()->size() > limits.max_items) {
                return fail(ErrorCode::limit_exceeded, "too many items", key);
            }
        }
        const auto strings = [&](std::string_view key) {
            std::vector<std::string> out;
            if (const Json* list = document.find(key); list && list->as_array()) {
                for (const Json& item : *list->as_array()) {
                    if (item.as_string()) out.push_back(*item.as_string());
                }
            }
            return out;
        };
        const auto supported = [](std::string_view name) { return std::ranges::find(kSupported, name) != std::end(kSupported); };
        Errors missing;
        const std::vector<std::string> required = strings("extensionsRequired");
        for (const std::string& name : required) {
            if (!supported(name)) {
                add_error(missing, {.code = ErrorCode::capability_missing,
                                    .message = "required glTF extension is not supported",
                                    .path = "extensionsRequired", .got = summarize(Json(name))});
            }
        }
        if (!missing.empty()) return fail(std::move(missing));
        for (const std::string& name : strings("extensionsUsed")) {
            if (!supported(name)) {
                std::size_t cut = std::min<std::size_t>(name.size(), 100);
                while (cut > 0 && cut < name.size() && (static_cast<unsigned char>(name[cut]) & 0xC0) == 0x80) --cut;
                warn("unsupported_extension", std::format("{} is ignored", name.substr(0, cut)), "extensionsUsed");
            }
        }

        SourceData data(as_bytes(bundle.bytes));
        fg::Parser parser(kParserExtensions);
        parser.setUserPointer(&owned);
        parser.setBufferAllocationCallback(decoded_buffer);
        auto parsed = parser.loadGltf(data, std::filesystem::path{}, fg::Options::None);
        if (parsed.error() != fg::Error::None) {
            return fail(ErrorCode::invalid_value, std::format("invalid glTF: {}", fg::getErrorMessage(parsed.error())));
        }
        asset = std::move(parsed.get());

        Result<void> r = load_buffers();
        if (r) r = materials();
        if (r) r = textures();
        if (r) r = meshes();
        if (r) lights_and_cameras();
        if (r) r = nodes();
        if (r) r = skins();
        if (r) r = animations();
        return r;
    }
};

Result<Model> import_image(const SourceBundle& bundle, const ImportSettings& settings, const ImportLimits& limits,
                           const KeepUncompressed& keep_uncompressed, TextureStore* store) {
    TextureStore alone;
    TextureStore& shared = store ? *store : alone;
    const std::string_view text(bundle.bytes.data(), bundle.bytes.size());
    auto size = image_size(text, limits);
    if (!size) return std::unexpected(std::move(size.error()));
    // A lone image has no material to say how it is used: colour unless its name says otherwise.
    const std::string stem = std::filesystem::path(bundle.path).stem().string();
    TextureData how;
    if (stem.ends_with("_normal") || stem.ends_with("_n")) how.usage = TextureUsage::normal;
    else if (stem.ends_with("_data") || stem.ends_with("_orm")) how.usage = TextureUsage::data;
    how.srgb = how.usage == TextureUsage::color;
    const std::string key = texture_key(digest_of(text), how, false, settings);
    const std::size_t full = std::size_t{(*size)[0]} * (*size)[1] * 4;
    const bool preview = !shared.known(key) && keep_uncompressed && settings.compression != TextureCompression::none &&
                         !keep_uncompressed(full + full / 3);
    bool previewed = false;
    const auto make = [&]() -> Result<StoredTexture> {
        const DecodeBudget::Hold hold(full / 4 * 10 + text.size() * 2, limits.max_decoding_bytes);
        auto mip = decode_image(text, limits);
        if (!mip) return std::unexpected(std::move(mip.error()));
        previewed = preview && shrink_to_preview(*mip, settings);
        StoredTexture out;
        out.texture = how;
        out.texture.mips.push_back(std::move(*mip));
        build_mips(out.texture, false, settings.max_texture_size);
        out.statistics = texture_statistics(out.texture);
        return out;
    };
    const bool reduced_here = preview && std::max((*size)[0], (*size)[1]) > std::min(kPreviewTextureSize, settings.max_texture_size);
    Result<StoredTexture> texture = [&]() -> Result<StoredTexture> {
        if (!reduced_here) return shared.get(key, make);
        if (auto found = shared.find(key)) return std::move(*found);
        previewed = true;  // whoever made it
        return shared.get_reduced(key, make);
    }();
    if (!texture) return std::unexpected(std::move(texture.error()));
    texture->texture.name = stem;
    Model model;
    model.textures.push_back(std::move(texture->texture));
    if (previewed) model.warnings.push_back(preview_warning());
    note_reduced_size(model.warnings, *size, settings.max_texture_size, "");
    if (reduced_precision(text)) model.warnings.push_back({"reduced_precision", "16-bit image was reduced to 8 bits", ""});
    return model;
}

Result<Model> import_watched(const SourceBundle& bundle, const ImportSettings& settings, const ImportLimits& limits,
                            JobSystem* jobs, const KeepUncompressed& keep_uncompressed, TextureStore* store) {
    static const bool meshopt_allocator = [] {
        meshopt_setAllocator(platform::aether_large_malloc, platform::aether_large_free);
        return true;
    }();
    (void)meshopt_allocator;
    if (auto valid = validate(settings); !valid) return std::unexpected(std::move(valid.error()));
    try {
        if (bundle.kind == SourceKind::image) return import_image(bundle, settings, limits, keep_uncompressed, store);
        SourceBundle converted;  // an STL file as the glTF it goes in as
        if (bundle.kind == SourceKind::stl) {
            auto glb = stl_to_glb({bundle.bytes.data(), bundle.bytes.size()}, limits.max_triangles);
            if (!glb) return std::unexpected(std::move(glb.error()));
            converted.path = bundle.path;
            converted.bytes = std::move(*glb);
        }
        const SourceBundle& source = bundle.kind == SourceKind::stl ? converted : bundle;
        auto document = gltf_document(source.bytes, limits);
        if (!document) return std::unexpected(std::move(document.error()));
        Importer importer{source, settings, limits, jobs, keep_uncompressed, store};
        if (auto r = importer.run(*document); !r) return std::unexpected(std::move(r.error()));
        return std::move(importer.model);
    } catch (const std::exception& e) {
        return fail(ErrorCode::internal, std::format("import failed: {}", e.what()));
    }
}

}  // namespace

Result<Model> import_source(const SourceBundle& bundle, const ImportSettings& settings, const ImportLimits& limits,
                            JobSystem* jobs, const KeepUncompressed& keep_uncompressed, TextureStore* store) {
    Watch watch(limits);
    const Watched watched(&watch);
    auto model = import_watched(bundle, settings, limits, jobs, keep_uncompressed, store);
    // What a step made of being ended matters less than why it was.
    carry_on();
    if (watch.cancelled()) return fail(ErrorCode::conflict, "the import was cancelled", bundle.path);
    if (watch.late())
        return fail(ErrorCode::limit_exceeded, std::format("it took more than {} s of processor time to read", limits.max_processor_seconds), bundle.path);
    if (watch.over())
        return fail(ErrorCode::limit_exceeded, std::format("its pictures unpack to more than {} MiB", limits.max_unpacked_bytes >> 20), bundle.path);
    return model;
}

}  // namespace aether::assets
