#include <algorithm>
#include <bit>
#include <cmath>
#include <cstring>
#include <format>

#include "aether/radiance/reference.h"

// The OpenEXR file layout is published at https://openexr.com/en/latest/OpenEXRFileLayout.html. All values are little endian.
namespace aether::radiance {
namespace {

static_assert(std::endian::native == std::endian::little);
template <class T>
void put(std::string& out, T value) {
    char bytes[sizeof(T)];
    std::memcpy(bytes, &value, sizeof(T));
    out.append(bytes, sizeof(T));
}
void attribute(std::string& out, std::string_view name, std::string_view type, std::string_view value) {
    out.append(name).push_back('\0');
    out.append(type).push_back('\0');
    put(out, static_cast<std::int32_t>(value.size()));
    out.append(value);
}

}  // namespace

Result<std::string> write_exr(std::uint32_t width, std::uint32_t height, std::vector<ExrChannel> channels) {
    const std::size_t pixels = std::size_t{width} * height;
    if (pixels == 0 || channels.empty() || std::ranges::any_of(channels, [&](const ExrChannel& c) { return c.values.size() != pixels || c.name.empty() || c.name.size() > 31; }))
        return fail(ErrorCode::invalid_value, "an EXR file needs pixels, and channels of that size with names of 1 to 31 characters");
    std::ranges::sort(channels, {}, &ExrChannel::name);  // the format demands it

    std::string out;
    put(out, 20000630);  // magic
    put(out, 2);         // version, single-part scanlines
    std::string list;
    for (const ExrChannel& c : channels) {
        list.append(c.name).push_back('\0');
        put(list, 2);  // 32-bit float
        put(list, 0);  // pLinear and reserved
        put(list, 1);  // x and y sampling
        put(list, 1);
    }
    list.push_back('\0');
    attribute(out, "channels", "chlist", list);
    attribute(out, "compression", "compression", std::string_view("\0", 1));
    std::string window;
    for (const std::int32_t v : {0, 0, static_cast<std::int32_t>(width) - 1, static_cast<std::int32_t>(height) - 1}) put(window, v);
    attribute(out, "dataWindow", "box2i", window);
    attribute(out, "displayWindow", "box2i", window);
    attribute(out, "lineOrder", "lineOrder", std::string_view("\0", 1));
    std::string one, zero;
    put(one, 1.0f);
    put(zero, 0.0f);
    put(zero, 0.0f);
    attribute(out, "pixelAspectRatio", "float", one);
    attribute(out, "screenWindowCenter", "v2f", zero);
    attribute(out, "screenWindowWidth", "float", one);
    out.push_back('\0');

    const std::size_t row = std::size_t{width} * 4 * channels.size();
    const std::uint64_t first = out.size() + std::uint64_t{height} * 8;
    for (std::uint32_t y = 0; y < height; ++y) put(out, first + y * std::uint64_t{row + 8});
    for (std::uint32_t y = 0; y < height; ++y) {
        put(out, static_cast<std::int32_t>(y));
        put(out, static_cast<std::int32_t>(row));
        for (const ExrChannel& c : channels) out.append(reinterpret_cast<const char*>(c.values.data() + std::size_t{y} * width), std::size_t{width} * 4);
    }
    return out;
}

std::vector<ExrChannel> exr_channels(const ReferenceImage& image) {
    std::vector<ExrChannel> out;
    const std::size_t pixels = std::size_t{image.width} * image.height;
    const auto add = [&](const std::string& prefix, std::string_view letters, const auto& value) {
        for (std::size_t c = 0; c < 3; ++c) {
            ExrChannel channel{prefix + letters[c], std::vector<float>(pixels)};
            for (std::size_t i = 0; i < pixels; ++i) channel.values[i] = value(i)[c];
            out.push_back(std::move(channel));
        }
    };
    add("", "RGB", [&](std::size_t i) { return image.total(i); });
    const auto layer = [&](const std::string& name, std::string_view letters, const std::vector<ReferenceImage::Rgb>& values) {
        add(name + ".", letters, [&](std::size_t i) { return values[i]; });
    };
    layer("emission", "RGB", image.emission);
    layer("direct_diffuse", "RGB", image.direct_diffuse);
    layer("indirect_diffuse", "RGB", image.indirect_diffuse);
    layer("direct_specular", "RGB", image.direct_specular);
    layer("indirect_specular", "RGB", image.indirect_specular);
    layer("analytic_diffuse", "RGB", image.analytic_diffuse);
    layer("analytic_specular", "RGB", image.analytic_specular);
    layer("albedo", "RGB", image.albedo);
    layer("normal", "XYZ", image.normal);
    out.push_back({"depth.Z", image.depth});
    out.push_back({"error.Y", image.error});
    return out;
}

}  // namespace aether::radiance
