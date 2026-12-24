// The irradiance cache: a hash table of small surface cells in world space, keyed by position, size level and the side
// the surface faces. The level grows with the distance from the eye. A cell stores the light arriving there, averaged over the points rays hit inside it. Reflectance
// is not part of it; whoever reads it multiplies by the albedo found at the hit.
//
// Life of a cell: a ray hit calls `touch`, which finds or inserts it and leaves a sample point. `manage` (gi_cache_manage)
// drops cells nobody touched for a while and picks a fixed number for lighting, oldest first. `light` (gi_cache_light)
// traces rays from their sample points and updates the average.
//
// Who keeps a cell alive: rays that matter to the image stamp cells with the current frame, rays of cells only with the stamp of
// the cell they come from. Otherwise cells would keep each other alive. A single ray that gets inside a closed solid, as
// happens where books touch, would fill it with cells that light each other forever.
//
// Thin walls: a cell can straddle a wall that is thinner than the cell. With every update the lighting pass sends one ray along
// the surface to the cell's edge, and with the first four of them, to its four sides: no wall from one side to another is missed,
// and one that cuts off a corner only if that is small. A cell where such a ray ever hit something is crowded, and one where many
// passed is clear.
// A sample point that cannot see the one before it is behind a wall too.
// Sample points are kept exactly, a little back along the ray that found them. A point beside a wall that is rounded or left on
// the surface can end up inside the wall. Its rays then see the wall's other side from within, and one such cell is enough to
// fill the whole wall with cells that carry light through it.
// Unless a cell is clear, whoever wants to read it first checks that the point being lit can be seen (gi.slang, trace_light).
// If not, the cell is marked split, and points in it use cells of half the size.
module gi_cache;
import atomic;
import gi_math;

public static const uint kSlots = 16;         // per bucket, as in gpu_types.h; a lookup reads one bucket, 64 bytes, and nothing else
public static const uint kNoCell = ~0u;
public static const uint kUnlit = 1u << 31;   // on the number of a cell, see `cell_at` in gi.slang
public static const uint kBaseLevel = 3;      // levels below it exist only inside split cells
public static const uint kSmallestLevel = 2;  // books and leaves split cells too, so going further costs many cells
public static const uint kMaxLevel = 15;
public static const uint kValid = 1, kSplit = 2, kCrowded = 4;
public static const uint kPassed = 8, kPassedMask = 15 * kPassed;  // counts rays along the surface that met nothing
public static const uint kClearAfter = 8;                          // of them
public static const uint kAge = 128, kAgeMask = 15 * kAge;          // counts updates. The flags travel as a half float, which holds 11 bits
public static const uint kSettledAfter = 12;                       // of them
// Frames without use after which a cell may have to make room, see `make_room`. Not below GiSettings::active_frames: a cell that is still lit would go.
public static const uint kSpared = 32;
public static const uint kLinks = 16;
public static const uint kHistory = 4;

public struct Cache
{
    public RWStructuredBuffer<uint> tags;       // checksum of the key, 0: empty
    public RWStructuredBuffer<uint2> keys;
    public RWStructuredBuffer<uint> touched;    // stamp: the frame in which it last mattered to the image, * 2, + 1 if a screen probe sees it
    public RWStructuredBuffer<uint> updated;    // frame of the last lighting update, 0: never
    public RWStructuredBuffer<uint4> points;    // 2 per cell: the point being lit, and the newest hit. Position, not rounded, and normal
    public RWStructuredBuffer<uint2> light;     // what rays read. half4: irradiance / pi, flags
    public RWStructuredBuffer<uint> counters;   // see kCount*
    public RWStructuredBuffer<float4> history;  // kHistory per cell, for the lighting pass and gi_lookup, see gi_cache_light
    public RWStructuredBuffer<uint4> links;     // kLinks per cell, likewise
    public RWStructuredBuffer<uint> lots;       // the highest lot drawn for the cell since the last `scan`, see `touch`. After those of
                                                // all cells, for each: how often its place in the table was given up, see `link_to` (12 bits),
                                                // `renewing` (4) and `times_lit` (16)
    public float4 eye;                         // w: size of a kBaseLevel cell in metres
    public float level_distance;                // up to here kBaseLevel is used; every doubling adds a level
    public uint bucket_mask;
    public uint frame;                          // starts at 1
    public uint pad;

