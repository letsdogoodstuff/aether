// Lights the chosen cells of the irradiance cache. Work per cell: one ray to the last sample point and one along the surface to
// find walls, one shadow ray to a directional light, one to a local light picked by its contribution, one to an emissive triangle
// picked by its power, and `bounce_rays` rays that read the cache where they hit.
//
// Why feedback cannot gain energy: a cell's bounce light is a mean of radiances, and each is an emission plus an albedo below 1
// times the irradiance / pi of another cell. A mean never exceeds its largest member, so every trip around loses light.
import gi_math;
import gi_cache;
import gi;
import rt_scene;
import rt_lights;
import aether.trace;

ParameterBlock<Gi> gi;

// Why changes spread fast: averaging many rays removes noise but would also delay light by the length of the average, once per
// bounce. So each cell keeps its last kLinks rays as links to the cells they hit. Every update first reads all of them again,
// without tracing, and adds what they changed by to the average. Light then moves one bounce per update, and where nothing
// changes nothing is added.
//
// The links stand for the whole average, so what they changed by counts in full. That is wrong for a ray that hit a cell while it
// was new: such a cell gains light only because its own surroundings were new as well, and rays find new cells all the time where
// a scene is cluttered. Counted in full, that gain would never end. So these links correct only their own share of the average.
//
// Emitters are sampled directly and found by bounce rays, weighted by the balance heuristic (Veach 1997). A lamp's surface that
// is switched or moved then reaches a cell like any other light does.
//
// history, kHistory per cell:
//   0: light from lights, number of updates averaged    3: light from sampled emitters, averaged over the same updates
//   1: light found by bounce rays, number of updates
//   2: short averages of the luminance and variances: of 0 and 3 together, then of 1
// links, kLinks per cell: link_to(cell hit), albedo and flags, what it emits (pack_glow; for the sky rgb9e5), radiance when last
// read in rgb9e5.

static const uint kNew = 1u << 30;  // flag of a link: its cell was new
static const uint kFixed = 1u << 31;  // it is not read again: the sky, and emission that does not fit (pack_glow)
static const uint kDark = kNew | kFixed;  // its cell had no light yet

static const float kFast = 0.3;

// Averages with a growing window. True if a short average leaves the range that noise explains: then the caller starts over.
bool accumulate(inout float4 slow, inout float2 fast, float3 value, float longest)
{
    float v = luminance(value);
    if (slow.w == 0)
    {
        slow = float4(value, 1);
        fast = float2(v, 0);
        return false;
    }
    // The variance is taken around the short average. Around the long one a lasting change would look like noise forever.
    float before = luminance(slow.rgb), off = v - fast.x;
    fast.x = lerp(fast.x, v, kFast);
    fast.y = lerp(fast.y, off * off, max(0.1, 1 / (slow.w + 1)));
    // The standard deviation of the short average, and of the long one while it is young. The first updates know neither.
    float noise = sqrt(fast.y * (kFast / (2 - kFast) + 1 / slow.w)) * 2.5 + 0.03 * max(before, fast.x);
    bool changed = slow.w >= 4 && abs(fast.x - before) > noise;
    float count = min(slow.w + 1, longest);
    slow = float4(lerp(slow.rgb, value, 1 / count), count);
    return changed;
}

struct CellPoint { float3 position, normal, origin; float size; }
CellPoint cell_point(uint cell, uint which)
{
    CellPoint c;
    c.position = gi.cache.point_of(cell, which);
    c.normal = gi.cache.normal_of(cell, which);
    c.size = gi.cache.size_of(Cache.level_of(gi.cache.keys[cell]));
    c.origin = c.position + c.normal * max(0.001, c.size * 0.01);
    return c;
}

bool visible(CellPoint c, RtLight light, RtLightSample s)
{
    return light.casts_shadows == 0 || !rt_any(gi.scene, { c.origin, 0, s.direction, s.distance * 0.999 });
}

void publish(uint cell, uint flags)
{
    float3 sum = gi.cache.history[cell * kHistory].rgb + gi.cache.history[cell * kHistory + 1].rgb + gi.cache.history[cell * kHistory + 3].rgb;
    if ((gi.cache.flags(cell) & kSplit) != 0) return;  // by a ray of another cell, in this pass
    gi.cache.light[cell] = pack_half4(float4(sum, flags));
}

