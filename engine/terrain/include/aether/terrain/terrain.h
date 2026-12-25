#pragma once

// Editable voxel terrain. A terrain is a list of strokes; the voxels are a cache of them, and the same list gives the
// same voxels on every machine and with any number of threads. Lengths are metres, in the terrain's own space.
//
// This is what game code in C++ uses; the terrain.* commands are a thin layer on it. Threads: every const function of
// Field may run on any number of threads at once, as long as none runs set() or assigns to the field at that time (the
// engine changes a terrain only between ticks).

#include <array>
#include <cstdint>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "aether/core/error.h"
#include "aether/core/jobs.h"
#include "aether/core/json.h"
#include "aether/core/math.h"
#include "aether/terrain/ground.h"

namespace aether::terrain {

enum class Op : std::uint8_t { add, subtract, smooth, paint, flatten, erase };
enum class ShapeKind : std::uint8_t { ground, box, sphere, path, hill, prism, trench };

struct Shape {
    friend bool operator==(const Shape&, const Shape&) = default;
    ShapeKind kind = ShapeKind::box;
    Vec3 min{}, max{};  // box; ground: the rectangle in x and z
    Vec3 center{};      // sphere, hill (its foot)
    float radius = 1;   // sphere, hill, path
    float height = 0;   // ground, hill; trench: how far up it cuts, 0: all the way
    float round = 0;    // box, prism
    float relief = 0, scale = 12;        // ground
    float plateau = 0;                   // hill: the flat part of the radius, 0 to 0.95
    float bottom = 0, top = 1;           // prism
    float batter = 0, wobble = 0;        // prism: inset per metre of height; how far the outline wanders
    float width = 1, flare = 0;          // trench: of the floor; more width per metre of height
    bool flat = false;                   // path: a flat floor
    std::vector<Vec3> points;            // path, trench; prism: x and z
    std::vector<float> radii;            // path: one per point, instead of radius
};

struct Stroke {
    friend bool operator==(const Stroke&, const Stroke&) = default;
    Op op = Op::add;
    Shape shape;
    int material = -1;    // into the terrain's materials; -1: subtract and smooth keep what is there
    float blend = 0.3f;   // metres over which it runs into what is there
    float rough = 0;      // metres of noise on its surface
    float strength = 0.5f;  // smooth
    std::uint32_t seed = 0;
    std::string tag;      // erase takes away what earlier strokes of its tag did inside its shape
};

struct Material {
    std::string name;
    std::array<float, 3> color{0.5f, 0.5f, 0.5f}, color2{0.5f, 0.5f, 0.5f};  // mottled between the two
    float roughness = 0.9f;
    std::array<float, 3> emissive{};
    // Set by `kind`, `scale`, `grain`, `strata` or `bump`: the terrain is then painted pixel by pixel (ground.h). Its
    // colours and roughness are the ones above.
    std::optional<GroundLayer> pattern{};
};

struct Settings {
    Vec3 min{}, max{16, 8, 16};
    float cell = 0.5f;
    std::uint32_t seed = 0;
};

constexpr float kLeastCell = 0.25f, kMostCell = 2;
constexpr std::uint64_t kMostSamples = 32'000'000;
constexpr std::size_t kMostStrokes = 4096, kMostPoints = 64, kMostMaterials = 16;
constexpr int kPiece = 32;  // cells a side

Result<Material> parse_material(const Json& given, const std::string& path);
// `materials` are named by the strokes. A stroke without a seed takes one from `seed` and what it says, so that taking
// another stroke out of the list does not change its noise.
Result<Stroke> parse_stroke(const Json& given, std::span<const Material> materials, std::uint32_t seed, const std::string& path);

// One mesh piece, in the terrain's space. Its triangles are grouped by the material that weighs most.
struct Piece {
    struct Group {
        std::uint32_t first = 0, count = 0;  // of indices
        int material = 0;
    };
    std::vector<Vec3> positions, normals;
    std::vector<std::array<float, 4>> colors;
    // Of a terrain with a pattern: how much of each of `layers` a vertex is, and there is one group and white `colors`.
    std::vector<std::array<std::uint8_t, kMostLayers>> weights;
    std::vector<int> layers;  // materials of the terrain, the ones that weigh most in this piece
    std::vector<std::uint32_t> indices;
    std::vector<Group> groups;
};

struct Hit {
    float distance = 0;
    Vec3 point{}, normal{};
    int material = 0;
};

class Field {
public:
    // Fails on bounds or a cell that are out of the limits above.
    static Result<Field> create(const Settings& settings, std::vector<Material> materials);
    static Result<void> check(const Settings& settings);  // what create() would refuse of them
    // A field with the same strokes and voxels, to change while this one is still read. Cheap: the two share every
    // block of voxels that neither has changed.
    Field clone() const;
    Field(Field&&) noexcept;
    Field& operator=(Field&&) noexcept;
    ~Field();

    // The strokes, in order. What is the same as before is kept: appended strokes are applied to what is there, and
    // taking the latest ones away again restores what was there before them (the last kUndo of them). Any other change
    // is built again from the list: where it touches, or all of it if a smooth stroke is in the way.
    // Returns the pieces whose mesh may have changed, ascending. `jobs` may be null.
    std::vector<std::uint32_t> set(std::vector<Stroke> strokes, JobSystem* jobs);
    static constexpr std::size_t kUndo = 32;

    // Samples that set() would compute to go from the list `was` to the list `next`, counted from the two lists and the
    // bounds alone: the same on every machine, whatever this field holds.
    std::uint64_t work(std::span<const Stroke> was, std::span<const Stroke> next) const;

    std::span<const Stroke> strokes() const;
    std::span<const Material> materials() const;
    const Settings& settings() const;

    std::array<std::uint32_t, 3> pieces() const;  // along x, y, z; piece i is x + y * nx + z * nx * ny
    Piece mesh(std::uint32_t piece) const;        // empty where there is no surface; reading only, on any thread

    float density(Vec3 p) const;  // below 0 inside the ground; trilinear
    bool solid(Vec3 p) const { return density(p) < 0; }
    int material_at(Vec3 p) const;
    Vec3 normal(Vec3 p) const;
    // The floors of the column at x, z, from the highest down.
    std::vector<float> surfaces(float x, float z) const;
    std::optional<float> height_below(Vec3 p) const;  // the highest floor that is not above p.y
    std::optional<Hit> ray(Vec3 origin, Vec3 direction, float max_distance) const;

    // The same for many points in one call. Each answers as many as the shorter span holds.
    void heights_below(std::span<const Vec3> points, std::span<float> out) const;  // NaN: no floor below
    void solid(std::span<const Vec3> points, std::span<std::uint8_t> out) const;
    void materials_at(std::span<const Vec3> points, std::span<std::int32_t> out) const;
    struct Ray {
        Vec3 origin{}, direction{};
    };
    void rays(std::span<const Ray> rays, float max_distance, std::span<std::optional<Hit>> out) const;
    // The material of a name, to make strokes with; nothing: the terrain has none of it.
    std::optional<int> material(std::string_view name) const;

    std::uint64_t hash() const;  // of every sample and material, to compare two
    std::size_t bytes() const;   // what the voxels and the kept undo steps take

    struct Impl;

private:
    explicit Field(std::unique_ptr<Impl> impl);
    std::unique_ptr<Impl> impl_;
};

}  // namespace aether::terrain