    public float size_of(uint level) { return eye.w * exp2(float(level) - float(kBaseLevel)); }
    public uint level_at(float3 p)
    {
        float ratio = length(p - eye.xyz) / level_distance;
        return ratio <= 1 ? kBaseLevel : min(kMaxLevel, kBaseLevel + uint(ceil(log2(ratio))));
    }
    // 17 bits per coordinate, 4 for the level, 3 for the side.
    public uint2 key_of(float3 p, float3 n, uint level)
    {
        float3 a = abs(n);
        uint axis = a.x >= a.y && a.x >= a.z ? 0 : a.y >= a.z ? 1 : 2;
        uint side = axis * 2 + (n[axis] < 0 ? 1 : 0);
        // Surfaces often lie exactly on cell boundaries. Moving away from the surface avoids flipping between two cells.
        float size = size_of(level);
        uint3 c = uint3(int3(floor(p / size + n * 0.2))) & 0x1FFFF;
        return uint2(c.x | c.y << 17, c.y >> 15 | c.z << 2 | level << 19 | side << 23);
    }
    public static uint level_of(uint2 key) { return key.y >> 19 & 15; }
    public static uint axis_of(uint2 key) { return (key.y >> 23) / 2; }  // the one its surfaces face along
    public float3 corner_of(uint2 key)  // of the cell
    {
        int3 c = int3(key.x & 0x1FFFF, key.x >> 17 | (key.y & 3) << 15, key.y >> 2 & 0x1FFFF);
        return float3((c << 15) >> 15) * size_of(level_of(key));
    }
    static uint tag_of(uint2 key) { return max(1u, hash(key.x ^ 0x9E3779B9u, key.y)); }
    uint bucket_of(uint2 key) { return (hash(key.y, key.x) & bucket_mask) * kSlots; }

    public uint find(uint2 key)
    {
        uint tag = tag_of(key), first = bucket_of(key);
        for (uint i = first; i < first + kSlots; ++i) if (tags[i] == tag) return i;
        return kNoCell;
    }
    // The cell of a full bucket that was unused longest will have to go, unless somebody asks for it before the next `scan`: that alone
    // gives cells up, so no light and no links are read while they change hands. One per bucket and frame. A split cell stays: the
    // small cells in it keep themselves alive, but not it.
    void make_room(uint first)
    {
        if (frame <= kSpared) return;
        uint oldest = kNoCell, since = (frame - kSpared) * 2, held;
        for (uint i = first; i < first + kSlots; ++i)
        {
            uint t = touched[i];
            if (t == 0 || tags[i] == 0) return;  // there is room, or there will be
            if (t < since && (flags(i) & kSplit) == 0) { since = t; oldest = i; }
        }
        if (oldest != kNoCell) InterlockedCompareExchange(touched[oldest], since, 0, held);
    }
    // kNoCell if the bucket is full, which is counted. The next frames have room for it.
    public uint find_or_insert(uint2 key)
    {
        uint found = find(key);
        if (found != kNoCell) return found;
        uint tag = tag_of(key), first = bucket_of(key);
        for (uint i = first; i < first + kSlots; ++i)
        {
            uint held = fill_empty(tags, i, tag);
            if (held == tag)
            {
                keys[i] = key;  // the same from every thread that comes here
                return i;
            }
            if (held == 0) break;  // going on could leave a second copy in the next place
        }
        InterlockedAdd(counters[kCountFull], 1);
        make_room(first);
        return kNoCell;
    }

