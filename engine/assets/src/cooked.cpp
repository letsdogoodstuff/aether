#include "aether/assets/cooked.h"

#include <algorithm>
#include <bit>
#include <cmath>
#include <cstring>
#include <format>
#include <type_traits>

#include "hash.h"
#include "store.h"

namespace aether::assets {
namespace {

static_assert(std::endian::native == std::endian::little, "the cooked format is little-endian");

constexpr std::string_view kMagic = "AETHCOOK";

// One `io` overload describes each type for both directions. Padding-free arrays of numbers are
// copied whole; everything else goes field by field.
template <class T>
inline constexpr bool kRaw = false;
template <class T>
    requires std::is_arithmetic_v<T>
inline constexpr bool kRaw<T> = !std::is_same_v<T, bool>;
template <>
inline constexpr bool kRaw<Vec2> = sizeof(Vec2) == 8;
template <>
inline constexpr bool kRaw<Vec3> = sizeof(Vec3) == 12;
template <class T, std::size_t N>
inline constexpr bool kRaw<std::array<T, N>> = kRaw<T>;
template <>
inline constexpr bool kRaw<Mat4> = sizeof(Mat4) == 64;
template <>
inline constexpr bool kRaw<Meshlet> = sizeof(Meshlet) == 48;

struct Writer {
    platform::LargeString out;
    static constexpr bool reading = false;
    // Textures whose bytes are kept in their own files, and so are not written here.
    const std::function<bool(const TextureData&)>* elsewhere = nullptr;
    void bytes(const void* data, std::size_t size) {
        if (size != 0) out.append(static_cast<const char*>(data), size);
    }
};

struct Reader {
    std::string_view in;
    bool failed = false;
    static constexpr bool reading = true;
    void bytes(void* data, std::size_t size) {
        if (failed || size > in.size()) {
            failed = true;
            return;
        }
        if (size != 0) std::memcpy(data, in.data(), size);
        in.remove_prefix(size);
    }
};

template <class A, class T>
    requires kRaw<std::remove_const_t<T>>
void io(A& a, T& value) {
    a.bytes(&value, sizeof value);
}
template <class A>
void io(A& a, bool& value) {
    std::uint8_t byte = value ? 1 : 0;
    a.bytes(&byte, 1);
    if constexpr (A::reading) {
        if (byte > 1) a.failed = true;
        value = byte == 1;
    }
}
template <class A, class E>
    requires std::is_enum_v<E>
void io_enum(A& a, E& value, E last) {
    auto byte = static_cast<std::uint8_t>(value);
    a.bytes(&byte, 1);
    if constexpr (A::reading) {
        if (byte > static_cast<std::uint8_t>(last)) a.failed = true;
        else value = static_cast<E>(byte);
    }
}

// The count is checked against the bytes left before anything is allocated. An element takes at
// least one byte on disk, so a hostile count cannot exceed the file size.
template <class A, class C>
std::size_t io_count(A& a, C& container, std::size_t min_element_bytes) {
    std::uint64_t count = container.size();
    a.bytes(&count, sizeof count);
    if constexpr (A::reading) {
        if (a.failed || count > a.in.size() / min_element_bytes) {
            a.failed = true;
            count = 0;
        }
    }
    return static_cast<std::size_t>(count);
}
template <class A>
void io(A& a, std::string& value) {
    const std::size_t count = io_count(a, value, 1);
    if constexpr (A::reading) value.resize(count);
    a.bytes(value.data(), count);
}
template <class A, class T, class Allocator>
void io(A& a, std::vector<T, Allocator>& value) {
    if constexpr (kRaw<T>) {
        const std::size_t count = io_count(a, value, sizeof(T));
        if constexpr (A::reading) value.resize(count);
        a.bytes(value.data(), count * sizeof(T));
    } else {
        const std::size_t count = io_count(a, value, 1);
        if constexpr (A::reading) {
            value.clear();
            // Grown one at a time: an in-memory element is larger than its smallest encoding.
            for (std::size_t i = 0; i < count && !a.failed; ++i) io(a, value.emplace_back());
        } else {
            for (T& item : value) io(a, item);
        }
    }
}

template <class A, class... T>
    requires(sizeof...(T) > 1)
void io(A& a, T&... values) {
    (io(a, values), ...);
}

template <class A>
void io(A& a, Warning& v) {
    io(a, v.code, v.message, v.path);
}
template <class A>
void io(A& a, Bounds& v) {
    io(a, v.min, v.max);
}
template <class A>
void io(A& a, Lod& v) {
    io(a, v.index_offset, v.index_count, v.meshlet_offset, v.meshlet_count, v.error);
}
template <class A>
void io(A& a, Submesh& v) {
    io(a, v.material, v.bounds, v.lods, v.ray_proxy);
}
template <class A>
void io(A& a, MeshData& v) {
    io(a, v.name, v.positions, v.normals, v.tangents, v.uv0, v.uv1, v.colors, v.joints, v.weights, v.indices,
       v.meshlets, v.meshlet_vertices, v.meshlet_triangles, v.submeshes, v.bounds);
}
template <class A>
void io(A& a, Mip& v) {
    io(a, v.width, v.height, v.bytes);
}
template <class A>
void io(A& a, TextureData& v) {
    io(a, v.name);
    io_enum(a, v.usage, TextureUsage::data);
    io_enum(a, v.format, TextureFormat::bc5);
    io(a, v.srgb);
    io_enum(a, v.wrap_u, Wrap::mirror);
    io_enum(a, v.wrap_v, Wrap::mirror);
    io(a, v.nearest, v.alpha_cutoff);
    // The levels as a list. Writing takes them as they are, without a copy and without unsharing them.
    std::vector<Mip> own;
    std::vector<Mip>* levels = &own;
    if constexpr (!A::reading) {
        if (const auto shared = v.mips.share()) {
            if (a.elsewhere && (*a.elsewhere)(v)) {
                for (const Mip& mip : *shared) own.push_back({mip.width, mip.height, {}});
            } else {
                levels = const_cast<std::vector<Mip>*>(shared.get());
            }
        }
    }
    io(a, *levels, v.content_hash, v.key);
    if constexpr (A::reading) v.mips = std::move(own);
}
template <class A>
void io(A& a, TextureRef& v) {
    io(a, v.texture, v.uv_set, v.offset, v.scale, v.rotation);
}
template <class A>
void io(A& a, HitMaterial& v) {
    io(a, v.base_color, v.emissive_nits, v.roughness, v.metallic, v.opacity, v.base_color_error,
       v.emissive_error_nits, v.roughness_error, v.metallic_error, v.opacity_error);
}
template <class A>
void io(A& a, MaterialData& v) {
    io(a, v.name, v.base_color, v.opacity, v.metallic, v.roughness, v.emissive_color, v.emissive_nits,
       v.base_color_texture, v.metallic_roughness_texture, v.normal_texture, v.emissive_texture, v.occlusion_texture,
       v.normal_scale, v.occlusion_strength);
    io(a, v.ior, v.specular, v.specular_color, v.specular_texture, v.specular_color_texture, v.clearcoat,
       v.clearcoat_roughness, v.clearcoat_texture, v.clearcoat_roughness_texture, v.clearcoat_normal_texture,
       v.clearcoat_normal_scale, v.transmission, v.transmission_texture, v.thickness, v.thickness_texture,
       v.attenuation_distance, v.attenuation_color);
    io_enum(a, v.alpha_mode, AlphaMode::blend);
    io(a, v.alpha_cutoff, v.double_sided, v.unlit, v.hit);
}
template <class A>
void io(A& a, scene::Transform& v) {
    io(a, v.position, v.rotation.x, v.rotation.y, v.rotation.z, v.rotation.w, v.scale);
}
template <class A>
void io(A& a, Node& v) {
    io(a, v.name, v.parent, v.local, v.mesh, v.skin, v.camera, v.light);
}
template <class A>
void io(A& a, scene::DirectionalLight& v) {
    io(a, v.color, v.lux, v.angular_diameter, v.cast_shadows);
}
template <class A>
void io(A& a, scene::PointLight& v) {
    io(a, v.color, v.lumens, v.range, v.source_radius, v.cast_shadows);
}
template <class A>
void io(A& a, scene::SpotLight& v) {
    io(a, v.color, v.lumens, v.range, v.source_radius, v.inner_angle, v.outer_angle, v.cast_shadows);
}
template <class A>
void io(A& a, LightData& v) {
    io(a, v.name);
    auto kind = static_cast<std::uint8_t>(v.light.index());
    a.bytes(&kind, 1);
    if constexpr (A::reading) {
        if (kind == 0) v.light = scene::DirectionalLight{};
        else if (kind == 1) v.light = scene::PointLight{};
        else if (kind == 2) v.light = scene::SpotLight{};
        else a.failed = true;
    }
    std::visit([&](auto& light) { io(a, light); }, v.light);
}
template <class A>
void io(A& a, CameraData& v) {
    io(a, v.name);
    io_enum(a, v.camera.projection, scene::Projection::orthographic);
    io(a, v.camera.fov_y, v.camera.ortho_height, v.camera.near_plane, v.camera.far_plane, v.camera.manual_exposure,
       v.camera.exposure_ev100, v.camera.active);
}
template <class A>
void io(A& a, SkinData& v) {
    io(a, v.name, v.joints, v.inverse_bind, v.skeleton);
}
template <class A>
void io(A& a, AnimationChannel& v) {
    io(a, v.node);
    io_enum(a, v.path, ChannelPath::weights);
    io_enum(a, v.interpolation, Interpolation::cubic);
    io(a, v.times, v.values);
}
template <class A>
void io(A& a, AnimationData& v) {
    io(a, v.name, v.channels);
}
template <class A>
void io(A& a, Model& v) {
    io(a, v.meshes, v.materials, v.textures, v.nodes, v.lights, v.cameras, v.skins, v.animations, v.warnings);
}

bool within(std::uint64_t offset, std::uint64_t count, std::uint64_t size) {
    return offset <= size && count <= size - offset;
}
bool index_or_none(std::int32_t index, std::size_t size) {
    return index == -1 || (index >= 0 && static_cast<std::size_t>(index) < size);
}

const char* check_mesh(const MeshData& mesh, std::size_t materials) {
    const std::size_t vertices = mesh.positions.size();
    const auto optional = [&](std::size_t size) { return size == 0 || size == vertices; };
    if (mesh.normals.size() != vertices || !optional(mesh.tangents.size()) || !optional(mesh.uv0.size()) ||
        !optional(mesh.uv1.size()) || !optional(mesh.colors.size()) || !optional(mesh.joints.size()) ||
        !optional(mesh.weights.size())) {
        return "vertex streams differ in length";
    }
    for (const Vec3& p : mesh.positions) {
        if (!std::isfinite(p.x) || !std::isfinite(p.y) || !std::isfinite(p.z)) return "a position is not finite";
    }
    if (std::ranges::any_of(mesh.indices, [&](std::uint32_t i) { return i >= vertices; })) {
        return "a vertex index is out of range";
    }
    if (std::ranges::any_of(mesh.meshlet_vertices, [&](std::uint32_t i) { return i >= vertices; })) {
        return "a meshlet vertex is out of range";
    }
    for (const Meshlet& m : mesh.meshlets) {
        if (m.vertex_count > 256 || m.triangle_count > 512 ||
            !within(m.vertex_offset, m.vertex_count, mesh.meshlet_vertices.size()) ||
            !within(m.triangle_offset, std::uint64_t{m.triangle_count} * 3, mesh.meshlet_triangles.size())) {
            return "a meshlet is out of range";
        }
        for (std::size_t i = 0; i < std::size_t{m.triangle_count} * 3; ++i) {
            if (mesh.meshlet_triangles[m.triangle_offset + i] >= m.vertex_count) return "a meshlet index is out of range";
        }
    }
    const auto lod_ok = [&](const Lod& lod) {
        return lod.index_count % 3 == 0 && within(lod.index_offset, lod.index_count, mesh.indices.size()) &&
               within(lod.meshlet_offset, lod.meshlet_count, mesh.meshlets.size());
    };
    for (const Submesh& s : mesh.submeshes) {
        if (!index_or_none(s.material, materials)) return "a material index is out of range";
        if (s.lods.empty() || !std::ranges::all_of(s.lods, lod_ok) || !lod_ok(s.ray_proxy)) {
            return "a level of detail is out of range";
        }
    }
    return nullptr;
}

Result<void> check(const Model& model, bool textures_elsewhere) {
    const auto bad = [](std::string message, std::string path) {
        return fail(ErrorCode::invalid_value, std::move(message), std::move(path));
    };
    for (std::size_t i = 0; i < model.meshes.size(); ++i) {
        if (const char* problem = check_mesh(model.meshes[i], model.materials.size())) {
            return bad(problem, index_path("meshes", i));
        }
    }
    for (std::size_t i = 0; i < model.textures.size(); ++i) {
        const TextureData& t = model.textures[i];
        if (t.mips.empty()) return bad("a texture has no mips", index_path("textures", i));
        const bool elsewhere = textures_elsewhere && !t.key.empty() &&
                               std::ranges::all_of(t.mips, [](const Mip& m) { return m.bytes.empty(); });
        for (const Mip& mip : t.mips) {
            if (mip.width == 0 || mip.height == 0 || mip.width > 32768 || mip.height > 32768 ||
                (!elsewhere && mip.bytes.size() != mip_byte_size(t.format, mip.width, mip.height))) {
                return bad("a mip has the wrong size", index_path("textures", i));
            }
        }
    }
    for (std::size_t i = 0; i < model.materials.size(); ++i) {
        const MaterialData& m = model.materials[i];
        for (const TextureRef* ref : texture_refs(m)) {
            if (!index_or_none(ref->texture, model.textures.size()) || ref->uv_set > 1) {
                return bad("a texture reference is out of range", index_path("materials", i));
            }
        }
    }
    for (std::size_t i = 0; i < model.textures.size(); ++i) {
        // A key names a file, so it is a digest and nothing else.
        const std::string& key = model.textures[i].key;
        if (!key.empty() && (key.size() != 64 || key.find_first_not_of("0123456789abcdef") != std::string::npos))
            return bad("a texture key is not a digest", index_path("textures", i));
    }
    for (std::size_t i = 0; i < model.nodes.size(); ++i) {
        const Node& n = model.nodes[i];
        if (!index_or_none(n.parent, i) || !index_or_none(n.mesh, model.meshes.size()) ||
            !index_or_none(n.skin, model.skins.size()) || !index_or_none(n.camera, model.cameras.size()) ||
            !index_or_none(n.light, model.lights.size())) {
            return bad("a node reference is out of range", index_path("nodes", i));
        }
    }
    for (std::size_t i = 0; i < model.skins.size(); ++i) {
        const SkinData& s = model.skins[i];
        if (s.joints.size() != s.inverse_bind.size() || !index_or_none(s.skeleton, model.nodes.size()) ||
            std::ranges::any_of(s.joints, [&](std::uint32_t j) { return j >= model.nodes.size(); })) {
            return bad("a skin is inconsistent", index_path("skins", i));
        }
    }
    for (std::size_t i = 0; i < model.animations.size(); ++i) {
        for (const AnimationChannel& c : model.animations[i].channels) {
            if (c.node >= model.nodes.size()) return bad("a channel node is out of range", index_path("animations", i));
            const std::size_t per_key = (c.path == ChannelPath::rotation ? 4u : c.path == ChannelPath::weights ? 1u : 3u) *
                                        (c.interpolation == Interpolation::cubic ? 3u : 1u);
            const std::size_t expected = c.times.size() * per_key;
            if (c.path == ChannelPath::weights ? expected != 0 && c.values.size() % expected != 0 : c.values.size() != expected)
                return bad("a channel's values do not fit its times", index_path("animations", i));
        }
    }
    return {};
}

platform::LargeString write(const Model& model, std::string_view key,
                            const std::function<bool(const TextureData&)>* elsewhere) {
    // What almost all of it will be, so that the buffer does not double its way there.
    std::size_t expected = std::size_t{1} << 16;
    for (const TextureData& t : model.textures) expected += elsewhere && (*elsewhere)(t) ? 0 : t.byte_size();
    for (const MeshData& m : model.meshes) expected += m.byte_size();
    // One buffer: the header is filled in once the body behind it is known.
    constexpr std::size_t kHeader = kMagic.size() + sizeof(std::uint32_t) + 2 * sizeof(std::uint64_t);
    Writer file;
    file.elsewhere = elsewhere;
    file.out.reserve(expected);
    file.out.resize(kHeader);
    std::string key_copy(key);
    io(file, key_copy);
    // Writing does not modify; `io` takes mutable references so that one description serves both ways.
    io(file, const_cast<Model&>(model));
    std::uint32_t version = kCookedVersion;
    std::uint64_t size = file.out.size() - kHeader;
    std::uint64_t checksum = xxh64(std::string_view(file.out).substr(kHeader));
    Writer header;
    header.bytes(kMagic.data(), kMagic.size());
    io(header, version, size, checksum);
    file.out.replace(0, kHeader, header.out);
    return std::move(file.out);
}

}  // namespace

Result<void> check_model(const Model& model) { return check(model, false); }

platform::LargeString write_cooked(const Model& model, std::string_view key) { return write(model, key, nullptr); }

platform::LargeString write_cooked(const Model& model, std::string_view key,
                                   const std::function<bool(const TextureData&)>& elsewhere) {
    return write(model, key, &elsewhere);
}

Result<Cooked> read_cooked(std::string_view bytes) {
    const auto bad = [](std::string message) { return fail(ErrorCode::invalid_value, std::move(message), "cooked"); };
    Reader header{bytes};
    std::array<char, 8> magic{};
    std::uint32_t version = 0;
    std::uint64_t size = 0, checksum = 0;
    header.bytes(magic.data(), magic.size());
    io(header, version, size, checksum);
    if (header.failed || std::string_view(magic.data(), magic.size()) != kMagic) return bad("not a cooked asset");
    if (version != kCookedVersion) return bad(std::format("unsupported cooked version {}", version));
    if (size != header.in.size()) return bad("truncated or padded file");
    if (xxh64(header.in) != checksum) return bad("checksum mismatch");
    Cooked out;
    Reader body{header.in};
    io(body, out.key);
    io(body, out.model);
    if (body.failed || !body.in.empty()) return bad("malformed content");
    if (auto checked = check(out.model, true); !checked) return std::unexpected(std::move(checked.error()));
    return out;
}

// A texture's own file: the statistics, then a cooked model that holds nothing but it.
platform::LargeString write_texture(const TextureData& texture, const TextureStatistics& statistics) {
    Model one;
    one.textures.push_back(texture);  // shares the bytes
    Writer head;
    auto& s = const_cast<TextureStatistics&>(statistics);
    io(head, s.mean, s.deviation, s.alpha);
    platform::LargeString out = std::move(head.out);
    out += write_cooked(one, texture.key);
    return out;
}

Result<StoredTexture> read_texture(std::string_view bytes, const std::string& key) {
    StoredTexture out;
    Reader head{bytes};
    io(head, out.statistics.mean, out.statistics.deviation, out.statistics.alpha);
    if (head.failed) return fail(ErrorCode::invalid_value, "truncated texture file", "cooked");
    auto cooked = read_cooked(head.in);
    if (!cooked) return std::unexpected(std::move(cooked.error()));
    const auto& textures = std::as_const(cooked->model.textures);
    if (cooked->key != key || textures.size() != 1 || textures[0].key != key ||
        std::ranges::any_of(textures[0].mips, [](const Mip& m) { return m.bytes.empty(); })) {
        return fail(ErrorCode::invalid_value, "not the texture it is named after", "cooked");
    }
    out.texture = std::move(cooked->model.textures[0]);
    return out;
}

}  // namespace aether::assets
