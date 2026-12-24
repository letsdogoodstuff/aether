#pragma once

// The CPU form of imported content. Everything here is plain data in engine conventions: right-handed,
// Y up, -Z forward, metres, radians, linear colour, column-major matrices, UV origin at the top left,
// counter-clockwise front faces. A Model is immutable once published and safe to share between threads.

#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <variant>
#include <vector>

#include "aether/core/json_value.h"
#include "aether/core/math.h"
#include "aether/platform/pages.h"
#include "aether/scene/components.h"

namespace aether::assets {

// Pixels and geometry: large blocks go back to the system when freed.
using platform::LargeVector;

struct Warning {
    std::string code;     // stable, e.g. "unsupported_extension"
    std::string message;
    std::string path{};   // e.g. "materials[2]"; empty if not applicable
    friend bool operator==(const Warning&, const Warning&) = default;
};
Json to_json(const Warning& warning);

struct Vec2 {
    float x = 0, y = 0;
    friend bool operator==(const Vec2&, const Vec2&) = default;
};
using Float4 = std::array<float, 4>;

struct Bounds {
    Vec3 min{}, max{};
    friend bool operator==(const Bounds&, const Bounds&) = default;
};

// A range of MeshData::indices (triangle list) with the error against the full-detail surface.
struct Lod {
    std::uint32_t index_offset = 0;
    std::uint32_t index_count = 0;
    std::uint32_t meshlet_offset = 0;
    std::uint32_t meshlet_count = 0;
    float error = 0;  // metres, mesh space; 0 for the source surface
    friend bool operator==(const Lod&, const Lod&) = default;
};

struct Meshlet {
    std::uint32_t vertex_offset = 0;    // into meshlet_vertices
    std::uint32_t triangle_offset = 0;  // into meshlet_triangles, three bytes per triangle
    std::uint32_t vertex_count = 0;
    std::uint32_t triangle_count = 0;
    Vec3 center{};
    float radius = 0;
    Vec3 cone_axis{};
    float cone_cutoff = 1;  // meshoptimizer's normal cone test
    friend bool operator==(const Meshlet&, const Meshlet&) = default;
};

struct Submesh {
    std::int32_t material = -1;  // Model::materials; -1 is the default material
    Bounds bounds{};
    std::vector<Lod> lods;       // never empty; lods[0] is full detail
    Lod ray_proxy{};             // no meshlets; indexes the same vertices
    friend bool operator==(const Submesh&, const Submesh&) = default;
};

// Vertex streams are parallel. Optional streams are empty or as long as `positions`.
struct MeshData {
    std::string name;
    LargeVector<Vec3> positions, normals;
    LargeVector<Float4> tangents;  // w is the bitangent sign: B = w * cross(N, T)
    LargeVector<Vec2> uv0, uv1;
    LargeVector<Float4> colors;    // linear RGBA
    LargeVector<std::array<std::uint16_t, 4>> joints;
    LargeVector<Float4> weights;
    LargeVector<std::uint32_t> indices;  // every LOD and proxy of every submesh
    LargeVector<Meshlet> meshlets;
    LargeVector<std::uint32_t> meshlet_vertices;
    LargeVector<std::uint8_t> meshlet_triangles;
    std::vector<Submesh> submeshes;
    Bounds bounds{};
    friend bool operator==(const MeshData&, const MeshData&) = default;

    std::size_t triangles() const;      // full detail
    std::size_t ray_triangles() const;  // ray proxies
    std::size_t byte_size() const;
};

enum class TextureUsage : std::uint8_t { color, normal, data };
enum class Wrap : std::uint8_t { repeat, clamp, mirror };

// rgba8 is what import produces. The cook step turns colour and data into bc7 and normals into bc5
// (RG; Z is rebuilt from them). A texture whose top size is not a multiple of 4 stays rgba8.
enum class TextureFormat : std::uint8_t { rgba8, bc7, bc5 };

// Bytes of one level: 4 per texel, or 16 per started 4x4 block.
inline std::size_t mip_byte_size(TextureFormat format, std::uint32_t width, std::uint32_t height) {
    if (format == TextureFormat::rgba8) return std::size_t{width} * height * 4;
    return (std::size_t{width} + 3) / 4 * ((std::size_t{height} + 3) / 4) * 16;
}

struct Mip {
    std::uint32_t width = 0, height = 0;
    LargeVector<std::uint8_t> bytes;  // texels or blocks, rows top to bottom
    friend bool operator==(const Mip&, const Mip&) = default;
};

// The levels of a texture, largest first. Copies share the storage, which is how models that use the same image hold its
// bytes once; a write through a copy that is not alone first makes its own. Reading through a const reference never copies.
class MipChain {
public:
    using Levels = std::vector<Mip>;
    MipChain() = default;
    MipChain(Levels levels) : data_(std::make_shared<Levels>(std::move(levels))) {}
    MipChain(std::initializer_list<Mip> levels) : MipChain(Levels(levels)) {}

