#include <algorithm>
#include <cmath>
#include <cstring>
#include <tuple>

#include <DetourAlloc.h>
#include <DetourNavMeshBuilder.h>
#include <Recast.h>

#include "internal.h"

namespace aether::navigation {
namespace {

struct Recipe {
    Size size;
    float cell;
    int radius_cells, height_cells, climb_cells, border;
    float width() const { return static_cast<float>(kTileCells) * cell; }
};

Recipe recipe_of(const Size& s, float cell) {
    Recipe r{.size = s, .cell = cell, .radius_cells = 0, .height_cells = 0, .climb_cells = 0, .border = 0};
    r.radius_cells = static_cast<int>(std::ceil(s.radius / cell - 1e-3f));
    r.height_cells = static_cast<int>(std::ceil(s.height / kCellHeight - 1e-3f));
    r.climb_cells = static_cast<int>(std::floor(s.step / kCellHeight + 1e-3f));
    r.border = r.radius_cells + 3;
    return r;
}

bool counts(const Piece& p, const Size& size) { return !p.loose || p.max.y - p.min.y > size.step; }

// The tiles that a piece's box reaches, with the border that their neighbours look into.
template <class F>
void tiles_of(const Piece& p, const Recipe& r, F&& each) {
    const float width = r.width(), margin = static_cast<float>(r.border) * r.cell;
    const auto index = [&](float v) { return static_cast<int>(std::floor(std::clamp(v, -1e6f, 1e6f) / width)); };
    const int x0 = index(p.min.x - margin), x1 = index(p.max.x + margin), z0 = index(p.min.z - margin), z1 = index(p.max.z + margin);
    // A floor of kilometres is cut off; see Mesh::overflowed.
    for (int z = z0; z <= std::min(z1, z0 + 127); ++z)
        for (int x = x0; x <= std::min(x1, x0 + 127); ++x) each(Tile{x, z});
}

// What is inside a closed convex piece is solid: without this there would be floor inside every wall.
void fill(rcContext& ctx, rcHeightfield& field, const Triangles& t, const rcConfig& config) {
    Vec3 low{1e9f, 1e9f, 1e9f}, high{-1e9f, -1e9f, -1e9f};
    for (const Vec3& p : t.positions) {
        low = {std::min(low.x, p.x), std::min(low.y, p.y), std::min(low.z, p.z)};
        high = {std::max(high.x, p.x), std::max(high.y, p.y), std::max(high.z, p.z)};
    }
    const int x0 = std::max(0, static_cast<int>(std::floor((low.x - config.bmin[0]) / config.cs)));
    const int x1 = std::min(config.width - 1, static_cast<int>(std::floor((high.x - config.bmin[0]) / config.cs)));
    const int z0 = std::max(0, static_cast<int>(std::floor((low.z - config.bmin[2]) / config.cs)));
    const int z1 = std::min(config.height - 1, static_cast<int>(std::floor((high.z - config.bmin[2]) / config.cs)));
    if (x0 > x1 || z0 > z1) return;
    const int across = x1 - x0 + 1;
    std::vector<std::pair<float, float>> span(static_cast<std::size_t>(across * (z1 - z0 + 1)), {1e9f, -1e9f});
    for (std::size_t i = 0; i + 2 < t.indices.size(); i += 3) {
        const Vec3 a = t.positions[t.indices[i]], b = t.positions[t.indices[i + 1]], c = t.positions[t.indices[i + 2]];
        const float area = (b.x - a.x) * (c.z - a.z) - (c.x - a.x) * (b.z - a.z);
        if (std::abs(area) < 1e-10f) continue;  // upright: it has no height above a point
        const auto column = [&](float v, float origin) { return static_cast<int>(std::floor((v - origin) / config.cs)); };
        for (int z = std::max(z0, column(std::min({a.z, b.z, c.z}), config.bmin[2])); z <= std::min(z1, column(std::max({a.z, b.z, c.z}), config.bmin[2])); ++z)
            for (int x = std::max(x0, column(std::min({a.x, b.x, c.x}), config.bmin[0])); x <= std::min(x1, column(std::max({a.x, b.x, c.x}), config.bmin[0])); ++x) {
                const float px = config.bmin[0] + (static_cast<float>(x) + 0.5f) * config.cs, pz = config.bmin[2] + (static_cast<float>(z) + 0.5f) * config.cs;
                const float u = ((px - a.x) * (c.z - a.z) - (c.x - a.x) * (pz - a.z)) / area;
                const float v = ((b.x - a.x) * (pz - a.z) - (px - a.x) * (b.z - a.z)) / area;
                if (u < -1e-5f || v < -1e-5f || u + v > 1 + 1e-5f) continue;
                const float y = a.y + u * (b.y - a.y) + v * (c.y - a.y);
                auto& s = span[static_cast<std::size_t>((z - z0) * across + (x - x0))];
                s = {std::min(s.first, y), std::max(s.second, y)};
            }
    }
    for (int z = z0; z <= z1; ++z)
        for (int x = x0; x <= x1; ++x) {
            const auto& s = span[static_cast<std::size_t>((z - z0) * across + (x - x0))];
            if (s.second <= s.first) continue;
            const int bottom = std::clamp(static_cast<int>(std::floor((s.first - config.bmin[1]) / config.ch)), 0, RC_SPAN_MAX_HEIGHT);
            const int top = std::clamp(static_cast<int>(std::floor((s.second - config.bmin[1]) / config.ch)), 0, RC_SPAN_MAX_HEIGHT);
            if (top > bottom) rcAddSpan(&ctx, field, x, z, static_cast<unsigned short>(bottom), static_cast<unsigned short>(top), RC_NULL_AREA, config.walkableClimb);
        }
}

template <class T, void (*Free)(T*)>
struct Freed {
    void operator()(T* p) const { Free(p); }
};

Built build(const Recipe& r, Tile tile, const Pieces& pieces) {
    Built out{.tile = tile};
    const float width = r.width(), margin = static_cast<float>(r.border) * r.cell;
    rcConfig config{};
    config.cs = r.cell;
    config.ch = kCellHeight;
    config.walkableSlopeAngle = r.size.slope * 57.29578f;
    config.walkableHeight = r.height_cells;
    config.walkableClimb = r.climb_cells;
    config.walkableRadius = r.radius_cells;
    config.maxEdgeLen = static_cast<int>(8 / r.cell);
    config.maxSimplificationError = 1.3f;
    config.minRegionArea = 8 * 8;
    config.mergeRegionArea = 20 * 20;
    config.maxVertsPerPoly = DT_VERTS_PER_POLYGON;
    config.tileSize = kTileCells;
    config.borderSize = r.border;
    config.width = config.height = kTileCells + 2 * r.border;
    config.detailSampleDist = r.cell * 6;
    config.detailSampleMaxError = kCellHeight;
    config.bmin[0] = static_cast<float>(tile.first) * width - margin;
    config.bmin[2] = static_cast<float>(tile.second) * width - margin;
    config.bmax[0] = config.bmin[0] + static_cast<float>(config.width) * r.cell;
    config.bmax[2] = config.bmin[2] + static_cast<float>(config.height) * r.cell;

    std::vector<const Piece*> here;
    float low = 1e9f, high = -1e9f;
    for (const Piece& p : pieces) {
        if (!counts(p, r.size) || !p.triangles || p.max.x < config.bmin[0] || p.min.x > config.bmax[0] || p.max.z < config.bmin[2] || p.min.z > config.bmax[2]) continue;
        here.push_back(&p);
        low = std::min(low, p.min.y);
        high = std::max(high, p.max.y);
    }
    if (here.empty()) return out;
    config.bmin[1] = std::floor(low / kCellHeight) * kCellHeight - kCellHeight;
    config.bmax[1] = high + r.size.height;

    rcContext ctx(false);
    const std::unique_ptr<rcHeightfield, Freed<rcHeightfield, rcFreeHeightField>> field(rcAllocHeightfield());
    if (!field || !rcCreateHeightfield(&ctx, *field, config.width, config.height, config.bmin, config.bmax, config.cs, config.ch)) return out;
    std::vector<unsigned char> areas;
    for (const Piece* p : here) {
        const Triangles& t = *p->triangles;
        std::vector<int> indices(t.indices.begin(), t.indices.end());
        const int count = static_cast<int>(indices.size() / 3), vertices = static_cast<int>(t.positions.size());
        static_assert(sizeof(Vec3) == 3 * sizeof(float));
        const float* positions = &t.positions.front().x;
        areas.assign(static_cast<std::size_t>(count), RC_NULL_AREA);
        rcMarkWalkableTriangles(&ctx, config.walkableSlopeAngle, positions, vertices, indices.data(), count, areas.data());
        rcRasterizeTriangles(&ctx, positions, vertices, indices.data(), areas.data(), count, *field, config.walkableClimb);
    }
    // After all surfaces, so that a fill never takes the walkability from one.
    for (const Piece* p : here)
        if (p->convex) fill(ctx, *field, *p->triangles, config);

    rcFilterLowHangingWalkableObstacles(&ctx, config.walkableClimb, *field);
    rcFilterLedgeSpans(&ctx, config.walkableHeight, config.walkableClimb, *field);
    rcFilterWalkableLowHeightSpans(&ctx, config.walkableHeight, *field);
    const std::unique_ptr<rcCompactHeightfield, Freed<rcCompactHeightfield, rcFreeCompactHeightfield>> compact(rcAllocCompactHeightfield());
    const std::unique_ptr<rcContourSet, Freed<rcContourSet, rcFreeContourSet>> contours(rcAllocContourSet());
    const std::unique_ptr<rcPolyMesh, Freed<rcPolyMesh, rcFreePolyMesh>> polys(rcAllocPolyMesh());
    const std::unique_ptr<rcPolyMeshDetail, Freed<rcPolyMeshDetail, rcFreePolyMeshDetail>> detail(rcAllocPolyMeshDetail());
    if (!compact || !contours || !polys || !detail) return out;
    if (!rcBuildCompactHeightfield(&ctx, config.walkableHeight, config.walkableClimb, *field, *compact) ||
        !rcErodeWalkableArea(&ctx, config.walkableRadius, *compact) || !rcBuildDistanceField(&ctx, *compact) ||
        !rcBuildRegions(&ctx, *compact, config.borderSize, config.minRegionArea, config.mergeRegionArea) ||
        !rcBuildContours(&ctx, *compact, config.maxSimplificationError, config.maxEdgeLen, *contours) ||
        !rcBuildPolyMesh(&ctx, *contours, config.maxVertsPerPoly, *polys) ||
        !rcBuildPolyMeshDetail(&ctx, *polys, *compact, config.detailSampleDist, config.detailSampleMaxError, *detail) || polys->npolys == 0)
        return out;
    for (int i = 0; i < polys->npolys; ++i) polys->flags[i] = polys->areas[i] == RC_NULL_AREA ? 0 : 1;

    dtNavMeshCreateParams params{};
    params.verts = polys->verts;
    params.vertCount = polys->nverts;
    params.polys = polys->polys;
    params.polyAreas = polys->areas;
    params.polyFlags = polys->flags;
    params.polyCount = polys->npolys;
    params.nvp = polys->nvp;
    params.detailMeshes = detail->meshes;
    params.detailVerts = detail->verts;
    params.detailVertsCount = detail->nverts;
    params.detailTris = detail->tris;
    params.detailTriCount = detail->ntris;
    params.walkableHeight = r.size.height;
    params.walkableRadius = r.size.radius;
    params.walkableClimb = r.size.step;
    params.tileX = tile.first;
    params.tileY = tile.second;
    rcVcopy(params.bmin, polys->bmin);
    rcVcopy(params.bmax, polys->bmax);
    params.cs = config.cs;
    params.ch = config.ch;
    params.buildBvTree = true;
    if (!dtCreateNavMeshData(&params, &out.data, &out.size)) out.data = nullptr;
    return out;
}

}  // namespace

Size rounded(Size s) {
    const auto up = [](float v) { return std::ceil(v * 20 - 1e-3f) / 20; };
    const auto down = [](float v) { return std::floor(v * 20 + 1e-3f) / 20; };
    return {std::max(up(s.radius), 0.05f), std::max(up(s.height), 0.1f), std::max(down(s.step), 0.0f), std::max(down(s.slope), 0.0f)};
}

std::string_view to_string(Reason reason) {
    constexpr std::string_view names[]{"none", "blocked", "gap", "no_ground_at_from", "no_ground_at_to", "stuck", "target_gone"};
    return names[static_cast<std::size_t>(reason)];
}

Mesh::Impl::Impl(Size s, JobSystem& j) : size(s), cell(std::max(s.radius / 3, 0.03f)), jobs(j), query(dtAllocNavMeshQuery()) {
    assemble();
    filter.setIncludeFlags(1);
}

void Mesh::Impl::assemble() {
    mesh.reset(dtAllocNavMesh());
    dtNavMeshParams params{};
    params.tileWidth = params.tileHeight = static_cast<float>(kTileCells) * cell;
    params.maxTiles = kMaxTiles;
    params.maxPolys = 1024;
    mesh->init(&params);
    std::set<Tile> all;
    for (const auto& [tile, slot] : slot_of) put(tile, slot), all.insert(tile);
    order_links(all);
    query->init(mesh.get(), 8192);
}

void Mesh::Impl::put(const Tile& tile, int slot) {
    const std::vector<unsigned char>& bytes = data.at(tile);
    // Detour writes its links into what it is given.
    auto* const copy = static_cast<unsigned char*>(dtAlloc(bytes.size(), DT_ALLOC_PERM));
    if (!copy) {
        overflow = true;
        return;
    }
    std::memcpy(copy, bytes.data(), bytes.size());
    const dtTileRef at = mesh->encodePolyId(salts[static_cast<std::size_t>(slot)], static_cast<unsigned>(slot), 0);
    if (dtStatusFailed(mesh->addTile(copy, static_cast<int>(bytes.size()), DT_TILE_FREE_DATA, at, nullptr))) {
        dtFree(copy);
        overflow = true;
    }
}

void Mesh::Impl::take(const Tile& tile) {
    if (const dtTileRef ref = mesh->getTileRefAt(tile.first, tile.second, 0)) mesh->removeTile(ref, nullptr, nullptr);
}

void Mesh::Impl::order_links(const std::set<Tile>& around) {
    std::set<Tile> tiles;
    for (const auto& [x, z] : around)
        for (int dz = -1; dz <= 1; ++dz)
            for (int dx = -1; dx <= 1; ++dx) tiles.insert({x + dx, z + dz});
    std::vector<unsigned> chain;
    for (const Tile& at : tiles) {
        // The mesh gives its tiles out as constant; the arrays they point to are not.
        const dtMeshTile* tile = mesh->getTileAt(at.first, at.second, 0);
        if (!tile || !tile->header) continue;
        const auto key = [tile](unsigned i) {
            const dtLink& l = tile->links[i];
            return std::tuple(l.ref, l.edge, l.side, l.bmin, l.bmax);
        };
        for (int p = 0; p < tile->header->polyCount; ++p) {
            chain.clear();
            for (unsigned i = tile->polys[p].firstLink; i != DT_NULL_LINK; i = tile->links[i].next) chain.push_back(i);
            std::ranges::sort(chain, {}, key);
            unsigned next = DT_NULL_LINK;
            for (auto i = chain.rbegin(); i != chain.rend(); ++i) tile->links[*i].next = next, next = *i;
            tile->polys[p].firstLink = next;
        }
    }
}

Mesh::Impl::~Impl() {
    for (const JobSystem::Handle& job : running) (void)jobs.wait(job);
    if (results)
        for (Built& b : *results) dtFree(b.data);
}

void Mesh::Impl::mark(const Pieces& old, const Pieces& now) {
    const Recipe r = recipe_of(size, cell);
    const auto add = [&](const Piece& p) {
        // No mesh holds more than kMaxTiles; far beyond that there is no end to what could be asked for.
        if (counts(p, size))
            tiles_of(p, r, [&](Tile t) {
                if (dirty.size() < 4u * kMaxTiles) dirty.insert(t);
            });
    };
    auto a = old.begin();
    auto b = now.begin();
    while (a != old.end() || b != now.end()) {
        const auto before = [](const Piece& x, const Piece& y) { return x.id < y.id || (!(y.id < x.id) && x.part < y.part); };
        if (b == now.end() || (a != old.end() && before(*a, *b))) add(*a++);
        else if (a == old.end() || before(*b, *a)) add(*b++);
        else {
            if (a->signature != b->signature) add(*a), add(*b);
            ++a, ++b;
        }
    }
}

void Mesh::Impl::launch(std::uint64_t tick) {
    const Recipe r = recipe_of(size, cell);
    results = std::make_shared<std::vector<Built>>();
    for (const Tile& t : dirty) results->push_back({.tile = t});
    building.assign(dirty.begin(), dirty.end());
    launched = seen;
    dirty.clear();
    built += results->size();
    due = tick + kDelay;
    for (std::size_t i = 0; i < results->size(); ++i)
        running.push_back(jobs.submit([r, i, out = results, pieces = seen] { (*out)[i] = build(r, (*out)[i].tile, *pieces); }));
}

void Mesh::Impl::apply() {
    for (const JobSystem::Handle& job : running) (void)jobs.wait(job);
    running.clear();
    if (!results) return;
    std::set<Tile> changed;
    // What goes, first: its slot is free for what comes. A tile that is only built anew keeps its slot.
    for (const Built& b : *results) {
        take(b.tile);
        changed.insert(b.tile);
        if (b.data) continue;
        data.erase(b.tile);
        if (const auto it = slot_of.find(b.tile); it != slot_of.end()) free_slots.insert(it->second), slot_of.erase(it);
    }
    for (Built& b : *results) {
        if (!b.data) continue;
        data[b.tile].assign(b.data, b.data + b.size);
        dtFree(b.data);
        b.data = nullptr;
        auto it = slot_of.find(b.tile);
        if (it == slot_of.end()) {
            int slot = static_cast<int>(salts.size());
            if (!free_slots.empty()) slot = *free_slots.begin(), free_slots.erase(free_slots.begin());
            else if (slot < kMaxTiles) salts.push_back(0);
            else {
                overflow = true;
                data.erase(b.tile);
                continue;
            }
            it = slot_of.emplace(b.tile, slot).first;
        }
        // Another one each time, so that a reference to what was there before is one no longer. Never 0.
        std::uint32_t& salt = salts[static_cast<std::size_t>(it->second)];
        salt = salt % kMostSalt + 1;
        put(b.tile, it->second);
    }
    order_links(changed);
    applied = launched;
    building.clear();
    results = nullptr;
    ++version;
}

Mesh::Kept Mesh::kept() const {
    const Impl& m = *impl_;
    Kept out{.applied = m.applied ? m.applied : m.seen, .launched = {}, .seen = m.seen, .building = m.building,
             .waiting = {m.dirty.begin(), m.dirty.end()}, .due = m.due, .version = m.version};
    if (!m.building.empty()) out.launched = m.launched;
    else out.due = 0;
    out.slots.resize(m.salts.size());
    for (std::size_t i = 0; i < m.salts.size(); ++i) out.slots[i].salt = m.salts[i];
    for (const auto& [tile, slot] : m.slot_of) out.slots[static_cast<std::size_t>(slot)].tile = tile;
    return out;
}

void Mesh::restore(const Kept& kept) {
    Impl& m = *impl_;
    set(kept.applied);
    m.applied = kept.applied;
    // The tiles are those just built; each goes where it was. One that was not saved (another build made this) goes last.
    std::map<Tile, int> slots;
    m.salts.clear();
    m.free_slots.clear();
    for (std::size_t i = 0; i < std::min<std::size_t>(kept.slots.size(), kMaxTiles); ++i) {
        m.salts.push_back((kept.slots[i].salt + kMostSalt - 1) % kMostSalt + 1);
        const auto& tile = kept.slots[i].tile;
        if (!tile || !m.data.contains(*tile) || !slots.emplace(*tile, static_cast<int>(i)).second) m.free_slots.insert(static_cast<int>(i));
    }
    for (const auto& [tile, bytes] : m.data) {
        if (slots.contains(tile)) continue;
        int slot = static_cast<int>(m.salts.size());
        if (!m.free_slots.empty()) slot = *m.free_slots.begin(), m.free_slots.erase(m.free_slots.begin());
        else if (slot < kMaxTiles) m.salts.push_back(1);
        else continue;
        slots.emplace(tile, slot);
    }
    m.slot_of = std::move(slots);
    m.assemble();
    if (kept.launched && !kept.building.empty()) {
        m.seen = kept.launched;
        m.dirty = {kept.building.begin(), kept.building.end()};
        m.launch(kept.due - kDelay);
    }
    m.dirty = {kept.waiting.begin(), kept.waiting.end()};
    m.seen = kept.seen;
    m.version = kept.version;
}

Mesh::Mesh(Size size, JobSystem& jobs) : impl_(std::make_unique<Impl>(size, jobs)) {}
Mesh::~Mesh() = default;

void Mesh::update(const std::shared_ptr<const Pieces>& pieces, std::uint64_t tick) {
    Impl& m = *impl_;
    if (m.first) return set(pieces);
    if (!m.running.empty() && tick >= m.due) m.apply();
    if (pieces != m.seen) {
        m.mark(*m.seen, *pieces);
        m.seen = pieces;
    }
    if (m.running.empty() && !m.dirty.empty()) m.launch(tick);
}

void Mesh::set(const std::shared_ptr<const Pieces>& pieces) {
    Impl& m = *impl_;
    m.apply();
    if (pieces != m.seen) {
        static const Pieces kNone;
        m.mark(m.seen ? *m.seen : kNone, *pieces);
        m.seen = pieces;
    }
    m.first = false;
    if (m.dirty.empty()) return;
    m.launch(0);
    m.apply();
}

Mesh::Impl::Found Mesh::Impl::find(Vec3 from, Vec3 to) const {
    Found out;
    const float reach = size.radius + 0.5f;
    const float extents[3]{reach, 1.0f, reach};
    const auto on_mesh = [&](Vec3 p, float* point) {
        const float at[3]{p.x, p.y, p.z};
        dtPolyRef ref = 0;
        query->findNearestPoly(at, extents, &filter, &ref, point);
        return ref;
    };
    const dtPolyRef start = on_mesh(from, out.at);
    if (!start) {
        out.reason = Reason::no_ground_at_from;
        return out;
    }
    const dtPolyRef end = on_mesh(to, out.end);
    // Without ground at the far end, the way goes as near to it as there is ground.
    const float aim[3]{to.x, to.y, to.z};
    dtPolyRef goal = end;
    if (!goal) {
        const float wide[3]{8, 4, 8};
        query->findNearestPoly(aim, wide, &filter, &goal, out.end);
        out.reason = Reason::no_ground_at_to;
        if (!goal) return out;
    }
    query->findPath(start, goal, out.at, out.end, &filter, out.polys, &out.count, kMaxPath);
    if (out.count > 0 && out.polys[out.count - 1] != goal) {
        float nearest[3];
        query->closestPointOnPoly(out.polys[out.count - 1], out.end, nearest, nullptr);
        std::memcpy(out.end, nearest, sizeof nearest);
        if (out.reason == Reason::none) out.reason = Reason::gap;
    }
    return out;
}

std::vector<Vec3> Mesh::Impl::straight(const Found& found) const {
    std::vector<Vec3> out;
    if (!found.count) return out;
    float points[3 * 256];
    int count = 0;
    query->findStraightPath(found.at, found.end, found.polys, found.count, points, nullptr, nullptr, &count, 256);
    for (int i = 0; i < count; ++i) out.push_back(vec(points + 3 * i));
    return out;
}

namespace {

// Whether the piece stands in the way of a body that walks from a to b: the segment at its height against the grown box.
std::optional<float> in_way(const Piece& p, Vec3 a, Vec3 b, const Size& s) {
    float low = 0, high = 1;
    const auto clip = [&](float from, float to, float min, float max) {
        const float d = to - from;
        if (std::abs(d) < 1e-9f) return from >= min && from <= max;
        float t0 = (min - from) / d, t1 = (max - from) / d;
        if (t0 > t1) std::swap(t0, t1);
        low = std::max(low, t0), high = std::min(high, t1);
        return low <= high;
    };
    const float grown = s.radius + 0.05f;
    if (!clip(a.x, b.x, p.min.x - grown, p.max.x + grown) || !clip(a.z, b.z, p.min.z - grown, p.max.z + grown)) return std::nullopt;
    // Its height against the body's where it is crossed: above a step, below the head.
    const float y = a.y + (b.y - a.y) * low;
    if (p.max.y <= y + s.step || p.min.y >= y + s.height) return std::nullopt;
    return low;
}

}  // namespace

void Mesh::Impl::explain(Path& path, Vec3 from, Vec3 to) {
    if (!seen) return;
    // First the way there would be without doors and crates: what of them stands on it is the answer.
    auto without = std::make_shared<Pieces>();
    for (const Piece& p : *seen)
        if (!p.movable) without->push_back(p);
    std::vector<Vec3> way;
    bool only_movable = false;
    if (without->size() != seen->size()) {
        if (!bare) bare = std::make_unique<Mesh>(size, jobs);
        const Pieces* before = bare->impl_->seen.get();
        const bool same = before && std::ranges::equal(*before, *without, {}, &Piece::signature, &Piece::signature);
        if (!same) bare->set(without);
        const Found found = bare->impl_->find(from, to);
        if (found.reason == Reason::none) way = bare->impl_->straight(found), only_movable = true;
    }
    if (way.empty()) way = {path.nearest.value_or(from), to};
    float walked = 0;
    std::vector<std::pair<float, EntityId>> hits;
    for (const Piece& p : *seen) {
        if ((only_movable && !p.movable) || !counts(p, size)) continue;
        walked = 0;
        for (std::size_t i = 0; i + 1 < way.size(); ++i) {
            const float length = flat_distance(way[i], way[i + 1]);
            if (const auto at = in_way(p, way[i], way[i + 1], size)) {
                hits.emplace_back(walked + *at * length, p.id);
                break;
            }
            walked += length;
        }
    }
    std::ranges::sort(hits);
    for (std::size_t i = 0; i < std::min<std::size_t>(hits.size(), 3); ++i) path.blocked_by.push_back(hits[i].second);
    if (!path.blocked_by.empty() && path.reason == Reason::gap) path.reason = Reason::blocked;
}

Path Mesh::path(Vec3 from, Vec3 to) {
    Impl& m = *impl_;
    const Impl::Found found = m.find(from, to);
    Path out;
    out.reason = found.reason;
    out.points = m.straight(found);
    for (std::size_t i = 0; i + 1 < out.points.size(); ++i)
        out.length += std::hypot(out.points[i + 1].x - out.points[i].x, out.points[i + 1].y - out.points[i].y, out.points[i + 1].z - out.points[i].z);
    out.found = found.reason == Reason::none && !out.points.empty();
    if (!out.found) {
        if (!out.points.empty()) out.nearest = out.points.back();
        if (found.reason != Reason::no_ground_at_from) m.explain(out, from, to);
    }
    return out;
}

const Size& Mesh::size() const { return impl_->size; }
std::uint64_t Mesh::version() const { return impl_->version; }
std::size_t Mesh::tiles() const {
    std::size_t n = 0;
    const dtNavMesh& mesh = *impl_->mesh;
    for (int i = 0; i < mesh.getMaxTiles(); ++i) n += mesh.getTile(i)->header ? 1u : 0u;
    return n;
}
std::uint64_t Mesh::tiles_built() const { return impl_->built; }
bool Mesh::overflowed() const { return impl_->overflow; }

}  // namespace aether::navigation
