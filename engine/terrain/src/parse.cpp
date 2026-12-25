// Strokes and materials from JSON, checked: a wrong field is named, an unknown one refused.

#include <algorithm>
#include <cmath>
#include <format>

#include "aether/terrain/terrain.h"

namespace aether::terrain {
namespace {

constexpr double kFar = 100'000;  // no coordinate or size beyond this

// Reads the members of one object. The first thing wrong is kept; what is read after it does not matter.
struct Reader {
    const Json& object;
    const std::string& path;
    Errors errors{};

    void wrong(std::string_view key, std::string message) {
        if (errors.empty()) errors.push_back({.code = ErrorCode::invalid_value, .message = std::move(message), .path = join_path(path, key)});
    }
    bool only(std::initializer_list<std::string_view> keys) {
        const Json::Object* o = object.as_object();
        if (!o) {
            if (errors.empty()) errors.push_back({.code = ErrorCode::invalid_value, .message = "an object is expected", .path = path});
            return false;
        }
        for (const auto& [key, value] : *o)
            if (std::ranges::find(keys, std::string_view(key)) == keys.end()) wrong(key, "there is no such field here");
        return true;
    }
    static std::optional<float> finite(const Json* j) {
        const auto n = j ? j->as_number() : std::nullopt;
        if (!n || !(std::abs(*n) <= kFar)) return std::nullopt;
        return static_cast<float>(*n);
    }
    float number(std::string_view key, std::optional<float> otherwise, float least = -1e5f, float most = 1e5f) {
        const Json* j = object.find(key);
        if (!j && otherwise) return *otherwise;
        const auto n = finite(j);
        if (!n || *n < least || *n > most) {
            wrong(key, std::format("a number from {} to {} is expected", least, most));
            return otherwise.value_or(least > 0 ? least : 0);
        }
        return *n;
    }
    template <std::size_t N>
    static bool numbers(const Json* j, std::array<float, N>& out) {
        const Json::Array* a = j ? j->as_array() : nullptr;
        if (!a || a->size() != N) return false;
        for (std::size_t i = 0; i < N; ++i) {
            const auto n = finite(&(*a)[i]);
            if (!n) return false;
            out[i] = *n;
        }
        return true;
    }
    Vec3 vector(std::string_view key) {
        std::array<float, 3> v{};
        if (!numbers(object.find(key), v)) wrong(key, "[x, y, z] is expected");
        return {v[0], v[1], v[2]};
    }
    std::array<float, 2> pair(std::string_view key) {
        std::array<float, 2> v{};
        if (!numbers(object.find(key), v)) wrong(key, "[x, z] is expected");
        return v;
    }
    template <std::size_t N>
    std::vector<Vec3> points(std::size_t least) {
        std::vector<Vec3> out;
        const Json* j = object.find("points");
        const Json::Array* a = j ? j->as_array() : nullptr;
        if (!a || a->size() < least || a->size() > kMostPoints) {
            wrong("points", std::format("{} to {} points are expected", least, kMostPoints));
            return {Vec3{}, Vec3{}, Vec3{}};
        }
        for (const Json& one : *a) {
            std::array<float, N> v{};
            if (!numbers(&one, v)) wrong("points", N == 2 ? "each point is [x, z]" : "each point is [x, y, z]");
            out.push_back(N == 2 ? Vec3{v[0], 0, v[1]} : Vec3{v[0], v[1], v[N - 1]});
        }
        return out;
    }
    bool flag(std::string_view key) {
        const Json* j = object.find(key);
        if (!j) return false;
        const auto b = j->as_bool();
        if (!b) wrong(key, "true or false is expected");
        return b.value_or(false);
    }
    std::string text(std::string_view key) {
        const Json* j = object.find(key);
        if (!j) return {};
        const std::string* s = j->as_string();
        if (!s || s->size() > 64) {
            wrong(key, "a text of at most 64 bytes is expected");
            return {};
        }
        return *s;
    }
};

Result<Shape> parse_shape(const Json& given, const std::string& path) {
    Reader r{given, path};
    const std::string kind = given.as_object() ? r.text("kind") : std::string();
    Shape s;
    if (kind == "ground") {
        r.only({"kind", "from", "to", "height", "relief", "scale"});
        s.kind = ShapeKind::ground;
        const auto a = r.pair("from"), b = r.pair("to");
        s.min = {std::min(a[0], b[0]), 0, std::min(a[1], b[1])};
        s.max = {std::max(a[0], b[0]), 0, std::max(a[1], b[1])};
        s.height = r.number("height", std::nullopt);
        s.relief = r.number("relief", 0.0f, 0, 100);
        s.scale = r.number("scale", 12.0f, 0.5f, 10000);
    } else if (kind == "box") {
        r.only({"kind", "min", "max", "round"});
        s.kind = ShapeKind::box;
        s.min = r.vector("min");
        s.max = r.vector("max");
        s.round = r.number("round", 0.0f, 0, 1000);
        if (!(s.min.x <= s.max.x && s.min.y <= s.max.y && s.min.z <= s.max.z)) r.wrong("max", "max is not below min along any axis");
    } else if (kind == "sphere") {
        r.only({"kind", "center", "radius"});
        s.kind = ShapeKind::sphere;
        s.center = r.vector("center");
        s.radius = r.number("radius", std::nullopt, 0.05f, 1000);
    } else if (kind == "hill") {
        r.only({"kind", "center", "radius", "height", "plateau"});
        s.kind = ShapeKind::hill;
        s.center = r.vector("center");
        s.radius = r.number("radius", std::nullopt, 0.05f, 1000);
        s.height = r.number("height", std::nullopt, -1000, 1000);
        s.plateau = r.number("plateau", 0.0f, 0, 0.95f);
    } else if (kind == "path") {
        r.only({"kind", "points", "radius", "flat"});
        s.kind = ShapeKind::path;
        s.points = r.points<3>(1);
        s.flat = r.flag("flat");
        const Json* radius = given.find("radius");
        if (const Json::Array* each = radius ? radius->as_array() : nullptr) {
            if (each->size() != s.points.size()) r.wrong("radius", "one radius, or one for each point");
            for (const Json& one : *each) {
                const auto n = Reader::finite(&one);
                if (!n || *n < 0.05f || *n > 1000) r.wrong("radius", "a radius is 0.05 to 1000");
                s.radii.push_back(n.value_or(1));
            }
            for (const float one : s.radii) s.radius = std::max(s.radius, one);
        } else {
            s.radius = r.number("radius", std::nullopt, 0.05f, 1000);
        }
    } else if (kind == "prism") {
        r.only({"kind", "points", "bottom", "top", "batter", "round", "wobble"});
        s.kind = ShapeKind::prism;
        s.points = r.points<2>(3);
        s.bottom = r.number("bottom", std::nullopt);
        s.top = r.number("top", std::nullopt);
        s.batter = r.number("batter", 0.0f, -4, 4);
        s.round = r.number("round", 0.0f, 0, 100);
        s.wobble = r.number("wobble", 0.0f, 0, 100);
        if (!(s.bottom <= s.top)) r.wrong("top", "top is not below bottom");
    } else if (kind == "trench") {
        r.only({"kind", "points", "width", "flare", "height"});
        s.kind = ShapeKind::trench;
        s.points = r.points<3>(2);
        s.width = r.number("width", std::nullopt, 0.05f, 1000);
        s.flare = r.number("flare", 0.0f, 0, 4);
        s.height = r.number("height", 0.0f, 0, 1000);
    } else {
        r.wrong("kind", "one of ground, box, sphere, path, hill, prism, trench");
    }
    if (!r.errors.empty()) return fail(std::move(r.errors));
    return s;
}

// The keys of a layer of ground beyond its colours, over what `layer` already holds.
void read_pattern(Reader& r, GroundLayer& layer) {
    layer.roughness = r.number("roughness", layer.roughness, 0, 1);
    layer.scale = r.number("scale", layer.scale, 0.05f, 100);
    layer.grain = r.number("grain", layer.grain, 0, 1);
    layer.strata = r.number("strata", layer.strata, 0, 1);
    layer.bump = r.number("bump", layer.bump, 0, 1);
    layer.patches = r.number("patches", layer.patches, 0, 1);
}

void read_kind(Reader& r, const Json& given, std::optional<GroundLayer>& out) {
    if (!given.find("kind")) return;
    out = ground_of(r.text("kind"));
    if (!out) r.wrong("kind", "one of grass, earth, rock, sand, snow");
}

bool read_colour(Reader& r, const Json& given, std::string_view key, std::array<float, 3>& out, float most) {
    const Json* j = given.find(key);
    if (!j) return false;
    if (!Reader::numbers(j, out) || std::ranges::any_of(out, [&](float c) { return c < 0 || c > most; })) r.wrong(key, std::format("three numbers from 0 to {} are expected", most));
    return true;
}

// The second tone of a kind, carried over to a colour of one's own.
std::array<float, 3> second_of(const std::array<float, 3>& color, const std::optional<GroundLayer>& kind) {
    std::array<float, 3> out = color;
    if (kind)
        for (std::size_t c = 0; c < 3; ++c) out[c] = std::min(color[c] * kind->second[c] / std::max(kind->color[c], 1e-4f), 1.0f);
    return out;
}

}  // namespace

std::optional<GroundLayer> ground_of(std::string_view kind) {
    //                                   colour                   second                  rough  scale grain strata bump patches
    if (kind == "grass") return GroundLayer{{0.045f, 0.115f, 0.012f}, {0.085f, 0.17f, 0.022f}, 0.95f, 2.5f, 0.25f, 0.0f, 0.5f, 0.8f};
    if (kind == "earth") return GroundLayer{{0.15f, 0.082f, 0.042f}, {0.11f, 0.062f, 0.033f}, 0.95f, 2.5f, 0.25f, 0.0f, 0.5f};
    if (kind == "rock") return GroundLayer{{0.25f, 0.22f, 0.18f}, {0.18f, 0.165f, 0.15f}, 0.85f, 2.5f, 0.25f, 0.6f, 0.8f, 0.8f};
    if (kind == "sand") return GroundLayer{{0.42f, 0.31f, 0.17f}, {0.36f, 0.26f, 0.14f}, 0.9f, 2.5f, 0.2f, 0.0f, 0.3f};
    if (kind == "snow") return GroundLayer{{0.82f, 0.84f, 0.88f}, {0.76f, 0.80f, 0.87f}, 0.6f, 2.5f, 0.1f, 0.0f, 0.2f};
    return std::nullopt;
}

Result<GroundLayer> parse_ground_layer(const Json& given, const std::string& path) {
    Reader r{given, path};
    GroundLayer out;
    if (r.only({"kind", "base_color", "second_color", "roughness", "scale", "grain", "strata", "bump", "patches", "emissive_color", "emissive_nits"})) {
        std::optional<GroundLayer> kind;
        read_kind(r, given, kind);
        if (kind) out = *kind;
        if (read_colour(r, given, "base_color", out.color, 1)) out.second = second_of(out.color, kind);
        else if (!given.find("kind")) r.wrong("kind", "a layer has a kind or a base_color");
        read_colour(r, given, "second_color", out.second, 1);
        read_pattern(r, out);
        std::array<float, 3> light{1, 1, 1};
        read_colour(r, given, "emissive_color", light, 1);
        const float nits = r.number("emissive_nits", 0.0f, 0, 1e5f);
        for (std::size_t c = 0; c < 3; ++c) out.emissive[c] = light[c] * nits;
    }
    if (!r.errors.empty()) return fail(std::move(r.errors));
    return out;
}

Result<Material> parse_material(const Json& given, const std::string& path) {
    Reader r{given, path};
    Material m;
    if (r.only({"name", "color", "color2", "roughness", "emissive", "kind", "scale", "grain", "strata", "bump", "patches"})) {
        m.name = r.text("name");
        if (m.name.empty()) r.wrong("name", "a material has a name");
        const auto color = [&](std::string_view key, std::array<float, 3>& out, float most) {
            const Json* j = given.find(key);
            if (j && (!Reader::numbers(j, out) || std::ranges::any_of(out, [&](float c) { return c < 0 || c > most; })))
                r.wrong(key, std::format("three numbers from 0 to {} are expected", most));
        };
        std::optional<GroundLayer> kind;
        read_kind(r, given, kind);
        if (!given.find("color") && !kind) r.wrong("color", "a material has a colour, or a kind that brings one");
        if (kind) m.color = kind->color, m.color2 = kind->second, m.roughness = kind->roughness;
        color("color", m.color, 1);
        if (given.find("color")) m.color2 = second_of(m.color, kind);
        color("color2", m.color2, 1);
        m.roughness = r.number("roughness", m.roughness, 0, 1);
        color("emissive", m.emissive, 1000);
        if (std::ranges::any_of(std::array{"kind", "scale", "grain", "strata", "bump", "patches"}, [&](const char* key) { return given.find(key) != nullptr; })) {
            GroundLayer layer = kind.value_or(GroundLayer{});
            read_pattern(r, layer);
            m.pattern = layer;
        }
    }
    if (!r.errors.empty()) return fail(std::move(r.errors));
    return m;
}

Result<Stroke> parse_stroke(const Json& given, std::span<const Material> materials, std::uint32_t seed, const std::string& path) {
    Reader r{given, path};
    Stroke s;
    if (r.only({"op", "shape", "material", "blend", "rough", "seed", "strength", "tag"})) {
        constexpr std::string_view ops[]{"add", "subtract", "smooth", "paint", "flatten", "erase"};
        const std::string op = r.text("op");
        const auto found = std::ranges::find(ops, std::string_view(op));
        if (found == std::end(ops)) r.wrong("op", "one of add, subtract, smooth, paint, flatten, erase");
        else s.op = static_cast<Op>(found - std::begin(ops));
        if (const std::string name = r.text("material"); !name.empty()) {
            const auto at = std::ranges::find(materials, name, &Material::name);
            if (at == materials.end()) r.wrong("material", "the terrain has no material of this name");
            else s.material = static_cast<int>(at - materials.begin());
        } else if (s.op == Op::add) {
            s.material = 0;
        } else if (s.op == Op::paint) {
            r.wrong("material", "paint needs a material");
        }
        s.blend = r.number("blend", 0.3f, 0, 8);
        s.rough = r.number("rough", 0.0f, 0, 8);
        s.strength = r.number("strength", 0.5f, 0, 1);
        s.tag = r.text("tag");
        const Json* shape = given.find("shape");
        if (!shape) {
            r.wrong("shape", "a stroke has a shape");
        } else {
            auto made = parse_shape(*shape, join_path(path, "shape"));
            if (!made) return fail(std::move(made.error()));
            s.shape = std::move(*made);
            std::uint64_t hash = 1469598103934665603ull ^ seed;
            for (const char c : write_json(*shape)) hash = (hash ^ static_cast<unsigned char>(c)) * 1099511628211ull;
            s.seed = static_cast<std::uint32_t>(r.number("seed", static_cast<float>(hash % 16'000'000), 0, 16'000'000));
        }
    }
    if (!r.errors.empty()) return fail(std::move(r.errors));
    return s;
}

}  // namespace aether::terrain
