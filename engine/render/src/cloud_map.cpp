#include "cloud_map.h"

#include <algorithm>
#include <cmath>
#include <numeric>
#include <vector>

namespace aether::render {
namespace {
// `hash` of common.slang and `gradients` of cloud_noise.slang, in the plane z = 0.55.
std::uint32_t hashed(std::uint32_t v) {
    v = v * 747796405u + 2891336453u;
    v = (v >> ((v >> 28) + 4) ^ v) * 277803737u;
    return v >> 22 ^ v;
}
float gradients(float u, float v, int period, std::uint32_t seed) {
    const float q[3] = {u * static_cast<float>(period), v * static_cast<float>(period), 0.55f * static_cast<float>(period)};
    int i[3];
    float f[3], w[3];
    for (int k = 0; k < 3; ++k) {
        i[k] = static_cast<int>(std::floor(q[k]));
        f[k] = q[k] - static_cast<float>(i[k]);
        w[k] = f[k] * f[k] * f[k] * (f[k] * (f[k] * 6 - 15) + 10);
    }
    float sum = 0;
    for (int n = 0; n < 8; ++n) {
        std::uint32_t c[3];
        float to[3], share = 1;
        for (int k = 0; k < 3; ++k) {
            const int o = n >> k & 1;
            c[k] = static_cast<std::uint32_t>(((i[k] + o) % period + period) % period);
            to[k] = f[k] - static_cast<float>(o);
            share *= o != 0 ? w[k] : 1 - w[k];
        }
        const std::uint32_t h = hashed(c[0] + hashed(c[1] + hashed(c[2] + hashed(seed))));
        const float g[3] = {static_cast<float>(h & 1023) / 511.5f - 1, static_cast<float>(h >> 10 & 1023) / 511.5f - 1, static_cast<float>(h >> 20 & 1023) / 511.5f - 1};
        sum += (g[0] * to[0] + g[1] * to[1] + g[2] * to[2]) * share;
    }
    return sum;
}
std::shared_ptr<const assets::Model> make() {
    constexpr std::uint32_t kSide = 512, kCount = kSide * kSide;
    std::vector<float> noise(kCount);
    for (std::uint32_t y = 0; y < kSide; ++y)
        for (std::uint32_t x = 0; x < kSide; ++x) {
            const float u = (static_cast<float>(x) + 0.5f) / kSide, v = (static_cast<float>(y) + 0.5f) / kSide;
            // Ten of the largest shapes across: the map is ten patch widths wide. The smaller ones only fray their edges: with the
            // weights of the sky's map the shade on a board looked like that of leaves.
            noise[y * kSide + x] = gradients(u, v, 10, 51) + 0.35f * gradients(u, v, 22, 52) + 0.12f * gradients(u, v, 46, 53);
        }
    std::vector<std::uint32_t> order(kCount);
    std::iota(order.begin(), order.end(), 0u);
    std::ranges::stable_sort(order, {}, [&](std::uint32_t i) { return noise[i]; });
    assets::Mip mip{.width = kSide, .height = kSide};
    mip.bytes.resize(std::size_t{kCount} * 4);
    for (std::uint32_t rank = 0; rank < kCount; ++rank)
        std::fill_n(&mip.bytes[std::size_t{order[rank]} * 4], 4, static_cast<std::uint8_t>(rank / (kCount / 256)));
    auto model = std::make_shared<assets::Model>();
    model->textures.push_back({.name = "cloud shadows", .usage = assets::TextureUsage::data, .mips = {std::move(mip)}, .content_hash = "cloud shadows 2"});
    return model;
}
}  // namespace

std::shared_ptr<const assets::Model> cloud_map() {
    static const std::shared_ptr<const assets::Model> made = make();
    return made;
}

}
