#pragma once

// Uploads a model through AssetGpu and reads every vertex, index and texel back from the GPU.

#include <algorithm>
#include <cstring>
#include <stdexcept>
#include <string>
#include <vector>

#include "aether/asset_gpu/asset_gpu.h"

namespace test {

struct Readback {
    aether::rhi::Device& device;

    std::vector<std::byte> buffer(aether::rhi::BufferHandle from, std::uint64_t size) {
        using namespace aether::rhi;
        auto to = device.create_buffer({.size = size, .memory = MemoryType::readback, .category = MemoryCategory::staging}).value();
        auto list = device.begin_commands().value();
        list.barrier(Use::compute_read, Use::copy_read);
        list.copy_buffer(from, 0, to.get(), 0, size);
        finish(std::move(list));
        const auto mapped = device.map(to.get()).value();
        return {mapped.begin(), mapped.begin() + static_cast<std::ptrdiff_t>(size)};
    }

    // Tightly packed rows of one mip.
    std::vector<std::byte> texture(const aether::asset_gpu::Texture& t, std::uint32_t mip) {
        using namespace aether::rhi;
        const std::uint32_t width = std::max(1u, t.width >> mip), height = std::max(1u, t.height >> mip);
        const std::uint32_t pitch = copy_row_pitch(t.format, width), row = row_bytes(t.format, width), rows = row_count(t.format, height);
        auto to = device.create_buffer({.size = std::uint64_t{pitch} * rows, .memory = MemoryType::readback, .category = MemoryCategory::staging}).value();
        auto list = device.begin_commands().value();
        list.barrier(t.handle, aether::asset_gpu::kTextureUses, Use::copy_read, mip, 1);
        list.copy_texture_to_buffer(t.handle, mip, 0, to.get(), 0);
        list.barrier(t.handle, Use::copy_read, aether::asset_gpu::kTextureUses, mip, 1);
        finish(std::move(list));
        const auto mapped = device.map(to.get()).value();
        std::vector<std::byte> out(std::size_t{row} * rows);
        for (std::uint32_t y = 0; y < rows; ++y) std::memcpy(&out[std::size_t{y} * row], &mapped[std::size_t{y} * pitch], row);
        return out;
    }

    void finish(aether::rhi::CommandList list) {
        const auto sent = device.submit(std::move(list));
        if (!sent) throw std::runtime_error(sent.error().front().message);
        if (auto done = device.wait(*sent); !done) throw std::runtime_error(done.error().front().message);
    }

    // What differs between the GPU's copy and the cooked model; empty when nothing does. `texels`
    // counts the mips compared.
    std::string differences(const aether::asset_gpu::Model& gpu, const aether::assets::Model& model, std::size_t* vertices = nullptr,
                            std::size_t* mips = nullptr) {
        if (gpu.placeholder || gpu.meshes.size() != model.meshes.size() || gpu.textures.size() != model.textures.size()) return "shape";
        for (std::size_t i = 0; i < model.meshes.size(); ++i) {
            const auto& m = model.meshes[i];
            const auto positions = buffer(gpu.meshes[i].positions, m.positions.size() * 12);
            if (std::memcmp(positions.data(), m.positions.data(), positions.size()) != 0) return "positions of " + m.name;
            const auto attributes = buffer(gpu.meshes[i].attributes, m.positions.size() * 36);
            for (std::size_t v = 0; v < m.positions.size(); ++v) {
                float got[9];
                std::memcpy(got, &attributes[v * 36], sizeof(got));
                const auto uv = v < m.uv0.size() ? m.uv0[v] : aether::assets::Vec2{};
                if (std::memcmp(got, &m.normals[v], 12) != 0 || got[3] != uv.x || got[4] != uv.y ||
                    std::memcmp(&got[5], m.tangents[v].data(), 16) != 0) {
                    return "attributes of " + m.name;
                }
            }
            const auto indices = buffer(gpu.meshes[i].indices, m.indices.size() * 4);
            if (std::memcmp(indices.data(), m.indices.data(), indices.size()) != 0) return "indices of " + m.name;
            if (vertices) *vertices += m.positions.size();
        }
        for (std::size_t i = 0; i < model.textures.size(); ++i) {
            const auto& t = model.textures[i];
            for (std::uint32_t mip = 0; mip < t.mips.size(); ++mip) {
                const auto got = texture(gpu.textures[i], mip);
                if (got.size() != t.mips[mip].bytes.size() || std::memcmp(got.data(), t.mips[mip].bytes.data(), got.size()) != 0) {
                    return "mip " + std::to_string(mip) + " of " + t.name;
                }
                if (mips) ++*mips;
            }
        }
        return {};
    }
};

// Calls update() frame by frame until nothing is loading. Returns the frames, or 0 on an error.
inline std::uint32_t upload(aether::asset_gpu::AssetGpu& gpu, const aether::assets::AssetDatabase& db, aether::rhi::Device& device,
                            std::span<const aether::assets::AssetHandle> wanted, std::uint64_t* most_in_a_frame = nullptr) {
    Readback queue{device};
    for (std::uint32_t frame = 1; frame < 100'000; ++frame) {
        auto list = device.begin_commands().value();
        if (!gpu.update(list, aether::asset_gpu::resolve(db, wanted))) return 0;
        queue.finish(std::move(list));
        if (most_in_a_frame) *most_in_a_frame = std::max(*most_in_a_frame, gpu.stats().uploaded_bytes);
        if (gpu.stats().loading_models == 0) return frame;
    }
    return 0;
}

}  // namespace test