    // The cell that holds the light at a surface point. Follows split cells down to smaller ones.
    public uint locate(float3 p, float3 n, bool insert)
    {
        uint2 key;
        return locate(p, n, insert, 0, key);
    }
    uint locate(float3 p, float3 n, bool insert, uint stamp, out uint2 key)
    {
        uint level = level_at(p);
        key = 0;
        for (int depth = 0; depth < int(kMaxLevel); ++depth)
        {
            key = key_of(p, n, level);
            uint cell = insert ? find_or_insert(key) : find(key);
            if (cell == kNoCell || level == 0 || (flags(cell) & kSplit) == 0) return cell;
            // A split cell holds the knowledge that there is a wall, so it must live as long as the cells in it.
            if (insert) keep(cell, stamp & ~1u);
            --level;
        }
        return kNoCell;
    }
    public uint stamp_now(bool from_probe) { return frame * 2 + (from_probe ? 1 : 0); }
    void keep(uint cell, uint stamp) { if (touched[cell] < stamp) InterlockedMax(touched[cell], stamp); }
    // Finds or inserts the cell, keeps it alive and offers the point as the next sample of its surface. All hits of a frame draw
    // lots for that, and those of probes go before those of cells. Taking the first or the last hit instead would not be fair:
    // rays run in the order of the image, so the same part of it would always decide, and light may vary a lot within a cell.
    public uint touch(float3 p, float3 n, bool from_probe) { return touch(p, n, stamp_now(from_probe)); }
    // `back`: where the ray came from, as a direction, or 0.
    public uint touch(float3 p, float3 n, uint stamp, float3 back = 0)
    {
        uint2 key;  // not keys[cell]: the thread that inserted the cell may not have written it yet
        uint cell = locate(p, n, true, stamp, key);
        if (cell == kNoCell) return cell;
        keep(cell, stamp);
        uint lot = hash(asuint(p.x), asuint(p.y), hash(asuint(p.z), frame)) >> 1 | stamp << 31 | 1, before = lots[cell];
        if (before < lot) InterlockedMax(lots[cell], lot, before);
        if (before < lot)
        {
            InterlockedMax(lots[cell], lot, before);  // a higher one may have come since, and its point must stay
            if (before == lot) points[cell * 2 + 1] = uint4(asuint(p + back * pull(p, key)), pack_normal(n));
        }
        return cell;
    }
    // Beside a wall the smallest error moves a point into it, and rays from there see the wall's other side from within. The ray
    // that hit the point came through free space, so a little back along it is a safe place.
    float pull(float3 p, uint2 key) { return min(1e-4 + 4e-5 * max(max(abs(p.x), abs(p.y)), abs(p.z)), size_of(level_of(key)) * 0.02); }
    // Of a cell: 0: the point being lit, 1: the newest hit.
    public float3 point_of(uint cell, uint which) { return asfloat(points[cell * 2 + which].xyz); }
    public float3 normal_of(uint cell, uint which) { return unpack_normal(points[cell * 2 + which].w); }

