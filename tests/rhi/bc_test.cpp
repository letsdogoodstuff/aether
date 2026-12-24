// Block-compressed formats: random blocks sampled on the GPU against a CPU decode.
#include <bit>
#include <cmath>
#include <random>

#include <bc7decomp.h>
#include <rgbcx.h>

#include "gpu.h"

using namespace test;
using aether::ErrorCode;
using F = rhi::Format;
namespace {

using Texel = std::array<float, 4>;
using Block = std::array<std::uint8_t, 16>;  // bc1 and bc4 use the first half
struct Params { rhi::Descriptor layers, volume, sampler; std::uint64_t pad = 0; std::array<std::uint32_t, 4> size_mip; std::uint64_t output, end = 0; };

constexpr std::array kFormats{F::bc1_unorm, F::bc1_srgb, F::bc3_unorm, F::bc3_srgb, F::bc4_unorm, F::bc5_unorm, F::bc6h_ufloat, F::bc6h_float, F::bc7_unorm, F::bc7_srgb};

bool is_srgb(F f) { return f == F::bc1_srgb || f == F::bc3_srgb || f == F::bc7_srgb; }
bool is_bc6h(F f) { return f == F::bc6h_ufloat || f == F::bc6h_float; }
float encoded(float v) { return v <= 0.0031308f ? v * 12.92f : 1.055f * std::pow(v, 1 / 2.4f) - 0.055f; }

// The bc6h mode with one region and two plain 10-bit endpoints, as the Khronos Data Format Specification 1.3, chapter
// 20.2, describes it: 5 mode bits (00011), endpoints r0 g0 b0 r1 g1 b1, then 4-bit indices, the first without its top bit.
std::array<Texel, 16> decode_bc6h(const Block& block, bool is_signed) {
    std::size_t at = 0;
    const auto read = [&](int bits) {
        std::int32_t v = 0;
        for (int i = 0; i < bits; ++i, ++at) v |= (block[at / 8] >> (at % 8) & 1) << i;
        return v;
    };
    REQUIRE(read(5) == 3);
    std::array<std::array<std::int32_t, 3>, 2> ends;
    for (auto& end : ends)
        for (std::int32_t& v : end) {
            v = read(10);
            if (is_signed) {
                if (v >= 512) v -= 1024;
                const std::int32_t size = std::abs(v), wide = size == 0 ? 0 : size >= 511 ? 0x7FFF : ((size << 15) + 0x4000) >> 9;
                v = v < 0 ? -wide : wide;
            } else {
                v = v == 0 ? 0 : v == 1023 ? 0xFFFF : ((v << 16) + 0x8000) >> 10;
            }
        }
    constexpr std::array weights{0, 4, 9, 13, 17, 21, 26, 30, 34, 38, 43, 47, 51, 55, 60, 64};
    std::array<Texel, 16> out;
    for (std::size_t i = 0; i < 16; ++i) {
        const std::int32_t w = weights[static_cast<std::size_t>(read(i == 0 ? 3 : 4))];
        out[i][3] = 1;
        for (std::size_t c = 0; c < 3; ++c) {
            const std::int32_t v = (ends[0][c] * (64 - w) + ends[1][c] * w + 32) >> 6;
            const std::int32_t half = !is_signed ? v * 31 >> 6 : v < 0 ? (-v * 31 >> 5) | 0x8000 : v * 31 >> 5;
            out[i][c] = static_cast<float>(std::bit_cast<_Float16>(static_cast<std::uint16_t>(half)));
        }
    }
    return out;
}

// The alpha of bc3 and each channel of bc4 and bc5, as sections 19.5.8, 19.5.9 and 19.5.11 of the D3D11.3 functional specification have
// it. The CPU decoder rounds these down to 8 bits, which is as much as a GPU may be off with bc3, and far more than with the others.
std::array<float, 16> decode_single(const std::uint8_t* block) {
    const float a = static_cast<float>(block[0]) / 255, b = static_cast<float>(block[1]) / 255;
    std::array<float, 8> values{a, b, 0, 0, 0, 0, 0, 1};
    const int between = block[0] > block[1] ? 6 : 4;
    for (int i = 1; i <= between; ++i) values[static_cast<std::size_t>(i) + 1] = (static_cast<float>(between + 1 - i) * a + static_cast<float>(i) * b) / static_cast<float>(between + 1);
    std::uint64_t indices = 0;
    for (std::size_t i = 0; i < 6; ++i) indices |= std::uint64_t{block[2 + i]} << (8 * i);
    std::array<float, 16> out;
    for (std::size_t i = 0; i < 16; ++i) out[i] = values[indices >> (3 * i) & 7];
    return out;
}

// sRGB formats: the values before the conversion to linear.
std::array<Texel, 16> decode(F format, const Block& block) {
    if (is_bc6h(format)) return decode_bc6h(block, format == F::bc6h_float);
    std::array<std::uint8_t, 64> rgba{};
    for (std::size_t i = 3; i < 64; i += 4) rgba[i] = 255;
    switch (format) {
        case F::bc1_unorm: case F::bc1_srgb: rgbcx::unpack_bc1(block.data(), rgba.data()); break;
        case F::bc3_unorm: case F::bc3_srgb: rgbcx::unpack_bc3(block.data(), rgba.data()); break;
        case F::bc4_unorm: rgbcx::unpack_bc4(block.data(), rgba.data()); break;
        case F::bc5_unorm: rgbcx::unpack_bc5(block.data(), rgba.data()); break;
        default: {
            std::array<bc7decomp::color_rgba, 16> texels;
            REQUIRE(bc7decomp::unpack_bc7(block.data(), texels.data()));
            std::memcpy(rgba.data(), texels.data(), rgba.size());
        }
    }
    std::array<Texel, 16> out;
    for (std::size_t i = 0; i < 64; ++i) out[i / 4][i % 4] = static_cast<float>(rgba[i]) / 255;
    const auto single = [&](std::size_t at, std::size_t channel) {
        const std::array<float, 16> values = decode_single(block.data() + at);
        for (std::size_t i = 0; i < 16; ++i) out[i][channel] = values[i];
    };
    if (format == F::bc3_unorm || format == F::bc3_srgb) single(0, 3);
    if (format == F::bc4_unorm || format == F::bc5_unorm) single(0, 0);
    if (format == F::bc5_unorm) single(8, 1);
    return out;
}

// What a GPU may differ by: bc6h and bc7 are exact, the others may interpolate with other weights. The bound is that of
// the D3D11.3 functional specification, 19.5.2: 0.03 * |endpoint 0 - endpoint 1|, and 1/255 for bc1 and bc3 or 1/65535 for bc4 and bc5.
// The conversion from sRGB to linear may be off by half a step of the 8-bit sRGB value (3.2.3.7).
Texel tolerance(F format, const Block& block) {
    constexpr float exact = 1e-6f, step = 1 / 255.0f;
    const auto of = [](float a, float b, float least = step) { return least + 0.03f * std::abs(a - b); };
    const auto bytes = [&](std::size_t at, float least) { return of(static_cast<float>(block[at]) / 255, static_cast<float>(block[at + 1]) / 255, least); };
    const float conversion = is_srgb(format) ? step / 2 : 0;
    const auto colors = [&](std::size_t at, float alpha) {
        const unsigned a = block[at] + 256u * block[at + 1], b = block[at + 2] + 256u * block[at + 3];
        const auto part = [](unsigned v, int shift, unsigned max) { return static_cast<float>(v >> shift & max) / static_cast<float>(max); };
        const auto channel = [&](int shift, unsigned max) { return of(part(a, shift, max), part(b, shift, max)) + conversion; };
        return Texel{channel(11, 31), channel(5, 63), channel(0, 31), alpha};
    };
    switch (format) {
        case F::bc1_unorm: case F::bc1_srgb: return colors(0, exact);
        case F::bc3_unorm: case F::bc3_srgb: return colors(8, bytes(0, step));
        case F::bc4_unorm: return {bytes(0, 1 / 65535.0f), exact, exact, exact};
        case F::bc5_unorm: return {bytes(0, 1 / 65535.0f), bytes(8, 1 / 65535.0f), exact, exact};
        case F::bc7_unorm: case F::bc7_srgb: return {exact + conversion, exact + conversion, exact + conversion, exact};
        default: return {};
    }
}

// Any bits are a valid block, except that the CPU decoder of bc3 needs the first colour to be the larger one, bc7 needs
// a mode, and only one mode of bc6h can be decoded here.
Block random_block(F format, std::mt19937& random) {
    Block b;
    for (std::uint8_t& v : b) v = static_cast<std::uint8_t>(random());
    if (format == F::bc3_unorm || format == F::bc3_srgb) {
        if (std::pair(b[9], b[8]) < std::pair(b[11], b[10])) std::swap(b[9], b[11]), std::swap(b[8], b[10]);
        if (b[9] == b[11] && b[8] == b[10]) b[8] ^= 1, b[10] &= 0xFE, b[8] |= 1;
    }
    if (format == F::bc7_unorm || format == F::bc7_srgb) {
        const unsigned mode = random() % 8;  // the mode is the number of zeros below the lowest set bit
        b[0] = static_cast<std::uint8_t>((b[0] | 1) << mode);
    }
    if (is_bc6h(format)) b[0] = static_cast<std::uint8_t>((b[0] & 0xE0) | 3);
    return b;
}

std::uint32_t mip_size(std::uint32_t size, std::uint32_t mip) { return std::max(1u, size >> mip); }

// Uploads random blocks to every mip and slice, copies the texture, and compares what a shader samples from the copy with
// the CPU, and what a readback returns with the upload.
void check(const rhi::TextureDesc& desc) {
    CAPTURE(desc.label);
    const bool volume = desc.kind == rhi::TextureKind::d3;
    const std::uint32_t block_size = rhi::row_bytes(desc.format, 1);
    const auto slices = [&](std::uint32_t mip) { return volume ? mip_size(desc.depth_or_layers, mip) : desc.depth_or_layers; };
    std::mt19937 random(7);
    std::vector<std::vector<Block>> blocks(desc.mips);
    std::vector<std::vector<std::vector<std::byte>>> bytes(desc.mips);
    const Texture a = texture(desc), b = texture(desc);
    run([&](rhi::CommandList& c) {
        c.barrier(a, Use::none, Use::copy_write);
        c.barrier(b, Use::none, Use::copy_write);
        for (std::uint32_t mip = 0; mip < desc.mips; ++mip)
            for (std::uint32_t slice = 0; slice < slices(mip); ++slice) {
                std::vector<std::byte>& data = bytes[mip].emplace_back();
                const std::uint32_t count = (mip_size(desc.width, mip) + 3) / 4 * ((mip_size(desc.height, mip) + 3) / 4);
                for (std::uint32_t i = 0; i < count; ++i) {
                    const Block& block = blocks[mip].emplace_back(random_block(desc.format, random));
                    const auto raw = std::as_bytes(std::span(block)).first(block_size);
                    data.insert(data.end(), raw.begin(), raw.end());
                }
                c.upload_texture(a, mip, slice, data);
            }
        c.barrier(a, Use::copy_write, Use::copy_read);
        c.copy_texture(a, b);
        c.barrier(b, Use::copy_write, Use::compute_read);
    });
    const Pipeline sample = compute_pipeline("blocks.slang", volume ? "volume" : "layers");
    const auto sampler = ok(device().create_sampler({.min_mag = rhi::Filter::nearest, .mip = rhi::Filter::nearest, .address = rhi::AddressMode::clamp}));
    const rhi::Descriptor view = ok(device().texture_descriptor(b));
    int texels = 0, wrong = 0;
    float largest = 0, over = 0;  // over: beyond what is allowed
    std::size_t over_in = 0;
    for (std::uint32_t mip = 0; mip < desc.mips; ++mip) {
        const std::uint32_t width = mip_size(desc.width, mip), height = mip_size(desc.height, mip), depth = slices(mip), across = (width + 3) / 4, down = (height + 3) / 4;
        const Buffer out = readback(std::uint64_t{width} * height * depth * sizeof(Texel));
        run([&](rhi::CommandList& c) {
            c.bind_pipeline(sample);
            c.bind_block(0, Params{.layers = view, .volume = view, .sampler = ok(device().sampler_descriptor(sampler)), .size_mip = {width, height, depth, mip}, .output = address(out)});
            c.dispatch(width, height, depth);
        });
        const auto got = mapped<Texel>(out);
        for (std::uint32_t slice = 0; slice < depth; ++slice) {
            CHECK(read_texture(b, desc, Use::compute_read, mip, slice) == bytes[mip][slice]);
            for (std::uint32_t y = 0; y < height; ++y)
                for (std::uint32_t x = 0; x < width; ++x) {
                    const Block& block = blocks[mip][(slice * down + y / 4) * across + x / 4];
                    const Texel want = decode(desc.format, block)[y % 4 * 4 + x % 4], allowed = tolerance(desc.format, block);
                    Texel texel = got[(std::size_t{slice} * height + y) * width + x];
                    bool good = true;
                    for (std::size_t i = 0; i < 4; ++i) {
                        if (is_srgb(desc.format) && i != 3) texel[i] = encoded(texel[i]);
                        const float difference = std::abs(texel[i] - want[i]);
                        largest = std::max(largest, difference);
                        good = good && difference <= allowed[i];
                        if (difference - allowed[i] > over) over = difference - allowed[i], over_in = i;
                    }
                    ++texels;
                    wrong += !good;
                }
        }
    }
    MESSAGE(desc.label, ": ", texels, " texels, largest difference ", largest * 255, " / 255");
    CHECK_MESSAGE(wrong == 0, "by up to ", over * 255, " / 255 too much, in channel ", over_in);
}

}  // namespace

