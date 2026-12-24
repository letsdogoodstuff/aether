#pragma once

// The vertices of figures as their joints place them: bent once per picture on the GPU, for the picture itself, shadow maps
// and rays alike.

#include <cstdint>
#include <filesystem>
#include <functional>
#include <map>
#include <optional>
#include <span>
#include <string>
#include <unordered_map>
#include <vector>

#include "aether/render/render_scene.h"
#include "aether/rhi/device.h"

namespace aether::render {

// The joints of `figure`, of `scene`, as `was` shows them; where that does not have a part, as they are now.
std::vector<Mat4> joints_before(const RenderFigure& figure, const RenderScene& scene, const RenderScene* was);

class Posed {
public:
    static Result<Posed> create(rhi::Device& device, const std::filesystem::path& shaders);

    // Where a mesh starts in the buffers with all meshes as they came, by Mesh::id.
    struct Source {
        rhi::Descriptor positions{}, attributes{};
        std::function<std::uint32_t(std::uint64_t mesh)> first_vertex;
    };
    // Once per picture, after the meshes are there and before anything reads the vertices. Records nothing if no pose is another
    // one than in the picture before. Motion is from `was`, the scene of that picture, or if null from RenderFigure::previous_joints.
    Result<void> prepare(rhi::CommandList& list, const RenderScene& scene, const RenderScene* was, const Source& source);
    // Some vertices were elsewhere in the picture before: even if the scene stays the same, they must be prepared again.
    bool moving() const { return moving_; }

    // What was recorded has not happened.
    void forget();

    // One mesh of a figure: words of buffer(), laid out as shaders/vertices.slang says. `entity` is RenderFigure::Part::entity.
    struct Part {
        std::uint32_t first = 0, vertices = 0, indices = 0;
    };
    Part part(EntityId entity) const;
    rhi::BufferHandle buffer() const { return buffer_; }
    rhi::Descriptor descriptor() const { return descriptor_; }
    std::uint64_t layout() const { return layout_; }  // another number: there is another buffer

    struct Counts {
        std::uint32_t parts = 0, vertices = 0;  // bent by the last prepare()
    };
    Counts counts() const { return counts_; }

private:
    explicit Posed(rhi::Device& device) : device_(&device) {}
    struct Fixed {  // what all copies of a mesh share
        std::uint32_t first = 0, words = 0, skin = 0;  // the indices come first
        bool used = false, fresh = true;
    };
    struct Placed {
        std::uint64_t mesh = 0, pose = 0;  // pose 0: never bent
        std::uint32_t first = 0, vertices = 0;
        bool still = false, used = false;
    };
    bool place(const RenderScene& scene);
    std::optional<std::uint32_t> take(std::uint32_t words);
    void give(std::uint32_t first, std::uint32_t words);
    Result<rhi::Owned<rhi::BufferHandle>> upload(std::string label, std::span<const std::byte> data);

    rhi::Device* device_;
    rhi::Owned<rhi::PipelineHandle> pipeline_;
    rhi::Owned<rhi::BufferHandle> buffer_;
    rhi::Descriptor descriptor_{};
    std::uint64_t layout_ = 0;
    std::uint32_t capacity_ = 0, end_ = 0;                // words
    std::multimap<std::uint32_t, std::uint32_t> free_;    // below end_: size, first
    std::unordered_map<std::uint64_t, Fixed> fixed_;      // by Mesh::id
    std::unordered_map<EntityId, Placed> placed_;         // by the part's entity
    bool moving_ = false;
    Counts counts_;
};

}  // namespace aether::render
