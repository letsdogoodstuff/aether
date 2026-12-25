#pragma once

// The voxels, meshes and collision shapes of the Terrain components. In an authored world they are built when they are
// asked for. In a run a change is built on worker threads and taken a fixed number of ticks after the tick that saw it,
// so that a replay does the same; until then the run has the terrain of before.

#include <deque>
#include <map>
#include <memory>

#include "aether/core/jobs.h"
#include "aether/physics/physics.h"
#include "aether/terrain/terrain.h"
#include "internal.h"
#ifdef AETHER_RENDER
#include "aether/render/mesh.h"
#endif

namespace aether::nexus {

struct TerrainPiece {
    std::shared_ptr<const physics::Geometry> shape;  // with its collision shape made
    std::shared_ptr<const render::Mesh> mesh;        // none in a build without a renderer
    std::vector<int> materials;                      // of each part, into the field's
    std::vector<int> layers;                         // of a patterned terrain: what its vertices' weights are of
};

// One state of a terrain, finished and not changed any more.
struct TerrainBuilt {
    std::optional<terrain::Field> field;
    std::map<std::uint32_t, TerrainPiece> pieces;  // those with a surface
    std::uint32_t rebuilt = 0;                     // pieces that the last change built again
    double field_ms = 0, pieces_ms = 0;            // what that took on the workers
};

struct TerrainState {
    scene::Terrain seen;  // the component as last taken in
    std::vector<terrain::Stroke> strokes;
    std::shared_ptr<const TerrainBuilt> now;  // what is solid and seen
    Json shown;                               // the component's strokes that `now` was built from
    struct Pending {
        std::uint64_t due = 0;  // the tick at whose start it is taken
        Json strokes;           // of the component, as it will be shown
        std::shared_ptr<TerrainBuilt> built;
        JobSystem::Handle job;
    };
    std::deque<Pending> pending;
    std::uint64_t world_revision = 0, revision = 0, delay = 0;
    std::string problem;
};

class TerrainSystem final : public SimSystem {
public:
    explicit TerrainSystem(Engine::Impl& engine) : engine_(engine) {}
    std::string_view name() const override { return "terrain"; }
    void tick(SimContext& context) override;
    void reset() override;

    // The terrain of an entity of this world; null if it has none. In the running world this does not take in a change:
    // the next tick does. `wait`: of a changed authored terrain, always.
    TerrainState* of(const scene::World& world, EntityId id);

    // The changes of the run that are not yet solid and seen, with the ticks they are due at; null if there are none.
    Json save(const scene::World& world) const;
    // Before anything looks at the terrain of the loaded world.
    Result<void> load(const scene::World& world, const Json& saved, std::uint64_t tick);

private:
    bool running(const scene::World& world) const { return engine_.sim.world && &*engine_.sim.world == &world; }
    // Takes the component in: at once (`due` 0), or for the tick `due` and after.
    void take(TerrainState& state, EntityId id, const scene::Terrain& component, std::uint64_t tick);
    void finish(TerrainState& state, std::uint64_t tick);
    void changed();

    Engine::Impl& engine_;
    std::map<std::pair<std::uint64_t, EntityId>, TerrainState> states_;  // by world lineage and entity
    std::uint64_t serial_ = 0;
    JobSystem jobs_;  // last, so that it stops first
};

}  // namespace aether::nexus
