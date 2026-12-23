// Pictures: against stored ones, shadow maps against rays, and the files they are written to.
#include <zlib.h>

#include <cmath>
#include <cstring>

#include "gpu.h"

using namespace test;

namespace {
render::Pixels shown(const render::Image& image) { return {image.width, image.height, image.bytes}; }
render::RenderResult picture(void (*build)(Stage&), const render::RenderCamera& camera, render::Shadows shadows, std::optional<float> ev100) {
    Stage s;
    build(s);
    return draw(s.extract(), camera, {Buffer::final}, [&](auto& q) { q.width = 480; q.height = 270; q.frames = 64; q.ev100 = ev100; q.settings.shadows = shadows; });
}
}  // namespace

TEST_CASE("pictures stay as they were") {
    // Maps need no ray tracing, so these hold on every GPU.
    check_reference(shown(picture(&shapes_outdoors, look({5, 3.2f, 9}, {0, 0.9f, 0}, 38), render::Shadows::maps, {}).images[0]), "shapes", 1.0, 0.002);
    check_reference(shown(picture(&benchmark_outdoors, look({0.6f, 1.7f, 7.2f}, {0, 0.9f, 0}, 45), render::Shadows::maps, 14.0f).images[0]), "outdoors", 1.0, 0.002);
    check_reference(shown(picture(&room_at_night, look({0.4f, 1.6f, 5.6f}, {0, 1.1f, -0.5f}, 48), render::Shadows::maps, {}).images[0]), "room", 1.0, 0.004);
}

TEST_CASE("shadow maps come close to rays") {
    if (!device().has(rhi::Capability::ray_query)) return;
    const auto compare = [](void (*build)(Stage&), const render::RenderCamera& camera, float ev100) {
        const auto maps = picture(build, camera, render::Shadows::maps, ev100), rays = picture(build, camera, render::Shadows::rays, ev100);
        CHECK(maps.shadows == render::Shadows::maps);
        CHECK(rays.shadows == render::Shadows::rays);
        std::size_t over = 0;
        for (std::size_t i = 0; i < maps.images[0].bytes.size(); ++i) over += std::abs(int{maps.images[0].bytes[i]} - int{rays.images[0].bytes[i]}) > 12;
        return static_cast<double>(over) / static_cast<double>(maps.images[0].bytes.size());
    };
    CHECK(compare(&benchmark_outdoors, look({0.6f, 1.7f, 7.2f}, {0, 0.9f, 0}, 45), 14) < 0.005);
    CHECK(compare(&room_at_night, look({0.4f, 1.6f, 5.6f}, {0, 1.1f, -0.5f}, 48), 3) < 0.01);
}

TEST_CASE("the same request gives the same picture") {
    Stage s;
    room_at_night(s);
    const auto scene = s.extract();
    const auto one = [&] { return draw(scene, look({0.4f, 1.6f, 5.6f}, {0, 1.1f, -0.5f}, 48), {Buffer::final, Buffer::hdr}, [](auto& q) { q.frames = 8; q.ev100 = {}; }); };
    const auto a = one(), b = one();
    CHECK(a.images[0].bytes == b.images[0].bytes);
    CHECK(a.images[1].values == b.images[1].values);
}

TEST_CASE("PNG and EXR files hold the values") {
    render::Pixels image{37, 19, {}};
    for (std::uint32_t i = 0; i < 37 * 19 * 4; ++i) image.rgba.push_back(i % 4 == 3 ? 255 : static_cast<std::uint8_t>(i * 7919 >> 3));
    CHECK(decode_png(render::encode_png(37, 19, image.rgba)).rgba == image.rgba);

    // Read back the way the format is defined: scan-line blocks of 16 rows, channels in alphabetical order.
    for (const std::uint32_t channels : {1u, 3u}) {
        render::Image e{.buffer = channels == 1 ? Buffer::depth : Buffer::hdr, .width = 37, .height = 19, .channels = channels};
        for (std::uint32_t i = 0; i < 37 * 19 * channels; ++i) e.values.push_back(std::ldexp(static_cast<float>(i % 101) + 0.1f, static_cast<int>(i % 30) - 15));
        const std::string file = render::encode_exr(e);
        const auto word = [&](std::size_t at) { std::uint32_t v; std::memcpy(&v, file.data() + at, 4); return v; };
        REQUIRE(word(0) == 20000630);
        std::size_t header = 8;
        while (file[header] != 0) {
            header += std::strlen(file.data() + header) + 1;
            header += std::strlen(file.data() + header) + 1;
            header += 4 + word(header);
        }
        ++header;
        for (std::uint32_t block = 0; block < 2; ++block) {
            const std::size_t at = word(header + std::size_t{block} * 8), rows = block == 0 ? 16 : 3, size = 37 * rows * channels * 4;
            REQUIRE(word(at) == block * 16);
            std::vector<std::uint8_t> split(size), raw(size);
            uLongf length = static_cast<uLongf>(size);
            REQUIRE(uncompress(split.data(), &length, reinterpret_cast<const Bytef*>(file.data() + at + 8), word(at + 4)) == Z_OK);
            for (std::size_t i = 1; i < size; ++i) split[i] = static_cast<std::uint8_t>(split[i] + split[i - 1] - 128);
            for (std::size_t i = 0; i < size; ++i) raw[i] = split[i % 2 == 0 ? i / 2 : (size + 1) / 2 + i / 2];
            bool same = true;
            for (std::size_t y = 0; y < rows; ++y)
                for (std::size_t c = 0; c < channels; ++c)
                    for (std::size_t x = 0; x < 37; ++x) {
                        float v;
                        std::memcpy(&v, &raw[((y * channels + c) * 37 + x) * 4], 4);
                        same = same && v == e.values[((block * 16 + y) * 37 + x) * channels + (channels - 1 - c)];
                    }
            CHECK(same);
        }
    }
}