    std::size_t size() const { return data_ ? data_->size() : 0; }
    bool empty() const { return size() == 0; }
    const Mip& operator[](std::size_t i) const { return (*data_)[i]; }
    const Mip& front() const { return data_->front(); }
    const Mip& back() const { return data_->back(); }
    Levels::const_iterator begin() const { return levels().begin(); }
    Levels::const_iterator end() const { return levels().end(); }

    Mip& operator[](std::size_t i) { return own()[i]; }
    Mip& front() { return own().front(); }
    Mip& back() { return own().back(); }
    Levels::iterator begin() { return own().begin(); }
    Levels::iterator end() { return own().end(); }
    void push_back(Mip mip) { own().push_back(std::move(mip)); }
    void resize(std::size_t n) { own().resize(n); }
    void reserve(std::size_t n) { own().reserve(n); }
    void clear() { data_.reset(); }
    void erase(Levels::iterator first, Levels::iterator last) { own().erase(first, last); }

    // The storage itself, for whoever wants to find the same bytes again (null if empty), and the way back.
    std::shared_ptr<const Levels> share() const { return data_; }
    static MipChain of(std::shared_ptr<const Levels> levels) {
        MipChain out;
        out.data_ = std::const_pointer_cast<Levels>(std::move(levels));
        return out;
    }

    friend bool operator==(const MipChain& a, const MipChain& b) { return a.data_ == b.data_ || a.levels() == b.levels(); }

private:
    const Levels& levels() const {
        static const Levels none;
        return data_ ? *data_ : none;
    }
    Levels& own() {
        if (!data_) data_ = std::make_shared<Levels>();
        else if (data_.use_count() > 1) data_ = std::make_shared<Levels>(*data_);
        return *data_;
    }
    std::shared_ptr<Levels> data_;
};

struct TextureData {
    std::string name;
    TextureUsage usage = TextureUsage::color;
    TextureFormat format = TextureFormat::rgba8;
    bool srgb = false;  // RGB is sRGB encoded; alpha is always linear
    Wrap wrap_u = Wrap::repeat, wrap_v = Wrap::repeat;
    bool nearest = false;
    float alpha_cutoff = -1;  // >= 0: mips preserve alpha-test coverage at this cutoff
    MipChain mips;             // mips[0] is the largest
    std::string content_hash;  // of the rgba8 mip chain and how it is sampled; compression keeps it
    // What it was made from: the image's bytes and how they were processed. Equal keys are the same texture, whichever
    // file it came from, and are decoded, encoded and cached once. Empty for a texture that was not imported.
    std::string key{};
    friend bool operator==(const TextureData&, const TextureData&) = default;

    std::size_t byte_size() const;
};

struct TextureRef {
    std::int32_t texture = -1;  // Model::textures
    std::uint8_t uv_set = 0;
    // KHR_texture_transform: uv' = offset + rotate(rotation) * (uv * scale)
    Vec2 offset{}, scale{1, 1};
    float rotation = 0;
    friend bool operator==(const TextureRef&, const TextureRef&) = default;
};

using scene::AlphaMode;

// The constants a ray hit may use instead of textures (radiance.md, hit-material rule), with the
// root-mean-square error of each against the textured material over its textures' texels.
struct HitMaterial {
    Vec3 base_color{};
    Vec3 emissive_nits{};  // RGB luminance
    float roughness = 1;
    float metallic = 0;
    float opacity = 1;
    float base_color_error = 0;
    float emissive_error_nits = 0;
    float roughness_error = 0;
    float metallic_error = 0;
    float opacity_error = 0;
    friend bool operator==(const HitMaterial&, const HitMaterial&) = default;
};

// glTF metallic-roughness. Each value is the factor times its texture (and the vertex colour).
struct MaterialData {
    std::string name;
    Vec3 base_color{1, 1, 1};
    float opacity = 1;
    float metallic = 1;
    float roughness = 1;
    Vec3 emissive_color{};     // 0..1
    float emissive_nits = 0;   // scales emissive_color
    TextureRef base_color_texture;          // RGB albedo, A opacity
    TextureRef metallic_roughness_texture;  // G roughness, B metallic
    TextureRef normal_texture;
    TextureRef emissive_texture;
    TextureRef occlusion_texture;           // R
    float normal_scale = 1;
    float occlusion_strength = 1;