[shader("compute")][numthreads(64, 1, 1)]
void direct(uint i : SV_DispatchThreadID)
{
    if (i >= gi.cache.counters[kCountChosen]) return;
    uint cell = gi.chosen[i];
    uint2 key = gi.cache.keys[cell];
    uint4 point = gi.cache.points[cell * 2 + 1], before = gi.cache.points[cell * 2];
    CellPoint c = cell_point(cell, 1);
    uint flags = gi.cache.flags(cell);
    if (gi.cache.updated[cell] == 0)
    {
        for (uint k = 0; k < kHistory; ++k) gi.cache.history[cell * kHistory + k] = 0;
        flags = 0;
    }
    else if (any(point != before))
    {
        // The average belongs to the points lit so far. If the new one cannot see the last, there is a wall between them.
        CellPoint old = cell_point(cell, 0);
        float3 a = c.position + c.normal * (c.size * 0.25), b = old.position + old.normal * (c.size * 0.25);
        float apart = length(b - a);
        if (apart > c.size * 0.05 && rt_any(gi.scene, { a, 0, (b - a) / apart, apart }))
        {
            if (Cache.level_of(key) > kSmallestLevel)
            {
                gi.cache.split(cell);
                gi.cache.updated[cell] = gi.frame;
                return;
            }
            point = before;  // no smaller cells: it stays on its side
            c = old;
            flags |= kCrowded;
        }
    }
    // Does anything stand on this cell?
    float2 v = sobol(gi.frame, hash(cell, 4));
    float3 along_x, along_y;
    basis(c.normal, along_x, along_y);
    bool first = gi.cache.updated[cell] == 0;
    for (uint k = 0; k < (first ? 4 : 1); ++k)
    {
        float3 across = along_x * cos(2 * kPi * v.x) + along_y * sin(2 * kPi * v.x);
        if (first)
        {
            float3 side = 0;
            side[(Cache.axis_of(key) + 1 + k / 2) % 3] = (k & 1) != 0 ? -1 : 1;
            across = normalize(side - c.normal * dot(side, c.normal));
        }
        bool met = rt_any(gi.scene, { c.position + c.normal * (c.size * 0.25), 0, across, max(gi.cache.reach(c.position, across, key), 1e-4) });
        if (met) flags |= kCrowded;
        else if ((flags & kPassedMask) != kPassedMask) flags += kPassed;
    }
    if ((flags & kAgeMask) != kAgeMask) flags += kAge;
    // Kept with the old light until `bounce` publishes the new.
    float4 published = unpack_half4(gi.cache.light[cell]);
    gi.cache.light[cell] = pack_half4(float4(published.rgb, flags));
    gi.cache.points[cell * 2] = point;

    float3 sum = 0;
    uint seed = hash(cell, 1);
    float2 u = sobol(gi.frame, seed);
    float pick = to_unit(hash(cell, gi.frame, 2)), total = 0;
    RtLightSample chosen_sample = {};
    float3 chosen_light = 0;
    uint chosen = kRtNone;
    for (uint k = 0; k < min(gi.scene.light_count, 64u); ++k)
    {
        RtLight light = gi.scene.lights[k];
        RtLightSample s = rt_sample_light(light, c.origin, u);
        float3 e = s.light * (saturate(dot(c.normal, s.direction)) / kPi);  // irradiance / pi if nothing is in the way
        float weight = luminance(e);
        if (weight <= 0) continue;
        if (light.type == kRtDirectional)
        {
            if (visible(c, light, s)) sum += e;
            continue;
        }
        total += weight;
        // Reservoir sampling with one random number, stretched again after every decision.
        float keep = weight / total;
        if (pick < keep) { chosen = k; chosen_sample = s; chosen_light = e / weight; pick /= keep; }
        else pick = (pick - keep) / (1 - keep);
    }
    if (chosen != kRtNone && visible(c, gi.scene.lights[chosen], chosen_sample)) sum += chosen_light * total;

    float3 glow = 0;
    if (gi.scene.emissive_count > 0)
    {
        RtEmissiveSample e = rt_sample_emissive(gi.scene, c.origin, float4(sobol(gi.frame, hash(cell, 5)), sobol(gi.frame, hash(cell, 6))));
        float cosine = dot(c.normal, e.sample.direction);
        if (e.sample.density > 0 && cosine > 0)
        {
            float weight = e.sample.density / (e.sample.density + cosine / kPi * float(gi.bounce_rays));
            float3 to = rt_offset(e.position, e.normal, e.extent) - c.origin;  // just before the triangle itself
            float away = length(to);
            if (!rt_any(gi.scene, { c.origin, 0, to / max(away, 1e-20), away })) glow = e.sample.light * (cosine / kPi * weight);
        }
    }

    float4 slow = gi.cache.history[cell * kHistory], both = gi.cache.history[cell * kHistory + 2];
    float3 emitters = gi.cache.history[cell * kHistory + 3].rgb;
    float2 fast = both.xy;
    if (gi.cache.updated[cell] < gi.relit) slow.w = 0;  // a light changed since: what was averaged before means nothing
    float4 all = float4(slow.rgb + emitters, slow.w);
    bool changed = accumulate(all, fast, sum + glow, 32);
    if (changed)
    {
        all.w = 1;
        fast = float2(luminance(sum + glow), 0);
    }
    gi.cache.history[cell * kHistory] = float4(lerp(slow.rgb, sum, 1 / all.w), all.w);
    gi.cache.history[cell * kHistory + 3] = float4(lerp(emitters, glow, 1 / all.w), 0);
    gi.cache.history[cell * kHistory + 2] = float4(fast, both.zw);
}

