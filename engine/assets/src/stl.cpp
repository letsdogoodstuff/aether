#include "stl.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <format>
#include <limits>
#include <string>

namespace aether::assets {
namespace {

using Point = std::array<float, 3>;

std::unexpected<Errors> bad(std::string message) { return fail(ErrorCode::invalid_value, std::move(message), "stl"); }

std::unexpected<Errors> too_many(std::size_t limit) {
    return fail(ErrorCode::limit_exceeded, std::format("it has more than {} triangles", limit), "stl");
}

constexpr std::string_view kSpace = " \t\r\n\v\f";

std::string_view word(std::string_view& text) {
    const std::size_t start = text.find_first_not_of(kSpace);
    if (start == std::string_view::npos) {
        text = {};
        return {};
    }
    const std::size_t end = std::min(text.find_first_of(kSpace, start), text.size());
    const std::string_view out = text.substr(start, end - start);
    text.remove_prefix(end);
    return out;
}

bool is(std::string_view text, std::string_view lower) {
    return std::ranges::equal(text, lower, [](char a, char b) { return std::tolower(static_cast<unsigned char>(a)) == b; });
}

bool number(std::string_view text, float& out) {
    std::array<char, 64> copy{};
    if (text.empty() || text.size() >= copy.size()) return false;
    std::memcpy(copy.data(), text.data(), text.size());
    char* end = nullptr;
    out = std::strtof(copy.data(), &end);
    return end == copy.data() + text.size();
}

bool point(std::string_view& text, Point& out) {
    for (float& value : out)
        if (!number(word(text), value)) return false;
    return true;
}

// Positions of three corners after another, Y-up.
struct Triangles {
    platform::LargeString bytes;
    std::size_t count = 0;
    Point low{}, high{};

    bool add(std::array<Point, 3> corners, Point normal) {
        const auto up = [](Point& p) { p = {p[0], p[2], -p[1]}; };  // a turn, so that no winding changes
        up(normal);
        for (Point& c : corners) {
            if (!std::ranges::all_of(c, [](float v) { return std::isfinite(v); })) return false;
            up(c);
        }
        Point a{}, b{};
        for (std::size_t i = 0; i < 3; ++i) a[i] = corners[1][i] - corners[0][i], b[i] = corners[2][i] - corners[0][i];
        const float facing = (a[1] * b[2] - a[2] * b[1]) * normal[0] + (a[2] * b[0] - a[0] * b[2]) * normal[1] +
                             (a[0] * b[1] - a[1] * b[0]) * normal[2];
        if (facing < 0) std::swap(corners[1], corners[2]);  // a missing or broken normal compares false
        for (const Point& c : corners) {
            for (std::size_t i = 0; i < 3; ++i) {
                low[i] = count == 0 && &c == corners.data() ? c[i] : std::min(low[i], c[i]);
                high[i] = count == 0 && &c == corners.data() ? c[i] : std::max(high[i], c[i]);
            }
        }
        bytes.append(reinterpret_cast<const char*>(corners.data()), sizeof(corners));
        ++count;
        return true;
    }
};

Result<Triangles> binary(std::string_view data, std::size_t limit) {
    if (data.size() < 84) return bad("it is too short for an STL file");
    std::uint32_t count = 0;
    std::memcpy(&count, data.data() + 80, 4);
    if (count == 0) return bad("it has no triangles");
    if (limit != 0 && count > limit) return too_many(limit);
    if ((data.size() - 84) / 50 < count) return bad("it ends before its last triangle");
    Triangles out;
    out.bytes.reserve(std::size_t{count} * 36);
    for (std::size_t t = 0; t < count; ++t) {
        std::array<Point, 4> values;  // the normal, then the corners
        std::memcpy(values.data(), data.data() + 84 + t * 50, sizeof(values));
        if (!out.add({values[1], values[2], values[3]}, values[0])) return bad("a vertex is not a finite number");
    }
    return out;
}

Result<Triangles> ascii(std::string_view text, std::size_t limit) {
    Triangles out;
    Point normal{};
    std::array<Point, 3> corners{};
    std::size_t corner = 0;
    while (!text.empty()) {
        const std::size_t end = std::min(text.find('\n'), text.size());
        std::string_view line = text.substr(0, end);
        text.remove_prefix(std::min(end + 1, text.size()));
        const std::string_view first = word(line);
        if (is(first, "facet")) {
            if (corner != 0) return bad("a facet does not have three vertices");
            normal = {};
            if (is(word(line), "normal") && !point(line, normal)) normal = {};
        } else if (is(first, "vertex")) {
            if (!point(line, corners[corner])) return bad("a vertex line does not have three numbers");
            if (++corner < 3) continue;
            corner = 0;
            if (limit != 0 && out.count >= limit) return too_many(limit);
            if (!out.add(corners, normal)) return bad("a vertex is not a finite number");
        }
    }
    if (out.count == 0 || corner != 0) return bad("it has no complete triangles");
    return out;
}

// Plenty of binary files begin with "solid" too, so a length that fits the triangle count decides first.
bool is_ascii(std::string_view data) {
    if (data.size() >= 84) {
        std::uint32_t count = 0;
        std::memcpy(&count, data.data() + 80, 4);
        if (84 + std::uint64_t{count} * 50 == data.size()) return false;
    }
    std::string_view head = data.substr(0, 1024);
    if (!is(word(head), "solid")) return false;
    return data.substr(0, 1024).find("facet") != std::string_view::npos ||
           data.substr(0, 1024).find("FACET") != std::string_view::npos;
}

void append_u32(platform::LargeString& out, std::size_t value) {
    const auto v = static_cast<std::uint32_t>(value);
    out.append(reinterpret_cast<const char*>(&v), 4);
}

}  // namespace

Result<platform::LargeString> stl_to_glb(std::string_view data, std::size_t max_triangles) {
    // What a GLB's 32-bit lengths hold.
    constexpr std::size_t kMost = (std::numeric_limits<std::uint32_t>::max() - 65536) / 36;
    const std::size_t limit = max_triangles == 0 ? kMost : std::min(max_triangles, kMost);
    auto triangles = is_ascii(data) ? ascii(data, limit) : binary(data, limit);
    if (!triangles) return std::unexpected(std::move(triangles.error()));
    const Triangles& t = *triangles;
    const std::size_t length = t.bytes.size();
    std::string json = std::format(
        R"({{"asset":{{"version":"2.0"}},"scene":0,"scenes":[{{"nodes":[0]}}],"nodes":[{{"mesh":0,"name":"model"}}],)"
        R"("meshes":[{{"name":"model","primitives":[{{"attributes":{{"POSITION":0}}}}]}}],)"
        R"("accessors":[{{"bufferView":0,"componentType":5126,"count":{},"type":"VEC3","min":[{},{},{}],"max":[{},{},{}]}}],)"
        R"("bufferViews":[{{"buffer":0,"byteLength":{}}}],"buffers":[{{"byteLength":{}}}]}})",
        t.count * 3, t.low[0], t.low[1], t.low[2], t.high[0], t.high[1], t.high[2], length, length);
    json.resize((json.size() + 3) & ~std::size_t{3}, ' ');
    platform::LargeString out;
    out.reserve(28 + json.size() + length);
    out.append("glTF");
    append_u32(out, 2);
    append_u32(out, 28 + json.size() + length);
    append_u32(out, json.size());
    append_u32(out, 0x4E4F534A);
    out.append(json.data(), json.size());
    append_u32(out, length);
    append_u32(out, 0x004E4942);
    out.append(t.bytes);
    return out;
}

}  // namespace aether::assets
