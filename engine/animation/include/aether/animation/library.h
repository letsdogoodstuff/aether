#pragma once

// Rigs and clips of imported models, found by asset references and made once.

#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>

#include "aether/animation/animation.h"

namespace aether::assets { class AssetDatabase; }

namespace aether::animation {

// How a mesh hangs on a rig.
struct SkinUse {
    std::shared_ptr<const Rig> rig;
    std::uint32_t skin = 0;  // of Rig::skins(). A mesh that nodes show with different skins has that of the first
    Mat4 to_model{};         // from the space of the node that shows the mesh, in the pose in the file
};

// Use on the database's thread.
class Library {
public:
    // `database` may return null while there is none.
    explicit Library(std::function<const assets::AssetDatabase*()> database) : database_(std::move(database)) {}

    // To be called before use. `version` is another number whenever the content of an asset may have changed.
    void refresh(std::uint64_t version);

    // Of the model that `reference` names, or names something in. Null if that has none or is not imported yet.
    std::shared_ptr<const Rig> rig(const std::string& reference);
    std::optional<SkinUse> skin(const std::string& mesh);

    struct ClipFound {
        std::shared_ptr<const Clip> clip;  // or null, and then
        std::string problem;               // why, or empty if its file is not imported yet
    };
    const ClipFound& clip(const std::string& reference, const std::shared_ptr<const Rig>& rig);

private:
    struct Place {
        std::uint64_t model = 0, asset = 0;  // handles; 0: not there
        std::optional<SkinUse> skin;
        bool skin_known = false;
    };
    struct RigEntry {
        std::weak_ptr<const assets::Model> model;
        std::shared_ptr<const Rig> rig;
    };
    struct ClipEntry {
        std::string content;
        ClipFound found;
        bool current = false;
    };
    Place& place(const std::string& reference);
    std::shared_ptr<const Rig> rig_of(std::uint64_t model);

    std::function<const assets::AssetDatabase*()> database_;
    std::optional<std::uint64_t> version_;
    std::unordered_map<std::string, Place> places_;                          // by reference
    std::unordered_map<std::uint64_t, RigEntry> rigs_;                       // by model
    std::map<std::pair<std::shared_ptr<const Rig>, std::string>, ClipEntry> clips_;  // by reference
};

}  // namespace aether::animation
