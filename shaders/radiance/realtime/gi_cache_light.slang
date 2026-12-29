// Lights the chosen cells of the irradiance cache. Work per cell: one ray to the last sample point and one along the surface to
// find walls, one shadow ray to a directional light, one to a local light picked by its contribution, one to an emissive triangle
// picked by its light out of kGlowTries from the scene's list, and `bounce_rays` rays that read the cache where they hit.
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
// When averages forget. Which cells start over must not depend on the light they see: rays that happened to find much light look
// like a change more often than rays that found little, so choosing by them adds light, 5 to 20 % in a room behind a doorway.
// - At rest, an average loses weight only if its links changed by more than they differ among each other. It keeps its value.
// - After a switch of a light every cell loses weight once, whatever it sees, and keeps its value: its rays are still true.
// - Where geometry moved, remembered rays are wrong: they go through a door that is closed now. While it moves nothing is lost,
//   since a short average would make the light restless for as long. When a cell near by was lit often enough after the last
//   movement that all its links are new, it starts over from them.
//
// Emitters are sampled directly and found by bounce rays, weighted by the balance heuristic (Veach 1997). A lamp's surface that
// is switched or moved then reaches a cell like any other light does.
//
// history, kHistory per cell:
//   0: light from lights, number of updates averaged    3: the same of sampled emitters
//   1: light found by bounce rays, number of updates
//   2: short averages of the luminance and variances: of 0 and 3 together, then of 1
// links, kLinks per cell: link_to(cell hit), or the direction if it met the sky; albedo and flags; what it emits (pack_glow);
// radiance when last read in rgb9e5.

static const uint kNew = 1u << 30;  // flag of a link: its cell was new
static const uint kFixed = 1u << 31;  // it met the sky, or what it emits is kFixedGlow, which cannot be read again
static const uint kDark = kNew | kFixed;  // its cell had no light yet

static const float kFast = 0.3;
static const uint kGlowTries = 4;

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

// How far the light at a cell may differ from its average since the cell was lit last, 0 to 1, going by what changed.
float changed_since(CellPoint c, uint updated, uint from, uint count)
{
    float sum = 0;
    for (uint i = from; i < from + count; ++i)
    {
        Relit r = gi.relits[i];
        float away = length(r.place.xyz - c.position);
        if (r.last <= updated || away > r.place.w + c.size) continue;
        sum += (r.strength + 3 * r.moved / max(away, max(r.moved, 1e-3))) * float(r.last - max(updated, r.first - 1));
    }
    return min(sum, 1);
}
// An average may lag behind by a tenth of the light, but does not get shorter than 3 updates unless the light is all new.
float shorten(float count, float change) { return change >= 0.5 ? 0 : change > 0 ? min(count, max(0.1 / change, 3)) : count; }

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

// Whether geometry has moved near the cell since it was lit.
bool shaken(CellPoint c, uint updated)
{
    if (updated < gi.unswept) return true;
    for (uint i = 0; i < gi.swept_count; ++i)
    {
        Swept box = gi.swept[i];
        if (asuint(box.high.w) > updated && length(max(max(box.low.xyz - c.position, c.position - box.high.xyz), 0)) < box.low.w) return true;
    }
    return false;
}

float visible(CellPoint c, RtLight light, RtLightSample s)
{
    if (light.casts_shadows == 0 || !rt_any(gi.scene, { c.origin, 0, s.direction, s.distance * 0.999 })) return 1;
    return blocked_share(light);
}

