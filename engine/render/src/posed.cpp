#include "posed.h"

#include <algorithm>
#include <cstring>

#include "aether/radiance/rt_scene.h"
#include "aether/shader/package.h"
#include "blocks.h"
#include "vec.h"

namespace aether::render {

using namespace rhi;

namespace {
constexpr std::uint32_t kGroup = 64, kVertexWords = 10, kSkinWords = 4, kSmallest = 1u << 16;
constexpr Use kReaders = Use::vertex_read | Use::compute_read | Use::accel_input;

std::uint32_t vertices_of(const Mesh& mesh) { return static_cast<std::uint32_t>(mesh.data().positions.size()); }
std::uint32_t fixed_words(const Mesh& mesh) { return static_cast<std::uint32_t>(mesh.data().indices.size()) + vertices_of(mesh) * kSkinWords; }
}  // namespace

Result<Posed> Posed::create(Device& device, const std::filesystem::path& shaders) {
    Posed out(device);
    auto program = shader::load_package(shaders / "skin.shader");
    if (!program) return fail(std::move(program.error()));
    for (const ShaderBinding& binding : program->bindings)
        if (auto same = blocks::Skin::check(binding); !same) return fail(std::move(same.error()));
    auto pipeline = device.create_compute_pipeline(*program, {.entry = "skin", .label = "skin"});
    if (!pipeline) return fail(std::move(pipeline.error()));
    out.pipeline_ = std::move(*pipeline);
    // Something to bind while there is no figure.
    auto buffer = device.create_buffer({.size = 256, .category = MemoryCategory::geometry, .element_size = 4, .label = "posed vertices"});
    if (!buffer) return fail(std::move(buffer.error()));
    auto descriptor = device.buffer_descriptor(*buffer);
    if (!descriptor) return fail(std::move(descriptor.error()));
    out.buffer_ = std::move(*buffer);
    out.descriptor_ = *descriptor;
    return out;
}

Result<Owned<BufferHandle>> Posed::upload(std::string label, std::span<const std::byte> data) {
    auto buffer = device_->create_buffer({.size = std::max<std::uint64_t>(data.size(), 256), .memory = MemoryType::upload, .category = MemoryCategory::geometry, .label = std::move(label)});
    if (!buffer) return buffer;
    auto mapped = device_->map(*buffer);
    if (!mapped) return fail(std::move(mapped.error()));
    std::memcpy(mapped->data(), data.data(), data.size());
    return buffer;
}

void Posed::forget() {
    capacity_ = end_ = 0;
    free_.clear();
    fixed_.clear();
    placed_.clear();
}

Posed::Part Posed::part(EntityId entity) const {
    const auto at = placed_.find(entity);
    if (at == placed_.end()) return {};
    return {.first = at->second.first, .vertices = at->second.vertices, .indices = fixed_.at(at->second.mesh).first};
}

std::optional<std::uint32_t> Posed::take(std::uint32_t words) {
    if (const auto at = free_.lower_bound(words); at != free_.end()) {
        const auto [size, first] = *at;
        free_.erase(at);
        if (size > words) free_.emplace(size - words, first + words);
        return first;
    }
    if (words > capacity_ - end_) return std::nullopt;
    const std::uint32_t first = end_;
    end_ += words;
    return first;
}
void Posed::give(std::uint32_t first, std::uint32_t words) { free_.emplace(words, first); }

// Gives every part its place and takes away those that are gone. False if there is no room.
bool Posed::place(const RenderScene& scene) {
    for (auto& [id, f] : fixed_) f.used = false;
    for (auto& [id, p] : placed_) p.used = false;
    for (const RenderFigure& figure : scene.figures)
        for (const RenderFigure::Part& part : figure.parts) {
            const std::uint64_t mesh = scene.meshes[part.mesh]->id();
            if (const auto at = fixed_.find(mesh); at != fixed_.end()) at->second.used = true;
            if (const auto at = placed_.find(part.entity); at != placed_.end()) at->second.used = at->second.mesh == mesh;
        }
    std::erase_if(placed_, [&](const auto& p) {
        if (!p.second.used) give(p.second.first, p.second.vertices * kVertexWords);
        return !p.second.used;
    });
    std::erase_if(fixed_, [&](const auto& f) {
        if (!f.second.used) give(f.second.first, f.second.words);
        return !f.second.used;
    });
    for (const RenderFigure& figure : scene.figures)
        for (const RenderFigure::Part& part : figure.parts) {
            const Mesh& mesh = *scene.meshes[part.mesh];
            const std::uint32_t vertices = vertices_of(mesh);
            if (!fixed_.contains(mesh.id())) {
                const auto first = take(fixed_words(mesh));
                if (!first) return false;
                fixed_.emplace(mesh.id(), Fixed{.first = *first, .words = fixed_words(mesh), .skin = *first + static_cast<std::uint32_t>(mesh.data().indices.size())});
            }
            if (!placed_.contains(part.entity)) {
                const auto first = take(vertices * kVertexWords);
                if (!first) return false;
                placed_.emplace(part.entity, Placed{.mesh = mesh.id(), .first = *first, .vertices = vertices});
            }
        }
    return true;
}

Result<void> Posed::prepare(CommandList& list, const RenderScene& scene, const RenderScene* was, const Source& source) {
    moving_ = false;
    counts_ = {};
    if (scene.figures.empty() && placed_.empty()) return {};
    if (!place(scene)) {
        // All in a new buffer, with room for half as much again. The GPU keeps the old one while pictures still use it.
        std::uint64_t words = 0;
        std::unordered_map<std::uint64_t, bool> counted;
        for (const RenderFigure& figure : scene.figures)
            for (const RenderFigure::Part& part : figure.parts) {
                const Mesh& mesh = *scene.meshes[part.mesh];
                words += std::uint64_t{vertices_of(mesh)} * kVertexWords;
                if (counted.emplace(mesh.id(), true).second) words += fixed_words(mesh);
            }
        const std::uint64_t capacity = std::max<std::uint64_t>(words + words / 2, kSmallest);
        if (capacity > 0x3FFFFFFFu) return fail(ErrorCode::limit_exceeded, "the scene has more skinned vertices than fit in one buffer");
        auto buffer = device_->create_buffer({.size = capacity * 4, .category = MemoryCategory::geometry, .element_size = 4, .label = "posed vertices"});
        if (!buffer) return fail(std::move(buffer.error()));
        auto descriptor = device_->buffer_descriptor(*buffer);
        if (!descriptor) return fail(std::move(descriptor.error()));
        buffer_ = std::move(*buffer);
        descriptor_ = *descriptor;
        capacity_ = static_cast<std::uint32_t>(capacity);
        end_ = 0;
        free_.clear();
        fixed_.clear();
        placed_.clear();
        ++layout_;
        if (!place(scene)) return fail(ErrorCode::internal, "skinned vertices do not fit where they were counted to");
    }

    std::vector<gpu::SkinJob> jobs;
    std::vector<gpu::uint2> groups;
    std::vector<gpu::float4> matrices;
    std::vector<const Mesh*> fresh;
    const auto add = [&](const std::vector<Mat4>& joints) {
        const auto first = static_cast<std::uint32_t>(matrices.size() / 3);
        for (const Mat4& m : joints)
            for (std::size_t r = 0; r < 3; ++r) matrices.push_back(row(m, r));
        return first;
    };
    for (const RenderFigure& figure : scene.figures) {
        const std::vector<Mat4> earlier = was != nullptr ? joints_before(figure, scene, was) : std::vector<Mat4>();
        const std::vector<Mat4>& before = was != nullptr ? earlier : figure.previous_joints;
        const bool still = before == figure.joints;
        moving_ |= !still;
        std::optional<std::pair<std::uint32_t, std::uint32_t>> at;  // of its matrices, now and before
        for (const RenderFigure::Part& part : figure.parts) {
            const Mesh& mesh = *scene.meshes[part.mesh];
            Fixed& fixed = fixed_.at(mesh.id());
            if (fixed.fresh) fresh.push_back(&mesh);
            fixed.fresh = false;
            Placed& placed = placed_.at(part.entity);
            if (placed.pose == figure.pose && placed.still && still) continue;
            placed.pose = figure.pose;
            placed.still = still;
            if (!at) {
                const std::uint32_t now = add(figure.joints);
                at = {now, still ? now : add(before)};
            }
            const auto job = static_cast<std::uint32_t>(jobs.size());
            jobs.push_back({.source = source.first_vertex(mesh.id()), .skin = fixed.skin, .target = placed.first, .count = placed.vertices,
                            .joints = at->first + part.first_joint, .before = at->second + part.first_joint, .hidden = part.visible ? 0u : 1u});
            for (std::uint32_t v = 0; v < placed.vertices; v += kGroup) groups.push_back({job, v});
            ++counts_.parts;
            counts_.vertices += placed.vertices;
        }
    }
    if (jobs.empty()) return {};

    const auto pass = list.pass("skinning");
    if (!fresh.empty()) {
        list.barrier(kReaders | Use::compute_write, Use::copy_write);
        for (const Mesh* mesh : fresh) {
            const Fixed& fixed = fixed_.at(mesh->id());
            list.update_buffer(buffer_, std::uint64_t{fixed.first} * 4, std::as_bytes(std::span(mesh->data().indices)));
            static_assert(sizeof(SkinVertex) == kSkinWords * 4);
            list.update_buffer(buffer_, std::uint64_t{fixed.skin} * 4, std::as_bytes(std::span(mesh->data().skin)));
        }
        list.barrier(Use::copy_write, Use::compute_write | kReaders);
    }
    auto group_buffer = upload("skinning groups", std::as_bytes(std::span(groups)));
    if (!group_buffer) return fail(std::move(group_buffer.error()));
    auto job_buffer = upload("skinning jobs", std::as_bytes(std::span(jobs)));
    if (!job_buffer) return fail(std::move(job_buffer.error()));
    auto matrix_buffer = upload("joints", std::as_bytes(std::span(matrices)));
    if (!matrix_buffer) return fail(std::move(matrix_buffer.error()));
    blocks::Skin block{.positions = source.positions, .attributes = source.attributes, .posed = descriptor_, .group_count = static_cast<std::uint32_t>(groups.size())};
    for (const auto& [buffer, out] : {std::pair{group_buffer->get(), &block.groups}, {job_buffer->get(), &block.jobs}, {matrix_buffer->get(), &block.matrices}}) {
        auto descriptor = device_->buffer_descriptor(buffer);
        if (!descriptor) return fail(std::move(descriptor.error()));
        *out = *descriptor;
    }
    list.barrier(kReaders, Use::compute_write);
    list.bind_pipeline(pipeline_);
    list.bind_block(0, block);
    // In rows, since a side of a dispatch has an end.
    list.dispatch(std::min(block.group_count, blocks::Skin::kRow), (block.group_count + blocks::Skin::kRow - 1) / blocks::Skin::kRow, 1);
    list.barrier(Use::compute_write, kReaders);
    return {};
}

}  // namespace aether::render