TEST_CASE("every block format samples like a CPU decode, down to the smallest mip") {
    REQUIRE(device().has(rhi::Capability::bc_textures));
    for (const F format : kFormats)
        check({.kind = rhi::TextureKind::d2_array, .format = format, .width = 132, .height = 68, .depth_or_layers = 2, .mips = 8, .label = std::string(to_string(format))});
}

TEST_CASE("block formats work in volumes") {
    check({.kind = rhi::TextureKind::d3, .format = F::bc7_unorm, .width = 12, .height = 8, .depth_or_layers = 6, .mips = 4, .label = "bc7 volume"});
}

TEST_CASE("sizes of block formats count blocks") {
    CHECK(rhi::bytes_per_pixel(F::bc7_unorm) == 0);
    CHECK(rhi::row_bytes(F::bc1_unorm, 1) == 8);
    CHECK(rhi::row_bytes(F::bc7_srgb, 5) == 32);
    CHECK(rhi::row_count(F::bc5_unorm, 1) == 1);
    CHECK(rhi::row_count(F::bc5_unorm, 9) == 3);
    CHECK(rhi::row_bytes(F::rgba16_float, 5) == 40);
    CHECK(rhi::row_count(F::rgba16_float, 9) == 9);
    CHECK(rhi::copy_row_pitch(F::bc1_unorm, 132) == 512);  // 33 blocks of 8 bytes
}

