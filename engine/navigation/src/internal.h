#pragma once

#include <cmath>
#include <map>
#include <set>
#include <vector>

#include <DetourNavMesh.h>
#include <DetourNavMeshQuery.h>

#include "aether/navigation/navigation.h"

namespace aether::navigation {

inline constexpr int kTileCells = 48;
inline constexpr float kCellHeight = 0.05f;
inline constexpr int kMaxTiles = 4096;
inline constexpr int kMaxPath = 512;
inline constexpr std::uint32_t kMostSalt = 1023;  // what a reference has room for, beside 4096 tiles of 1024 polygons

using Tile = std::pair<int, int>;  // x, z

struct Built {
    Tile tile;
    unsigned char* data = nullptr;  // dtAlloc'd; null: nothing to walk on there
    int size = 0;
};

struct NavDeleter {
    void operator()(dtNavMesh* m) const { dtFreeNavMesh(m); }
    void operator()(dtNavMeshQuery* q) const { dtFreeNavMeshQuery(q); }
};

struct Mesh::Impl {
    Impl(Size s, JobSystem& j);
    ~Impl();

    Size size;
    float cell = 0.1f;
    JobSystem& jobs;
    std::unique_ptr<dtNavMesh, NavDeleter> mesh;
    std::unique_ptr<dtNavMeshQuery, NavDeleter> query;
    dtQueryFilter filter;

    std::shared_ptr<const Pieces> seen, launched, applied;  // the newest, those being built, those the tiles show
    std::set<Tile> dirty;
    std::vector<Tile> building;
    // Each tile as it was built, and where the mesh holds it. A change touches only the tiles it is about, yet the mesh is
    // the same, links and references too, as one put together at once from these: the slot and salt of a tile are chosen
    // here, and the links of a polygon are kept in one order. A loaded game has what was saved.
    std::map<Tile, std::vector<unsigned char>> data;
    std::map<Tile, int> slot_of;
    std::vector<std::uint32_t> salts;  // by slot
    std::set<int> free_slots;
    // Tiles being built, and when they take effect.
    std::vector<JobSystem::Handle> running;
    std::shared_ptr<std::vector<Built>> results;
    std::uint64_t due = 0;
    std::uint64_t version = 0, built = 0;
    bool first = true, overflow = false;
    std::unique_ptr<Mesh> bare;  // without what is movable, made when something has to be explained

    void mark(const Pieces& old, const Pieces& now);
    void launch(std::uint64_t tick);
    void apply();
    void assemble();                       // all of `data` into a new mesh
    void put(const Tile& tile, int slot);  // of `data`, with the salt of the slot
    void take(const Tile& tile);
    void order_links(const std::set<Tile>& around);  // of these tiles and their neighbours
    // The path's polygons from `from` towards `to`. `at`, `end`: the two on the mesh; `end` is the nearest that is reached.
    struct Found {
        Reason reason = Reason::none;
        float at[3]{}, end[3]{};
        dtPolyRef polys[kMaxPath]{};
        int count = 0;
    };
    Found find(Vec3 from, Vec3 to) const;
    std::vector<Vec3> straight(const Found& found) const;
    void explain(Path& path, Vec3 from, Vec3 to);
};

inline Vec3 vec(const float* p) { return {p[0], p[1], p[2]}; }
inline float flat_distance(Vec3 a, Vec3 b) { return std::hypot(a.x - b.x, a.z - b.z); }

}  // namespace aether::navigation
