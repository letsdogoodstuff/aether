#pragma once

// Params of shaders/radiance/reference/path_trace.slang. create() compares it with the shader's reflection, and
// tests/shader/blocks_test.cpp without a GPU.

#include <array>
#include <cstdint>

#include "aether/radiance/rt_scene.h"
#include "aether/rhi/shader.h"

namespace aether::radiance::reference {

struct Block {
    RtSceneView scene;
    std::array<float, 4> eye{}, forward{}, right{}, up{};
    std::array<std::uint32_t, 2> size{};
    std::uint32_t first_row = 0, sampling = 0;
    std::uint32_t first_sample = 0, samples = 0, first_bounce = 0, last_bounce = 0;
    std::uint32_t seed = 0, model = 0, roulette_from = 0;
    float clamp_indirect = 0;
    rhi::Descriptor brdf_table{}, clamped{}, sums{};
    std::uint64_t pad = 0;
};
static_assert(sizeof(Block) == 304);

#define F(member) AETHER_HOST_FIELD(Block, member)
inline Result<void> check_layout(const rhi::ShaderProgram& program) {
    const rhi::ShaderBinding* block = program.binding("params");
    if (block == nullptr) return fail(ErrorCode::internal, "shader " + program.name + " has no block params");
    return rhi::check_block(*block, sizeof(Block), {F(scene), F(eye), F(forward), F(right), F(up), F(size), F(first_row), F(sampling), F(first_sample), F(samples), F(first_bounce), F(last_bounce),
                                                    F(seed), F(model), F(roulette_from), F(clamp_indirect), F(brdf_table), F(clamped), F(sums)});
}
#undef F

}  // namespace aether::radiance::reference