// Whether the surface on which a point was lit has moved away. Then what hides the point is no wall between two sides of the cell: it may
// lie inside a body that moved over it, and nothing that is lit from there says anything about the cell any more.
// Every surface counts as solid here: one that lets part of the light through is met only by chance, and has not moved because a ray missed it.
bool gone(CellPoint c)
{
    float lift = c.size * 0.1;
    float3 down = -c.normal;
    RtHit hit = rt_closest_opaque(gi.scene, { c.position + c.normal * lift, 0, down, 2 * lift }, kRtMaskVisible | kRtMaskWater);
    return !hit.valid() || dot(rt_surface(gi.scene, hit, down).geometric_normal, c.normal) < 0.7;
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
            if (gone(old))
            {
                // It starts anew at the new point.
                for (uint k = 0; k < kHistory; ++k) gi.cache.history[cell * kHistory + k] = 0;
                gi.cache.next_turn(cell);
                gi.cache.updated[cell] = 0;
                flags = 0;
            }
            else if (Cache.level_of(key) > kSmallestLevel)
            {
                gi.cache.split(cell);
                gi.cache.updated[cell] = gi.frame;
                return;
            }
            else
            {
                point = before;  // no smaller cells: it stays on its side
                c = old;
                flags |= kCrowded;
            }
        }
    }
    // Does anything stand on this cell?
    uint times = gi.cache.times_lit(cell);
    float2 v = sobol(times, hash(cell, 4));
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
    // Probes compare what it held before a switch with what it holds after, see gi_probes_change.
    uint updated = gi.cache.updated[cell];
    if (updated == 0) gi.held[cell] = 0;
    else if (updated < gi.switched) gi.held[cell] = uint2(gi.frame, pack_rgb9e5(published.rgb));
    gi.cache.light[cell] = pack_half4(float4(published.rgb, flags));
    gi.cache.points[cell * 2] = point;

    float3 sum = 0;
    uint seed = hash(cell, 1);
    float2 u = sobol(times, seed);
    float pick = to_unit(hash(cell, gi.frame, 2)), total = 0;
    RtLightSample chosen_sample = {};
    float3 chosen_light = 0;
    uint chosen = kRtNone;
    // A local lamp keeps lighting its room even when lights elsewhere
    // are inserted ahead of it. Cull by range at this cell, not by slot.
    // The reservoir still traces at most one local shadow ray.
    for (uint k = 0; k < gi.scene.light_count; ++k)
    {
        RtLight light = gi.scene.lights[k];
        float3 to = light.position.xyz - c.origin;
        float range = light.position.w;
        if (light.type != kRtDirectional && range > 0 && dot(to, to) >= range * range) continue;
        RtLightSample s = rt_sample_light(light, c.origin, u);
        float3 e = s.light * (diffuse_bounce(light) * saturate(dot(c.normal, s.direction)) / kPi);
        float weight = luminance(e);
        if (weight <= 0) continue;
        if (light.type == kRtDirectional)
        {
            sum += e * visible(c, light, s);
            continue;
        }
        total += weight;
        // Reservoir sampling with one random number, stretched again after every decision.
        float keep = weight / total;
        if (pick < keep) { chosen = k; chosen_sample = s; chosen_light = e / weight; pick /= keep; }
        else pick = (pick - keep) / (1 - keep);
    }
    if (chosen != kRtNone) sum += chosen_light * (total * visible(c, gi.scene.lights[chosen], chosen_sample));

    float3 glow = 0;
    if (gi.scene.emissive_count > 0)
    {
        // Among many lamps most samples show one that is far away, and the rare near one would look like a change of light. So
        // several are tried, and one is kept by the light it gives if nothing is in the way (resampling, Talbot 2005). Any
        // split of the light between these samples and the bounce rays is right, as long as both use the same.
        float all = 0, draw = to_unit(hash(cell, gi.frame, 7));
        float3 to = 0;
        for (uint k = 0; k < kGlowTries; ++k)
        {
            uint index = times * kGlowTries + k;
            RtEmissiveSample e = rt_sample_emissive(gi.scene, c.origin, float4(sobol(index, hash(cell, 5)), sobol(index, hash(cell, 6))));
            float cosine = dot(c.normal, e.sample.direction);
            if (e.sample.density <= 0 || cosine <= 0) continue;
            float3 light = e.sample.light * (cosine / kPi * e.sample.density / (e.sample.density + cosine / kPi * float(gi.bounce_rays)));
            float weight = luminance(light);
            if (weight <= 0) continue;
            all += weight;
            float keep = weight / all;
            if (draw < keep)
            {
                draw /= keep;
                glow = light / weight;
                to = rt_offset(e.position, e.normal, e.extent) - c.origin;  // just before the triangle itself
            }
            else draw = (draw - keep) / (1 - keep);
        }
        glow *= all / kGlowTries;
        float away = length(to);
        // With the mask of the eye: a globe that casts no shadow still hides its own far side.
        Ray ray = { c.origin, 0, to / max(away, 1e-20), away };
        if (all > 0) glow = rt_any(gi.scene, ray, kRtMaskVisible) ? 0 : glow * rt_through_water(gi.scene, ray, false);
    }

    float4 slow = gi.cache.history[cell * kHistory], emitters = gi.cache.history[cell * kHistory + 3], both = gi.cache.history[cell * kHistory + 2];
    float2 fast = both.xy;
    bool lost = updated < gi.relit;
    slow.w = lost ? 0 : shorten(slow.w, changed_since(c, updated, 0, gi.relit_lights));
    emitters.w = lost ? 0 : shorten(emitters.w, changed_since(c, updated, gi.relit_lights, gi.relit_emitters));
    if (gi.cache.renewing(cell) == 1) { slow.w = min(slow.w, 1); emitters.w = min(emitters.w, 1); }  // as `bounce` will do
    slow = float4(slow.w > 0 ? slow.rgb : sum, slow.w);
    emitters = float4(emitters.w > 0 ? emitters.rgb : glow, emitters.w);
    // The two are averaged apart, since a lamp that flickers must not make the light of the sun noisy. Only that of lights is
    // watched: samples of emitters that are hidden most of the time are rare and strong, and would look like a change when they come.
    float4 all = slow;
    // Just after a switch it is known that light changes. Then a change that is seen may lower the weight, but not drop the value.
    bool changed = accumulate(all, fast, sum, 32), keeps = changed && (gi.flags & 32) != 0;
    if (changed && !keeps)
    {
        slow.w = emitters.w = 0;
        fast = float2(luminance(sum), 0);
    }
    slow.w = min(slow.w + 1, 32);
    emitters.w = min(emitters.w + 1, 32);
    gi.cache.history[cell * kHistory] = float4(lerp(slow.rgb, sum, 1 / slow.w), keeps ? 1 : slow.w);
    gi.cache.history[cell * kHistory + 3] = float4(lerp(emitters.rgb, glow, 1 / emitters.w), keeps ? 1 : emitters.w);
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
    float3 change = 0, gain = 0;
    float squares = 0;
    float links = 0;
    float3 lost = 0;
    float lost_rays = 0;
    for (uint k = 0; k < kLinks; ++k)
    {
        if (updated == 0) gi.cache.links[first + k] = uint4(0, 0, 0, ~0u);  // no link
        uint4 link = gi.cache.links[first + k];
        if (link.w == ~0u) continue;
        links += 1;
        float3 seen = unpack_rgb9e5(link.w);
        uint now;
        if ((link.y & kDark) == kDark)
        {
            uint other = gi.cache.follow(link.x, stamp);
            if (other == kNoCell || (gi.cache.flags(other) & kValid) == 0) continue;
            if (!gi.cache.open(other))
            {
                // The light may be that of the other side of a wall. A new ray will look.
                gi.cache.links[first + k].w = ~0u;
                links -= 1;
                lost += seen;
                lost_rays += 1;
                continue;
            }
            link.y &= ~kFixed;
            gi.cache.links[first + k].y = link.y;
        }
        if ((link.y & kFixed) != 0)
        {
            if (link.z == kFixedGlow || updated >= gi.sky_changed) continue;
            now = pack_rgb9e5(rt_sky_diffuse(gi.scene, unpack_normal(link.x)));
        }
        else
        {
            uint other = gi.cache.follow(link.x, stamp);
            float3 irradiance;
            // A cell that is gone tells nothing. One that is not lit yet, or split: new rays will find the smaller cells.
            if (other == kNoCell || !gi.cache.read(other, irradiance)) continue;
            // Both sides are rounded the same way, so the errors cancel over time instead of adding up.
            now = pack_rgb9e5(unpack_glow(gi.scene, link.z) + unpack_unorm10(link.y) * irradiance);
        }
        if (now == link.w) continue;
        float3 difference = unpack_rgb9e5(now) - seen;
        if ((link.y & kNew) != 0) gain += difference;
        else { change += difference; squares += square(luminance(difference)); }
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
        // The change is known from few rays, so after a large one its error is large too: the more the light changed, the more the
        // next rays count. But only as far as the rays agree. One lamp found by one ray of 16 is no change of the light.
        float after = luminance(slow.rgb), size = abs(luminance(change)) / max(max(after, after - luminance(change)), 1e-6);
        float whole = abs(luminance(change)), error = sqrt(max(squares / links - whole * whole, 0) / links), part;
        if ((gi.flags & 32) != 0) part = updated < gi.switched ? 1 : 0;
        else part = saturate((size - 0.1) / 0.3) * saturate(whole / max(2 * error, 1e-12) - 1);
        if (part > 0)
        {
            slow.w = min(slow.w, 1 / (part * float(gi.bounce_rays) / links + (1 - part) / max(slow.w, 1)));
        }
    }

    uint renewing = shaken(c, updated) ? (kLinks + gi.bounce_rays - 1) / gi.bounce_rays : gi.cache.renewing(cell);

    float3 sum = 0;
    float count = 0;
    uint seed = hash(cell, 3), ray = gi.cache.next_ray(cell, gi.bounce_rays);
    for (uint k = 0; k < gi.bounce_rays; ++k)
    {
        float3 direction = sample_cosine(c.normal, sobol(ray + k, seed));
        uint glow, slot = (ray + k) % kLinks;
        Hit3 hit = trace_light(gi, c.origin, direction, 0.5, stamp, max(dot(c.normal, direction), 1e-4) / kPi * float(gi.bounce_rays), true, false, glow);
        // A cell without light yet counts as dark here. Its link adds the light when it comes. Where there is no cell at all, the
        // light is unknown for good and the ray says nothing.
        bool sky = hit.distance >= kFar;
        if (hit.cell == kNoCell && !sky)
        {
            gi.cache.links[first + slot].w = ~0u;
            continue;
        }
        float3 radiance;
        shade(gi, hit, radiance);
        uint rounded = pack_rgb9e5(radiance);
        sum += unpack_rgb9e5(rounded);
        count += 1;
        uint other = sky ? kNoCell : hit.cell & ~kUnlit;
        uint flags = sky || glow == kFixedGlow ? kFixed : (hit.cell & kUnlit) != 0 ? kDark : gi.cache.settled(other) ? 0 : kNew;
        gi.cache.links[first + slot] = uint4(sky ? hit.albedo : gi.cache.link_to(other), sky ? kFixed : hit.albedo | flags, sky ? 0 : glow, rounded);
    }
    bool changed = count > 0 && accumulate(slow, fast, sum / count, 64), renewed = false;
    if (count > 0 && renewing > 0) renewed = --renewing == 0;
    gi.cache.renew(cell, renewing);
    if (renewed || changed && (gi.flags & 32) == 0)
    {
        // Start over from all rays remembered, with the light they see now.
        sum = 0;
        count = 0;
        for (uint k = 0; k < kLinks; ++k)
        {
            uint seen = gi.cache.links[first + k].w;
            if (seen == ~0u) continue;
            sum += unpack_rgb9e5(seen);
            count += 1;
        }
        slow = float4(sum / count, max(count / float(gi.bounce_rays), 1));
        fast = float2(luminance(slow.rgb), 0);
    }
    gi.cache.history[cell * kHistory + 1] = slow;
    gi.cache.history[cell * kHistory + 2] = float4(both.xy, fast);
    gi.cache.updated[cell] = gi.frame;
    gi.cache.count_lit(cell);
    publish(cell, gi.cache.flags(cell) | kValid);
}
