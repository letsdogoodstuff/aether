// The voxels of a list of strokes. A sample holds the distance to the surface, below 0 inside the ground, and the
// material there. Strokes are applied in order; each changes only the samples in its own range, so that applying one on
// top of what is there and building the whole list again come to the same.

#include <cstring>
#include <limits>

#include "field_impl.h"

namespace aether::terrain {
namespace {

constexpr float kReach = 6;  // metres above and below its height that flatten works on

float smin(float a, float b, float k) {
    if (k <= 0) return std::min(a, b);
    const float h = std::clamp(0.5f + 0.5f * (b - a) / k, 0.0f, 1.0f);
    return b + (a - b) * h - k * h * (1 - h);
}
float smax(float a, float b, float k) { return -smin(-a, -b, k); }

Range range_of(const Field::Impl& f, const Stroke& s) {
    const float cell = f.settings.cell;
    Box box = box_of(s.shape, f.settings.min.y);
    float margin = s.blend + s.rough + 2 * cell;
    if (s.op == Op::flatten) {
        const bool along = s.shape.kind == ShapeKind::path || s.shape.kind == ShapeKind::trench;
        float low = level_of(s.shape, {}).height, high = low;
        if (along) {
            low = high = s.shape.points.front().y;
            for (const Vec3& p : s.shape.points) low = std::min(low, p.y), high = std::max(high, p.y);
        }
        box.min.y = low - kReach;
        box.max.y = high + kReach;
    }
    const float lo[3]{box.min.x - margin, box.min.y - margin, box.min.z - margin}, hi[3]{box.max.x + margin, box.max.y + margin, box.max.z + margin};
    const float origin[3]{f.settings.min.x, f.settings.min.y, f.settings.min.z};
    Range out;
    for (int a = 0; a < 3; ++a) {
        const auto last = static_cast<float>(f.samples[a] - 1);
        out.lo[a] = static_cast<int>(std::clamp(std::ceil((lo[a] - origin[a]) / cell), 0.0f, last + 1));
        out.hi[a] = static_cast<int>(std::clamp(std::floor((hi[a] - origin[a]) / cell), -1.0f, last));
    }
    return out;
}

Range block_range(const Field::Impl& f, std::uint32_t index) {
    const int i = static_cast<int>(index), x = i % f.blocks[0], y = i / f.blocks[0] % f.blocks[1], z = i / (f.blocks[0] * f.blocks[1]);
    Range out{{x * kBlock, y * kBlock, z * kBlock}, {}};
    const int at[3]{x, y, z};
    for (int a = 0; a < 3; ++a) out.hi[a] = std::min(at[a] * kBlock + kBlock, f.samples[a]) - 1;
    return out;
}

template <class F>
void for_blocks(const Field::Impl& f, const Range& r, F&& fn) {
    if (r.empty()) return;
    for (int z = r.lo[2] / kBlock; z <= r.hi[2] / kBlock; ++z)
        for (int y = r.lo[1] / kBlock; y <= r.hi[1] / kBlock; ++y)
            for (int x = r.lo[0] / kBlock; x <= r.hi[0] / kBlock; ++x) fn(f.block_index(x, y, z));
}

// What a later erase takes from stroke `of`.
struct Erasing {
    std::size_t of;
    std::vector<std::size_t> by;
};

std::vector<std::size_t> erases_of(const std::vector<Stroke>& strokes, std::size_t of, std::size_t count) {
    std::vector<std::size_t> out;
    for (std::size_t i = of + 1; i < count; ++i)
        if (strokes[i].op == Op::erase && (strokes[i].tag.empty() || strokes[i].tag == strokes[of].tag)) out.push_back(i);
    return out;
}

// One stroke on the samples of one block that it may change. `now` starts as the block before this pass; smooth reads
// the field, which stays as it was until the whole pass is done.
void apply(const Field::Impl& f, const Stroke& s, const Range& range, const std::vector<std::size_t>& erases, const Range& block, Block& now) {
    const Range r = range.with(block);
    if (r.empty()) return;
    const float cell = f.settings.cell, far = f.far;
    const float blend = std::clamp(s.blend, 0.0f, far);
    const Vec3 low{f.settings.min.x + cell / 2, f.settings.min.y + cell / 2, f.settings.min.z + cell / 2};
    const Vec3 top = f.position(f.samples[0] - 1, f.samples[1] - 1, f.samples[2] - 1);
    const Vec3 high{top.x - cell / 2, top.y - cell / 2, top.z - cell / 2};
    const float reach = s.blend + s.rough + 2 * cell;
    for (int z = r.lo[2]; z <= r.hi[2]; ++z)
        for (int y = r.lo[1]; y <= r.hi[1]; ++y)
            for (int x = r.lo[0]; x <= r.hi[0]; ++x) {
                const Vec3 p = f.position(x, y, z);
                const std::size_t at = Field::Impl::within(x, y, z);
                const float d = now.d[at];
                float next = d;
                std::uint8_t material = now.m[at];
                const auto mine = static_cast<std::uint8_t>(std::max(s.material, 0));
                // How far p is outside the shape of an erase that takes this away: what is within a cell of it is cut.
                float cut = std::numeric_limits<float>::max();
                for (const std::size_t i : erases) cut = std::min(cut, distance(f.strokes[i].shape, p, f.settings.min.y));
                if (s.op == Op::flatten) {
                    const Level level = level_of(s.shape, p);
                    const float wide = std::max(blend, cell);
                    float w = level.outside <= 0 ? 1.0f : 1 - smooth01(level.outside / wide);
                    w *= 1 - smooth01(std::abs(p.y - level.height) - (kReach - 1));
                    if (cut <= 0 || w <= 0) continue;
                    const float target = std::clamp(p.y - level.height, -far, far);
                    next = d + (target - d) * w;
                    if (s.material >= 0 && next < cell && target < cell && w > 0.5f) material = mine;
                } else {
                    float q = distance(s.shape, p, f.settings.min.y);
                    if (q >= reach) continue;
                    if (s.rough != 0) q += s.rough * fbm3(p.x * 0.55f, p.y * 0.55f, p.z * 0.55f, s.seed);
                    if (cut < cell) q = std::max(q, -cut);
                    if (q >= far) continue;
                    switch (s.op) {
                        case Op::add:
                            next = smin(d, q, blend);
                            if (q < cell && q <= d + cell / 2) material = mine;
                            break;
                        case Op::subtract:
                            next = smax(d, -q, blend);
                            if (s.material >= 0 && q < cell && -q >= d - cell / 2) material = mine;
                            break;
                        case Op::paint:
                            if (q <= 0 && d < cell) material = mine;
                            break;
                        case Op::smooth: {
                            if (q >= 0 || cut <= 0) continue;
                            float sum = 0;
                            for (int k = -1; k <= 1; ++k)
                                for (int j = -1; j <= 1; ++j)
                                    for (int i = -1; i <= 1; ++i) sum += f.d(x + i, y + j, z + k);
                            next = d + (sum / 27 - d) * std::clamp(s.strength, 0.0f, 1.0f) * smooth01(-q / std::max(blend, cell));
                            break;
                        }
                        case Op::flatten:
                        case Op::erase: continue;
                    }
                }
                if (next != d) {
                    // Closed at the bounds: nothing solid on the outermost samples.
                    const float outside = std::max({low.x - p.x, p.x - high.x, low.y - p.y, p.y - high.y, low.z - p.z, p.z - high.z});
                    next = std::clamp(std::max(next, outside), -far, far);
                }
                now.d[at] = next;
                now.m[at] = next < far ? material : std::uint8_t{0};
            }
}

void parallel(JobSystem* jobs, std::size_t count, const std::function<void(std::size_t)>& fn) {
    if (jobs && count > 1) {
        // Only std::bad_alloc could come out of it, which ends the process anyway.
        static_cast<void>(jobs->parallel_for(count, 1, [&](std::size_t a, std::size_t b) {
            for (std::size_t i = a; i < b; ++i) fn(i);
        }));
    } else {
        for (std::size_t i = 0; i < count; ++i) fn(i);
    }
}

// The strokes [first, last) on the blocks that `only` marks (all if empty), with the erases among the first `count`.
void run(Field::Impl& f, std::size_t first, std::size_t last, std::size_t count, const std::vector<char>& only, JobSystem* jobs) {
    std::vector<std::vector<std::size_t>> of_block(f.cells.size()), erases(last - first);
    std::vector<std::uint32_t> touched;
    for (std::size_t from = first; from < last;) {
        // Strokes that only read their own sample go in one pass; smooth reads around it and needs one to itself.
        std::size_t to = from + 1;
        if (f.strokes[from].op != Op::smooth)
            while (to < last && f.strokes[to].op != Op::smooth) ++to;
        for (std::size_t i = from; i < to; ++i) {
            if (f.strokes[i].op == Op::erase) continue;
            erases[i - first] = erases_of(f.strokes, i, count);
            for_blocks(f, f.ranges[i], [&](std::uint32_t b) {
                if (!only.empty() && !only[b]) return;
                if (of_block[b].empty()) touched.push_back(b);
                of_block[b].push_back(i);
            });
        }
        std::vector<BlockPtr> made(touched.size());
        parallel(jobs, touched.size(), [&](std::size_t n) {
            const std::uint32_t b = touched[n];
            auto next = std::make_shared<Block>();
            if (f.cells[b]) *next = *f.cells[b];
            else next->d.fill(f.far), next->m.fill(0);
            const Range range = block_range(f, b);
            for (const std::size_t i : of_block[b]) apply(f, f.strokes[i], f.ranges[i], erases[i - first], range, *next);
            if (std::ranges::any_of(next->d, [&](float d) { return d < f.far; })) made[n] = std::move(next);
        });
        for (std::size_t n = 0; n < touched.size(); ++n) f.cells[touched[n]] = std::move(made[n]), of_block[touched[n]].clear();
        touched.clear();
        from = to;
    }
}

// The blocks that have to be built again from the list when the samples of `changed` may differ: what a smooth stroke
// reads must be built with what it writes.
std::vector<char> region_of(const Field::Impl& f, const std::vector<Range>& changed, const std::vector<Stroke>& strokes, const std::vector<Range>& ranges) {
    std::vector<char> region(f.cells.size(), 0);
    for (const Range& r : changed) for_blocks(f, r, [&](std::uint32_t b) { region[b] = 1; });
    for (bool grew = true; grew;) {
        grew = false;
        for (std::size_t i = 0; i < strokes.size(); ++i) {
            if (strokes[i].op != Op::smooth) continue;
            Range r = ranges[i];
            if (r.empty()) continue;
            bool meets = false;
            for_blocks(f, r, [&](std::uint32_t b) { meets = meets || region[b]; });
            if (!meets) continue;
            for (int a = 0; a < 3; ++a) r.lo[a] = std::max(r.lo[a] - 1, 0), r.hi[a] = std::min(r.hi[a] + 1, f.samples[a] - 1);
            for_blocks(f, r, [&](std::uint32_t b) {
                if (!region[b]) region[b] = 1, grew = true;
            });
        }
    }
    return region;
}

// Builds the marked blocks again from the first `count` strokes.
void rebuild(Field::Impl& f, const std::vector<char>& region, std::size_t count, JobSystem* jobs) {
    for (std::size_t b = 0; b < region.size(); ++b)
        if (region[b]) f.cells[b].reset();
    run(f, 0, count, count, region, jobs);
}

// How the list `next` differs from the one that is there.
struct Change {
    std::size_t same = 0;   // strokes at the start
    std::size_t tail = 0;   // and at the end
};
Change change_of(const std::vector<Stroke>& was, const std::vector<Stroke>& next) {
    Change out;
    const std::size_t least = std::min(was.size(), next.size());
    while (out.same < least && was[out.same] == next[out.same]) ++out.same;
    while (out.tail < least - out.same && was[was.size() - 1 - out.tail] == next[next.size() - 1 - out.tail]) ++out.tail;
    return out;
}

std::uint64_t samples_in(const Field::Impl& f, const std::vector<char>& region, const Range& range) {
    std::uint64_t n = 0;
    for_blocks(f, range, [&](std::uint32_t b) {
        if (region[b]) n += range.with(block_range(f, b)).count();
    });
    return n;
}

}  // namespace

Field::Field(std::unique_ptr<Impl> impl) : impl_(std::move(impl)) {}
Field::Field(Field&&) noexcept = default;
Field& Field::operator=(Field&&) noexcept = default;
Field::~Field() = default;

Field Field::clone() const { return Field(std::make_unique<Impl>(*impl_)); }

Result<void> Field::check(const Settings& settings) {
    if (!(settings.cell >= kLeastCell && settings.cell <= kMostCell))
        return fail(ErrorCode::invalid_value, "a cell is 0.25 to 2 m", "cell");
    const float size[3]{settings.max.x - settings.min.x, settings.max.y - settings.min.y, settings.max.z - settings.min.z};
    std::uint64_t total = 1;
    for (const float one : size) {
        if (!(one >= 2 * settings.cell && one <= 4096))
            return fail(ErrorCode::invalid_value, "the bounds are at least two cells and at most 4096 m along each axis", "max");
        total *= static_cast<std::uint64_t>(std::ceil(one / settings.cell - 0.001f)) + 1;
    }
    if (total > kMostSamples) return fail(ErrorCode::limit_exceeded, "the bounds hold more than 32 million samples: larger cells, or smaller bounds", "cell");
    return {};
}

Result<Field> Field::create(const Settings& settings, std::vector<Material> materials) {
    if (auto ok = check(settings); !ok) return fail(std::move(ok.error()));
    if (materials.size() > kMostMaterials) return fail(ErrorCode::limit_exceeded, "a terrain has at most 16 materials", "materials");
    auto f = std::make_unique<Impl>();
    f->settings = settings;
    f->materials = std::move(materials);
    if (f->materials.empty()) f->materials.push_back({.name = "ground"});
    f->far = std::max(2.0f, 4 * settings.cell);
    const float size[3]{settings.max.x - settings.min.x, settings.max.y - settings.min.y, settings.max.z - settings.min.z};
    for (int a = 0; a < 3; ++a) {
        f->samples[a] = static_cast<int>(std::ceil(size[a] / settings.cell - 0.001f)) + 1;
        f->blocks[a] = (f->samples[a] + kBlock - 1) / kBlock;
    }
    f->cells.resize(static_cast<std::size_t>(f->blocks[0]) * static_cast<std::size_t>(f->blocks[1]) * static_cast<std::size_t>(f->blocks[2]));
    return Field(std::move(f));
}

std::uint64_t Field::work(std::span<const Stroke> was_given, std::span<const Stroke> next_given) const {
    const Impl& f = *impl_;
    const std::vector<Stroke> was(was_given.begin(), was_given.end()), next(next_given.begin(), next_given.end());
    const Change change = change_of(was, next);
    std::vector<Range> ranges;
    for (const Stroke& s : next) ranges.push_back(range_of(f, s));
    std::uint64_t n = 0;
    if (change.same == was.size()) {
        for (std::size_t i = change.same; i < next.size(); ++i) {
            if (next[i].op != Op::erase) {
                n += ranges[i].count() * (next[i].op == Op::smooth ? 4 : 1);
                continue;
            }
            const std::vector<char> region = region_of(f, {ranges[i]}, {next.begin(), next.begin() + static_cast<std::ptrdiff_t>(i)}, ranges);
            for (std::size_t j = 0; j < i; ++j)
                if (next[j].op != Op::erase) n += samples_in(f, region, ranges[j]) * (next[j].op == Op::smooth ? 4 : 1);
        }
        return n;
    }
    std::vector<Range> changed;
    for (std::size_t i = change.same; i + change.tail < was.size(); ++i) changed.push_back(range_of(f, was[i]));
    for (std::size_t i = change.same; i + change.tail < next.size(); ++i) changed.push_back(ranges[i]);
    const std::vector<char> region = region_of(f, changed, next, ranges);
    for (std::size_t i = 0; i < next.size(); ++i)
        if (next[i].op != Op::erase) n += samples_in(f, region, ranges[i]) * (next[i].op == Op::smooth ? 4 : 1);
    return n;
}

std::vector<std::uint32_t> Field::set(std::vector<Stroke> strokes, JobSystem* jobs) {
    Impl& f = *impl_;
    const Change change = change_of(f.strokes, strokes);
    const std::size_t was = f.strokes.size(), count = strokes.size();
    if (change.same == was && was == count) return {};
    const std::vector<BlockPtr> before = f.cells;
    std::vector<Range> ranges;
    for (const Stroke& s : strokes) ranges.push_back(range_of(f, s));
    const bool appended = change.same == was;
    const bool undone = change.same == count && !f.history.empty() && f.history.front().before <= count;
    if (appended) {
        f.strokes = std::move(strokes);
        f.ranges = std::move(ranges);
        // The latest strokes go one at a time and leave what was there before them; the rest all at once.
        const std::size_t single = std::max(was, count > kUndo ? count - kUndo : std::size_t{0});
        if (single > was) {
            std::vector<Range> erased;
            for (std::size_t i = was; i < single; ++i)
                if (f.strokes[i].op == Op::erase) erased.push_back(f.ranges[i]);
            // With an erase among them, its range is built again from the list; the new strokes then go on the rest.
            if (erased.empty()) {
                run(f, was, single, single, {}, jobs);
            } else {
                for (std::size_t i = was; i < single; ++i) erased.push_back(f.ranges[i]);
                rebuild(f, region_of(f, erased, {f.strokes.begin(), f.strokes.begin() + static_cast<std::ptrdiff_t>(single)}, f.ranges), single, jobs);
            }
            f.history.clear();
        }
        for (std::size_t i = single; i < count; ++i) {
            const std::vector<BlockPtr> held = f.cells;
            if (f.strokes[i].op == Op::erase)
                rebuild(f, region_of(f, {f.ranges[i]}, {f.strokes.begin(), f.strokes.begin() + static_cast<std::ptrdiff_t>(i)}, f.ranges), i + 1, jobs);
            else
                run(f, i, i + 1, i + 1, {}, jobs);
            Step step{.before = i, .old = {}};
            for (std::size_t b = 0; b < held.size(); ++b)
                if (held[b] != f.cells[b]) step.old.emplace_back(static_cast<std::uint32_t>(b), held[b]);
            f.history.push_back(std::move(step));
            if (f.history.size() > kUndo) f.history.pop_front();
        }
    } else if (undone) {
        while (!f.history.empty() && f.history.back().before >= count) {
            for (auto& [b, old] : f.history.back().old) f.cells[b] = std::move(old);
            f.history.pop_back();
        }
        f.strokes = std::move(strokes);
        f.ranges = std::move(ranges);
    } else {
        std::vector<Range> changed;
        for (std::size_t i = change.same; i + change.tail < was; ++i) changed.push_back(f.ranges[i]);
        for (std::size_t i = change.same; i + change.tail < count; ++i) changed.push_back(ranges[i]);
        f.strokes = std::move(strokes);
        f.ranges = std::move(ranges);
        rebuild(f, region_of(f, changed, f.strokes, f.ranges), count, jobs);
        f.history.clear();
    }

    // Which samples really differ, and with them which pieces.
    const std::array<std::uint32_t, 3> pieces = this->pieces();
    std::vector<char> dirty(static_cast<std::size_t>(pieces[0]) * pieces[1] * pieces[2], 0);
    for (std::size_t b = 0; b < before.size(); ++b) {
        if (before[b] == f.cells[b]) continue;
        const Range block = block_range(f, static_cast<std::uint32_t>(b));
        Range differ{{block.hi[0], block.hi[1], block.hi[2]}, {block.lo[0], block.lo[1], block.lo[2]}};
        const Block *a = before[b].get(), *c = f.cells[b].get();
        for (int z = block.lo[2]; z <= block.hi[2]; ++z)
            for (int y = block.lo[1]; y <= block.hi[1]; ++y)
                for (int x = block.lo[0]; x <= block.hi[0]; ++x) {
                    const std::size_t at = Impl::within(x, y, z);
                    if ((a ? a->d[at] : f.far) == (c ? c->d[at] : f.far) && (a ? a->m[at] : 0) == (c ? c->m[at] : 0)) continue;
                    const int p[3]{x, y, z};
                    for (int k = 0; k < 3; ++k) differ.lo[k] = std::min(differ.lo[k], p[k]), differ.hi[k] = std::max(differ.hi[k], p[k]);
                }
        if (differ.empty()) {
            f.cells[b] = before[b];
            continue;
        }
        // A piece reads two samples past its cells.
        int from[3]{}, to[3]{};
        for (int k = 0; k < 3; ++k) {
            from[k] = std::max(differ.lo[k] - 2, 0) / kPiece;
            to[k] = std::min((differ.hi[k] + 1) / kPiece, static_cast<int>(pieces[static_cast<std::size_t>(k)]) - 1);
        }
        for (int z = from[2]; z <= to[2]; ++z)
            for (int y = from[1]; y <= to[1]; ++y)
                for (int x = from[0]; x <= to[0]; ++x)
                    dirty[static_cast<std::size_t>(x) + pieces[0] * (static_cast<std::size_t>(y) + pieces[1] * static_cast<std::size_t>(z))] = 1;
    }
    std::vector<std::uint32_t> out;
    for (std::size_t i = 0; i < dirty.size(); ++i)
        if (dirty[i]) out.push_back(static_cast<std::uint32_t>(i));
    return out;
}

std::span<const Stroke> Field::strokes() const { return impl_->strokes; }
std::span<const Material> Field::materials() const { return impl_->materials; }
const Settings& Field::settings() const { return impl_->settings; }

std::array<std::uint32_t, 3> Field::pieces() const {
    std::array<std::uint32_t, 3> out{};
    for (std::size_t a = 0; a < 3; ++a) out[a] = static_cast<std::uint32_t>((impl_->samples[a] - 1 + kPiece - 1) / kPiece);
    return out;
}

std::uint64_t Field::hash() const {
    const Impl& f = *impl_;
    std::uint64_t h = 1469598103934665603ull;
    const auto take = [&](std::uint32_t v) { h = (h ^ v) * 1099511628211ull; };
    for (int z = 0; z < f.samples[2]; ++z)
        for (int y = 0; y < f.samples[1]; ++y)
            for (int x = 0; x < f.samples[0]; ++x) {
                const float d = f.d(x, y, z);
                std::uint32_t bits = 0;
                std::memcpy(&bits, &d, sizeof bits);
                take(bits);
                take(f.m(x, y, z));
            }
    return h;
}

std::size_t Field::bytes() const {
    std::size_t n = 0;
    for (const BlockPtr& b : impl_->cells) n += b ? sizeof(Block) : 0;
    for (const Step& s : impl_->history)
        for (const auto& [b, old] : s.old) n += old && old != impl_->cells[b] ? sizeof(Block) : 0;
    return n;
}

}  // namespace aether::terrain