    // A reference to a cell that notices when the table has given its place to another one. It must be followed again before that
    // has happened 4096 times. Comparing keys by a checksum of 12 bits is not enough: one link in 4096 then takes light from
    // anywhere, also from behind a wall.
    public uint link_to(uint cell) { return cell == kNoCell ? kNoCell : cell | turn_of(cell) << 20; }
    uint turn_of(uint cell) { return lots[(bucket_mask + 1) * kSlots + cell] & 0xFFF; }
    // How often the cell was lit.
    // Its rays go by this and not by the frame. A cell that is lit every fourth frame would else put its new rays in the same places
    // among the remembered ones for as long as the rhythm lasts, and never renew the others. And only rays that follow each other
    // in the sequence are spread evenly over the hemisphere.
    public uint times_lit(uint cell) { return lots[(bucket_mask + 1) * kSlots + cell] >> 16; }
    public uint next_ray(uint cell, uint rays) { return times_lit(cell) * rays; }  // number of the first of its next `rays`
    public void count_lit(uint cell) { lots[(bucket_mask + 1) * kSlots + cell] += 1u << 16; }
    // So many times it must still be lit until all its remembered rays are younger than the last movement near it. 0: they are
    public uint renewing(uint cell) { return lots[(bucket_mask + 1) * kSlots + cell] >> 12 & 15; }
    public void renew(uint cell, uint times)
    {
        uint at = (bucket_mask + 1) * kSlots + cell;
        lots[at] = lots[at] & ~0xF000u | min(times, 15) << 12;
    }
    public void give_up(uint cell)
    {
        tags[cell] = 0;
        touched[cell] = 0;
        updated[cell] = 0;
        light[cell] = 0;
        uint at = (bucket_mask + 1) * kSlots + cell;
        lots[at] = lots[at] + 1 & 0xFFF;
    }
    // For a cell that starts anew where it is: links to it count as gone.
    public void next_turn(uint cell)
    {
        uint at = (bucket_mask + 1) * kSlots + cell;
        lots[at] = lots[at] & ~0xFFFu | (lots[at] + 1 & 0xFFF);
    }
    // kNoCell if it is gone. Keeps the cell alive otherwise.
    public uint follow(uint link, uint stamp)
    {
        uint cell = link & 0xFFFFF;
        if (link == kNoCell || turn_of(cell) != link >> 20) return kNoCell;
        keep(cell, stamp);
        return cell;
    }
    public uint flags(uint cell) { return uint(f16tof32(light[cell].y >> 16)); }
    // Whether the cell may hold light from behind a wall, as far as is known.
    public static bool clear(uint flags) { return (flags & kCrowded) == 0 && (flags & kPassedMask) >= kClearAfter * kPassed; }
    public bool doubtful(uint cell) { uint f = flags(cell); return (f & kValid) != 0 && !clear(f); }
    // Whether the light of a cell that was hit before it had any may be read without a look at its sample point. When a cell is lit
    // first, rays to all four sides see every wall that divides it.
    public bool open(uint cell) { return (flags(cell) & kCrowded) == 0; }
    // A new cell gains light for a while only because everything around it is new too.
    public bool settled(uint cell) { return (flags(cell) & kAgeMask) >= kSettledAfter * kAge; }
    public void split(uint cell) { light[cell] = pack_half4(float4(0, 0, 0, kSplit)); }
    // How far a cell reaches from a point in it, along its surface.
    public float reach(float3 p, float3 direction, uint2 key)
    {
        float3 low = corner_of(key), high = low + size_of(level_of(key));
        uint axis = axis_of(key);
        float t = 1e5;
        for (uint i = 0; i < 3; ++i)
            if (i != axis && abs(direction[i]) > 1e-4) t = min(t, ((direction[i] > 0 ? high[i] : low[i]) - p[i]) / direction[i]);
        return max(t, 0);
    }
    // Irradiance / pi. False if the cell has not been lit yet.
    public bool read(uint cell, out float3 irradiance)
    {
        irradiance = 0;
        if (cell == kNoCell) return false;
        float4 v = unpack_half4(light[cell]);
        irradiance = v.rgb;
        return (uint(v.w) & kValid) != 0;
    }
}

// `counters`: statistics of the frame, then the histogram of waiting times and the indirect arguments.
public static const uint kCountFull = 0;       // insertions that found no room
public static const uint kCountCells = 1;      // cells in the table
public static const uint kCountWaiting = 2;    // cells used recently, which compete for the update budget
public static const uint kCountChosen = 3;     // cells lit in this frame
public static const uint kCountEvicted = 4;
public static const uint kCountSplit = 5;
public static const uint kThreshold = 6;       // cells that waited longer than this are chosen
public static const uint kChance = 7;          // for cells that waited exactly as long, as a fraction of 2^32
public static const uint kListArgs = 8;        // 3 values: dispatch over the waiting cells
public static const uint kAbove = 11;          // cells that waited longer than kThreshold: they come first in the list
public static const uint kLightArgs = 12;      // 3 values: dispatch over the chosen cells
public static const uint kCountDrawn = 15;     // cells drawn by kChance: they get the places that are left
public static const uint kHistogram = 16;
public static const uint kHistogramSize = 64;
public static const uint kCounters = kHistogram + kHistogramSize;