[shader("compute")][numthreads(64, 1, 1)]
void bounce(uint i : SV_DispatchThreadID)
{
    if (i >= gi.cache.counters[kCountChosen]) return;
    uint cell = gi.chosen[i];
    if ((gi.cache.flags(cell) & kSplit) != 0) return;
    CellPoint c = cell_point(cell, 0);
    float4 slow = gi.cache.history[cell * kHistory + 1], both = gi.cache.history[cell * kHistory + 2];
    float2 fast = both.zw;
    uint first = cell * kLinks, updated = gi.cache.updated[cell], stamp = gi.cache.touched[cell] & ~1u;
    float3 seen[kLinks];  // radiance of every link as of now
    bool known[kLinks];
    float3 change = 0, gain = 0;
    float links = 0;
    float3 lost = 0;
    float lost_rays = 0;
    for (uint k = 0; k < kLinks; ++k)
    {
        known[k] = false;
        seen[k] = 0;
        if (updated == 0) gi.cache.links[first + k] = uint4(0, 0, 0, ~0u);  // no link
        uint4 link = gi.cache.links[first + k];
        if (link.w == ~0u) continue;
        links += 1;
        known[k] = true;
        seen[k] = unpack_rgb9e5(link.w);
        if ((link.y & kDark) == kDark)
        {
            uint dark = gi.cache.follow(link.x, stamp);
            if (dark == kNoCell || (gi.cache.flags(dark) & kValid) == 0) continue;
            if (!gi.cache.open(dark))
            {
                // The light may be that of the other side of a wall. A new ray will look.
                gi.cache.links[first + k].w = ~0u;
                known[k] = false;
                links -= 1;
                lost += seen[k];
                lost_rays += 1;
                continue;
            }
            link.y &= ~kFixed;
            gi.cache.links[first + k].y = link.y;
        }
        if ((link.y & kFixed) != 0) continue;
        uint other = gi.cache.follow(link.x, stamp);
        float3 irradiance;
        // A cell that is gone tells nothing. One that is not lit yet, or split: new rays will find the smaller cells.
        if (other == kNoCell || !gi.cache.read(other, irradiance)) continue;
        // Both sides are rounded the same way, so the errors cancel over time instead of adding up.
        uint now = pack_rgb9e5(unpack_glow(gi.scene, link.z) + unpack_unorm10(link.y) * irradiance);
        if (now == link.w) continue;
        float3 difference = unpack_rgb9e5(now) - seen[k];
        if ((link.y & kNew) != 0) gain += difference;
        else change += difference;
        seen[k] += difference;
        gi.cache.links[first + k].w = now;
    }
    if (lost_rays > 0)
    {
        // The average counted them as dark. It goes on as if they had not been sent.
        float rays = slow.w * float(gi.bounce_rays), left = max(rays - lost_rays, 0);
        slow = left > 0 ? float4(max(slow.rgb * rays - lost, 0) / left, left / float(gi.bounce_rays)) : 0;
    }
    if (links > 0)
    {
        change /= links;
        slow.rgb = max(slow.rgb + change + gain / max(slow.w * float(gi.bounce_rays), links), 0);
        fast.x = max(fast.x + luminance(change), 0);
        // The change is known from few rays, so after a large one its error is large too. The more the light changed, the more the
        // average starts over from the light that the remembered rays see now, and the more the next rays count. Noise alone moves
        // the light by a few percent and must not do this: a window that shortens with the noise would favour bright moments.
        float after = luminance(slow.rgb), size = abs(luminance(change)) / max(max(after, after - luminance(change)), 1e-6);
        // Just after a switch it is known that light changes. Then small changes count as well: what is left of the old light
        // after a few bounces would else stay for as long as the average is.
        bool recent = (gi.flags & 32) != 0;
        float part = saturate((size - (recent ? 0.02 : 0.1)) / (recent ? 0.08 : 0.3));
        if (part > 0)
        {
            float3 mean = 0;
            for (uint k = 0; k < kLinks; ++k) mean += seen[k] / links;
            slow.rgb = lerp(slow.rgb, mean, part);
            slow.w = min(slow.w, 1 / (part * float(gi.bounce_rays) / links + (1 - part) / max(slow.w, 1)));
        }
    }

    float3 sum = 0;
    float count = 0;
    uint seed = hash(cell, 3), oldest = gi.frame * gi.bounce_rays;
    for (uint k = 0; k < gi.bounce_rays; ++k)
    {
        float3 direction = sample_cosine(c.normal, sobol(gi.frame * gi.bounce_rays + k, seed));
        uint glow, slot = (oldest + k) % kLinks;
        Hit3 hit = trace_light(gi, c.origin, direction, 0.5, stamp, max(dot(c.normal, direction), 1e-4) / kPi * float(gi.bounce_rays), glow);
        // A cell without light yet counts as dark here. Its link adds the light when it comes. Where there is no cell at all, the
        // light is unknown for good and the ray says nothing.
        bool sky = hit.distance >= kFar;
        known[slot] = hit.cell != kNoCell || sky;
        if (!known[slot])
        {
            gi.cache.links[first + slot].w = ~0u;
            continue;
        }
        float3 radiance;
        shade(gi, hit, radiance);
        uint rounded = pack_rgb9e5(radiance);
        seen[slot] = unpack_rgb9e5(rounded);
        sum += seen[slot];
        count += 1;
        uint other = sky ? kNoCell : hit.cell & ~kUnlit;
        uint flags = sky || glow == kFixedGlow ? kFixed : (hit.cell & kUnlit) != 0 ? kDark : gi.cache.settled(other) ? 0 : kNew;
        gi.cache.links[first + slot] = uint4(gi.cache.link_to(other), hit.albedo | flags, sky ? hit.emitted : glow, rounded);
    }
    if (count > 0 && accumulate(slow, fast, sum / count, 64))
    {
        // Start over from all rays remembered, with the light they see now.
        sum = 0;
        count = 0;
        for (uint k = 0; k < kLinks; ++k) if (known[k]) { sum += seen[k]; count += 1; }
        slow = float4(sum / count, max(count / float(gi.bounce_rays), 1));
        fast = float2(luminance(slow.rgb), 0);
    }
    gi.cache.history[cell * kHistory + 1] = slow;
    gi.cache.history[cell * kHistory + 2] = float4(both.xy, fast);
    gi.cache.updated[cell] = gi.frame;
    publish(cell, gi.cache.flags(cell) | kValid);
}