    // KHR_materials_ior, _specular, _clearcoat, _transmission and _volume, with the extensions' defaults.
    // Imported and kept; not drawn yet (docs/architecture/assets.md).
    float ior = 1.5f;
    float specular = 1;
    Vec3 specular_color{1, 1, 1};  // may exceed 1
    TextureRef specular_texture;        // A: scales specular
    TextureRef specular_color_texture;  // RGB, sRGB: scales specular_color
    float clearcoat = 0;
    float clearcoat_roughness = 0;
    TextureRef clearcoat_texture;            // R
    TextureRef clearcoat_roughness_texture;  // G
    TextureRef clearcoat_normal_texture;
    float clearcoat_normal_scale = 1;
    float transmission = 0;
    TextureRef transmission_texture;  // R
    float thickness = 0;              // of the volume, in the mesh's units; 0 is a thin surface
    TextureRef thickness_texture;     // G
    float attenuation_distance = 0;   // metres; 0 is no attenuation (glTF's infinity)
    Vec3 attenuation_color{1, 1, 1};

    AlphaMode alpha_mode = AlphaMode::opaque;
    float alpha_cutoff = 0.5f;
    bool double_sided = false;
    bool unlit = false;
    HitMaterial hit{};
    friend bool operator==(const MaterialData&, const MaterialData&) = default;
};

// Every texture reference of a material, for code that must not miss one.
template <class Material>
auto texture_refs(Material& m) {
    return std::array{&m.base_color_texture,     &m.metallic_roughness_texture,  &m.normal_texture,
                      &m.emissive_texture,       &m.occlusion_texture,           &m.specular_texture,
                      &m.specular_color_texture, &m.clearcoat_texture,           &m.clearcoat_roughness_texture,
                      &m.clearcoat_normal_texture, &m.transmission_texture,      &m.thickness_texture};
}

struct Node {
    std::string name;
    std::int32_t parent = -1;  // always lower than this node's index
    scene::Transform local{};
    std::int32_t mesh = -1, skin = -1, camera = -1, light = -1;
    friend bool operator==(const Node&, const Node&) = default;
};

struct LightData {
    std::string name;
    std::variant<scene::DirectionalLight, scene::PointLight, scene::SpotLight> light;
    friend bool operator==(const LightData&, const LightData&) = default;
};

struct CameraData {
    std::string name;
    scene::Camera camera;
    friend bool operator==(const CameraData&, const CameraData&) = default;
};

struct SkinData {
    std::string name;
    std::vector<std::uint32_t> joints;  // node indices
    std::vector<Mat4> inverse_bind;     // one per joint
    std::int32_t skeleton = -1;
    friend bool operator==(const SkinData&, const SkinData&) = default;
};

enum class ChannelPath : std::uint8_t { translation, rotation, scale, weights };
enum class Interpolation : std::uint8_t { linear, step, cubic };

struct AnimationChannel {
    std::uint32_t node = 0;
    ChannelPath path = ChannelPath::translation;
    Interpolation interpolation = Interpolation::linear;
    LargeVector<float> times;
    LargeVector<float> values;  // flat, as in glTF (cubic has in-tangent, value, out-tangent)
    friend bool operator==(const AnimationChannel&, const AnimationChannel&) = default;
};

struct AnimationData {
    std::string name;
    std::vector<AnimationChannel> channels;
    friend bool operator==(const AnimationData&, const AnimationData&) = default;
};

class Pixels;

// Everything that one source file produced.
struct Model {
    std::vector<MeshData> meshes;
    std::vector<MaterialData> materials;
    std::vector<TextureData> textures;
    std::vector<Node> nodes;  // parents before children
    std::vector<LightData> lights;
    std::vector<CameraData> cameras;
    std::vector<SkinData> skins;
    std::vector<AnimationData> animations;
    std::vector<Warning> warnings;
    // Set if the texel bytes are not here: the mips have their sizes only (pixels.h).
    std::shared_ptr<Pixels> pixels{};
    friend bool operator==(const Model&, const Model&) = default;
};

}  // namespace aether::assets
