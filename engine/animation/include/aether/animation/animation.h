#pragma once

// Poses of imported models: their joints, the clips that move them, and blends of these.
// Matrices are in the model's space, as Node::local gives them, with column vectors.

#include <cstdint>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "aether/core/error.h"
#include "aether/core/math.h"

namespace aether::assets { struct Model; }

namespace aether::animation {

inline constexpr std::size_t kMaxJoints = 1024;

// The joints of one model: every node that a skin names or a clip moves (assets::moves), with all nodes above it. Immutable.
class Rig {
public:
    // Fails if the model has none, or more than kMaxJoints.
    static Result<std::shared_ptr<const Rig>> create(const assets::Model& model);
    ~Rig();

    std::size_t size() const;
    std::string_view name(std::size_t joint) const;  // of the node, as assets::node_keys has it
    std::optional<std::uint32_t> find(std::string_view name) const;
    std::optional<std::uint32_t> of_node(std::size_t node) const;
    std::span<const Mat4> rest() const;  // the pose in the file, one matrix per joint

    struct Skin {
        std::vector<std::uint32_t> joints;  // of the rig, in the order that vertices count them
        std::vector<Mat4> inverse_bind;     // one per entry of `joints`
    };
    const std::vector<Skin>& skins() const;  // as in the model
    bool same_as(const Rig& other) const;  // in all that poses and skins depend on

    struct Impl;
    const Impl& impl() const { return *impl_; }

private:
    explicit Rig(std::unique_ptr<Impl> impl);
    std::unique_ptr<Impl> impl_;
};

// A clip made ready for one rig. Immutable.
class Clip {
public:
    // Animation `index` of `from`, which may be another model than the rig's: joints are then matched by name, so one file of
    // clips serves every figure of its kind. A joint keeps its own distance to the one above it unless the clip changes it.
    // Fails if the clip moves nothing that the rig has.
    static Result<std::shared_ptr<const Clip>> create(const Rig& rig, const assets::Model& from, std::size_t index);
    ~Clip();

    const std::string& name() const;
    float seconds() const;            // from its first key to its last
    std::size_t lost_joints() const;  // that it moves and the rig does not have

    struct Impl;
    const Impl& impl() const { return *impl_; }

private:
    explicit Clip(std::unique_ptr<Impl> impl);
    std::unique_ptr<Impl> impl_;
};

// One clip at one time. A layer covers those before it by its weight, 0 to 1; what is left of the first shows the rest pose.
struct Layer {
    std::shared_ptr<const Clip> clip;  // of the same rig. Null: the rest pose
    double seconds = 0;                // any number: it repeats if `loop`, and else stays at the nearer end
    bool loop = true;
    float weight = 1;
};

// A clip that moves a part of the body over the pose that the layers make.
struct Overlay {
    std::uint8_t group = 0;            // those of one group mix with each other; groups are applied in ascending order
    std::shared_ptr<const Clip> clip;  // of the same rig
    double seconds = 0;
    bool loop = true;
    float weight = 1;                  // of the group's together at most 1 on a joint
    std::uint32_t from = kAll;         // a joint: it and all below it
    static constexpr std::uint32_t kAll = ~0u;
    std::shared_ptr<const Clip> reference;  // set: additive, and what the clip does beyond the pose there is added
    double reference_seconds = 0;
};

// Computes poses. Keep one per figure: going forward in the same clips is then cheaper, with the same result. Not thread-safe.
class Poser {
public:
    Poser();
    Poser(Poser&&) noexcept;
    Poser& operator=(Poser&&) noexcept;
    ~Poser();

    // Resizes `joints` to the rig's and fills it. Overlays come in ascending order of their group.
    void pose(const Rig& rig, std::span<const Layer> layers, std::vector<Mat4>& joints, std::span<const Overlay> overlays = {});

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

}  // namespace aether::animation