TEST_CASE("block textures reject what they cannot do") {
    rhi::Device& d = device();
    const auto path = [&](rhi::TextureDesc desc) { return errors(d.create_texture(desc)).front().path; };
    CHECK(path({.format = F::bc7_unorm, .width = 6, .height = 8}) == "width");
    CHECK(path({.format = F::bc7_unorm, .width = 8, .height = 2}) == "width");
    CHECK(path({.format = F::bc1_unorm, .width = 8, .height = 8, .usage = rhi::TextureUsage::sampled | rhi::TextureUsage::storage}) == "usage");
    CHECK(path({.format = F::bc5_unorm, .width = 8, .height = 8, .usage = rhi::TextureUsage::attachment}) == "usage");

    const Texture t = texture({.format = F::bc7_unorm, .width = 8, .height = 8, .mips = 4, .label = "t"});
    const auto upload = [&](std::uint32_t mip, std::size_t size) {
        const std::vector<std::byte> data(size);
        return [&t, mip, data](rhi::CommandList& c) { c.barrier(t, Use::none, Use::copy_write); c.upload_texture(t, mip, 0, data); };
    };
    run(upload(0, 64));
    run(upload(3, 16));  // one texel, one block
    CHECK(rejected(upload(0, 256)).front().code == ErrorCode::invalid_value);  // the size as rgba8
    CHECK(rejected(upload(3, 4)).front().code == ErrorCode::invalid_value);
    const Buffer small = readback(256);
    CHECK(rejected([&](rhi::CommandList& c) { c.barrier(t, Use::none, Use::copy_read); c.copy_texture_to_buffer(t, 0, 0, small, 0); }).front().code == ErrorCode::invalid_value);
}
