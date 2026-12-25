#pragma once

#include <deque>

#include "aether/terrain/terrain.h"
#include "shapes.h"

namespace aether::terrain {

constexpr int kBlock = 16;  // samples a side
constexpr std::size_t kCells = std::size_t{kBlock} * kBlock * kBlock;

struct Block {
    std::array<float, kCells> d;
    std::array<std::uint8_t, kCells> m;
};
using BlockPtr = std::shared_ptr<const Block>;  // none: all air

// A range of samples, the last one with it.
struct Range {
    int lo[3]{0, 0, 0}, hi[3]{-1, -1, -1};
    bool empty() const { return lo[0] > hi[0] || lo[1] > hi[1] || lo[2] > hi[2]; }
    Range with(const Range& o) const {
        Range out;
        for (int a = 0; a < 3; ++a) out.lo[a] = std::max(lo[a], o.lo[a]), out.hi[a] = std::min(hi[a], o.hi[a]);
        return out;
    }
    std::uint64_t count() const {
        return empty() ? 0 : static_cast<std::uint64_t>(hi[0] - lo[0] + 1) * static_cast<std::uint64_t>(hi[1] - lo[1] + 1) * static_cast<std::uint64_t>(hi[2] - lo[2] + 1);
    }
};

// What a step of the list changed: the blocks as they were before the stroke.
struct Step {
    std::size_t before = 0;  // strokes before it
    std::vector<std::pair<std::uint32_t, BlockPtr>> old;
};

struct Field::Impl {
    Settings settings;
    std::vector<Material> materials;
    int samples[3]{}, blocks[3]{};
    float far = 2;  // distances are kept between -far and far
    std::vector<BlockPtr> cells;
    std::vector<Stroke> strokes;
    std::vector<Range> ranges;  // of each stroke: the samples it may change
    std::deque<Step> history;

    Vec3 position(int x, int y, int z) const {
        return {settings.min.x + static_cast<float>(x) * settings.cell, settings.min.y + static_cast<float>(y) * settings.cell,
                settings.min.z + static_cast<float>(z) * settings.cell};
    }
    std::uint32_t block_index(int x, int y, int z) const { return static_cast<std::uint32_t>(x + blocks[0] * (y + blocks[1] * z)); }
    static std::size_t within(int x, int y, int z) {
        return static_cast<std::size_t>((x % kBlock) + kBlock * ((y % kBlock) + kBlock * (z % kBlock)));
    }
    bool inside(int x, int y, int z) const { return x >= 0 && y >= 0 && z >= 0 && x < samples[0] && y < samples[1] && z < samples[2]; }
    float d(int x, int y, int z) const {
        if (!inside(x, y, z)) return far;
        const Block* b = cells[block_index(x / kBlock, y / kBlock, z / kBlock)].get();
        return b ? b->d[within(x, y, z)] : far;
    }
    std::uint8_t m(int x, int y, int z) const {
        if (!inside(x, y, z)) return 0;
        const Block* b = cells[block_index(x / kBlock, y / kBlock, z / kBlock)].get();
        return b ? b->m[within(x, y, z)] : 0;
    }
};

}  // namespace aether::terrain
