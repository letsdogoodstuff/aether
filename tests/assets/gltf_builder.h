#pragma once

// Writes small glTF and GLB files for the tests.

#include <doctest/doctest.h>

#include <unistd.h>

#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

#include "aether/core/json.h"
#include "support.h"

#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Weverything"
#define STB_IMAGE_WRITE_STATIC
#define STB_IMAGE_WRITE_IMPLEMENTATION
#include <stb_image_write.h>
#pragma clang diagnostic pop

namespace test {

using aether::Json;
namespace fs = std::filesystem;

struct TempDir {
    fs::path path;
    TempDir() {
        std::string pattern = (fs::temp_directory_path() / "aether-assets-XXXXXX").string();
        REQUIRE(::mkdtemp(pattern.data()) != nullptr);
        path = fs::canonical(pattern);
    }
    ~TempDir() {
        std::error_code ec;
        fs::remove_all(path, ec);
    }
    void write(const std::string& relative, std::string_view data) const {
        fs::create_directories((path / relative).parent_path());
        std::ofstream(path / relative, std::ios::binary).write(data.data(), static_cast<std::streamsize>(data.size()));
    }
};

inline Json json(const std::string& text) { return ok(aether::parse_json(text)); }

inline std::string base64(std::string_view in) {
    static constexpr char table[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    std::string out;
    for (std::size_t i = 0; i < in.size(); i += 3) {
        std::uint32_t n = 0;
        for (std::size_t j = 0; j < 3; ++j) n = n << 8 | (i + j < in.size() ? static_cast<std::uint8_t>(in[i + j]) : 0u);
        const std::size_t have = std::min<std::size_t>(3, in.size() - i);
        for (std::size_t j = 0; j < 4; ++j) out += j <= have ? table[n >> (18 - 6 * j) & 63] : '=';
    }
    return out;
}

inline std::string png(int width, int height, const std::vector<std::uint8_t>& rgba) {
    std::string out;
    stbi_write_png_to_func(
        [](void* context, void* data, int size) {
            static_cast<std::string*>(context)->append(static_cast<const char*>(data), static_cast<std::size_t>(size));
        },
        &out, width, height, 4, rgba.data(), width * 4);
    return out;
}

// A document being assembled: one binary buffer, plus whatever top-level arrays the test adds.
struct Gltf {
    Json doc = json(R"({"asset":{"version":"2.0"}})");
    std::string bin;

    // Appends to a top-level array and returns the index.
    std::size_t add(const char* array, Json value) {
        if (!doc.find(array)) doc.set(array, Json::make_array());
        Json list = *doc.find(array);
        list.push(std::move(value));
        const std::size_t index = list.as_array()->size() - 1;
        doc.set(array, std::move(list));
        return index;
    }
    std::size_t view(const void* data, std::size_t size) {
        while (bin.size() % 4) bin += '\0';
        const std::size_t offset = bin.size();
        bin.append(static_cast<const char*>(data), size);
        Json v = Json::make_object();
        v.set("buffer", 0);
        v.set("byteOffset", offset);
        v.set("byteLength", size);
        return add("bufferViews", std::move(v));
    }
    template <class T>
    std::size_t accessor(const std::vector<T>& values, const char* type, int components) {
        const int code = std::is_same_v<T, float> ? 5126 : std::is_same_v<T, std::uint32_t> ? 5125
                         : std::is_same_v<T, std::uint16_t> ? 5123 : 5121;
        Json a = Json::make_object();
        a.set("bufferView", view(values.data(), values.size() * sizeof(T)));
        a.set("componentType", code);
        a.set("count", values.size() / static_cast<std::size_t>(components));
        a.set("type", type);
        return add("accessors", std::move(a));
    }

    std::string text(const std::string& buffer_uri) {
        Json out = doc;
        if (!bin.empty()) {
            Json buffer = Json::make_object();
            buffer.set("byteLength", bin.size());
            if (!buffer_uri.empty()) buffer.set("uri", buffer_uri);
            out.set("buffers", Json(Json::Array{buffer}));
        }
        return aether::write_json(out);
    }
    std::string embedded() { return text("data:application/octet-stream;base64," + base64(bin)); }
    std::string glb() {
        std::string chunk = text("");
        while (chunk.size() % 4) chunk += ' ';
        std::string binary = bin;
        while (binary.size() % 4) binary += '\0';
        std::string out = "glTF";
        const auto u32 = [&](std::size_t v) {
            const auto x = static_cast<std::uint32_t>(v);
            out.append(reinterpret_cast<const char*>(&x), 4);
        };
        u32(2);
        u32(12 + 8 + chunk.size() + (binary.empty() ? 0 : 8 + binary.size()));
        u32(chunk.size());
        u32(0x4E4F534A);
        out += chunk;
        if (!binary.empty()) {
            u32(binary.size());
            u32(0x004E4942);
            out += binary;
        }
        return out;
    }
};

// A bumpy grid in the XY plane facing +Z, with U along +X and V down (-Y), as glTF has it.
struct Grid {
    std::vector<float> positions, normals, uvs;
    std::vector<std::uint32_t> indices;
};
inline Grid grid(int n, float bump = 0.05f) {
    Grid g;
    for (int y = 0; y <= n; ++y) {
        for (int x = 0; x <= n; ++x) {
            const float u = static_cast<float>(x) / static_cast<float>(n), v = static_cast<float>(y) / static_cast<float>(n);
            g.positions.insert(g.positions.end(), {u, 1 - v, bump * std::sin(u * 7) * std::sin(v * 5)});
            g.normals.insert(g.normals.end(), {0, 0, 1});
            g.uvs.insert(g.uvs.end(), {u, v});
        }
    }
    const auto at = [n](int x, int y) { return static_cast<std::uint32_t>(y * (n + 1) + x); };
    for (int y = 0; y < n; ++y) {
        for (int x = 0; x < n; ++x) {
            g.indices.insert(g.indices.end(), {at(x, y), at(x, y + 1), at(x + 1, y), at(x + 1, y), at(x, y + 1), at(x + 1, y + 1)});
        }
    }
    return g;
}

// Adds a one-primitive mesh of the grid and a node for it.
inline void add_grid(Gltf& g, const Grid& grid, int material = -1, const char* mesh_name = "grid", bool normals = true) {
    Json attributes = Json::make_object();
    attributes.set("POSITION", g.accessor(grid.positions, "VEC3", 3));
    if (normals) attributes.set("NORMAL", g.accessor(grid.normals, "VEC3", 3));
    attributes.set("TEXCOORD_0", g.accessor(grid.uvs, "VEC2", 2));
    Json primitive = Json::make_object();
    primitive.set("attributes", std::move(attributes));
    primitive.set("indices", g.accessor(grid.indices, "SCALAR", 1));
    if (material >= 0) primitive.set("material", material);
    Json mesh = Json::make_object();
    mesh.set("name", mesh_name);
    mesh.set("primitives", Json(Json::Array{primitive}));
    const std::size_t index = g.add("meshes", std::move(mesh));
    Json node = Json::make_object();
    node.set("mesh", index);
    node.set("name", mesh_name);
    g.add("nodes", std::move(node));
}

}  // namespace test
