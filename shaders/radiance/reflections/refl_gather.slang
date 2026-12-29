// The reflection at every pixel that rays serve. First from this frame alone: smooth surfaces use the ray of the pixel itself.
// Rougher ones also look at what the rays of their neighbours hit, weighted by how much light from there counts at this pixel, and
// blend into the light of the screen probes. Then averaged over frames. A reflection does not move with the surface that shows it
// but with the image behind it, whose place follows from the distance to what is reflected and from the surface's curvature. Both
// places are tried; the image's is preferred. Where the history comes from another place, it must fit what is seen now, or it is
// pulled there. On a glossy surface where nothing moved it is left alone: pulling a mean towards noisy values loses the light of
// rare bright rays, up to 20% in glossy_room. Lasting changes are noticed there by a second, short average. A mirror has few such
// rays, and what moved may have left the pixel: the wall behind it stands still, and only the pull removes the old image. So mirrors
// are pulled as long as something in the scene changed lately.
//
// Rays of neighbours, each weighed by the lobe here over the density it was sent with there and divided by the sum of the weights, are from
// T. Stachowiak, "Stochastic Screen-Space Reflections" (SIGGRAPH 2015), as is a history that follows the image.
import gi_math;
import gi_lookup;
import refl;

ParameterBlock<Refl> refl;

struct Sum
{
    // Light by rays that follow the lobe: a weighted mean, exact where the light is even.
    float3 radiance, square;
    float weight, weight2;
    // Light of emissive surfaces that aimed rays find often: against the integral of the lobe. Few of these rays fit into it, so
    // their weights say nothing about it.
    float3 glow, glow_square;
    float expected;
    float nearness, near_weight;  // of 1 / distance
    float2 motion;
    [mutating] void add(float3 v, float w)
    {
        radiance += v * w;
        square += v * v * w;
        weight += w;
        weight2 += w * w;
    }
    bool found() { return weight > 1e-6 || any(glow > 0); }
    float3 mean() { return radiance / max(weight, 1e-6) + glow / max(expected, 1e-6); }
    float3 variance()  // of the mean
    {
        float r = 1 / max(weight, 1e-6), e = 1 / max(expected, 1e-6);
        float3 m = radiance * r;
        return max(square * r - m * m, 0) * (weight2 * r * r) + glow_square * (e * e);
    }
}

void add_ray(inout Sum sum, Pixel p, uint2 at, bool own)
{
    uint2 ray = refl.traced_ray[at];
    uint tag = ray.y >> 16;
    if ((tag & kRayNow) != (refl.frame & kRayNow)) return;
    float3 position = p.position;
    float alike = 1;
    if (!own)
    {
        Near n = Near(refl.packed[at]);
        if (n.along <= 0) return;
        position = refl.view.eye.xyz + refl.view.across(float2(at) + 0.5 + refl.jitter, refl.size) * n.along;
        // Only from the same side of a surface that is about as rough: else its rays know nothing about this lobe.
        // Normals 37 degrees apart mirror into directions 74 degrees apart: the neighbour's ray then says little about this lobe.
        alike = fade(dot(position - p.position, p.normal), 0.02 * p.along) * facing_alike(dot(n.normal, p.normal), 0.8) * saturate(1 - abs(n.roughness - p.roughness) * 8);
        if (alike <= 0.01) return;
    }
    sum.expected += p.albedo * alike;  // every ray sent counts here, also one that found nothing
    float density = f16tof32(ray.y & 0xFFFF);
    if (density <= 0) return;
    float4 v = refl.traced[at];
    if (v.w < 0) return;
    float3 to = unpack_normal(ray.x);
    float turned = 1;
    if (!own)
    {
        // The density was per solid angle as seen from there. By how much that differs here is bounded: where a hit lies close to one of the two,
        // a single ray would count for all others. The factor of 4 either way is a choice; none, 2 and 16 measure alike. The cosine at the hit,
        // which hardly differs between neighbours, is left out.
        to = position + to * v.w - p.position;
        float away2 = max(dot(to, to), 1e-12);
        to *= rsqrt(away2);
        turned = clamp(v.w * v.w / away2, 0.25, 4);
    }
    float w = lobe(p, to) / density * turned;
    bool aimed = (tag & kRayAimed) != 0, glows = (tag & kRayGlows) != 0;
    // The limit keeps down the noise of rays that suit this lobe badly. Up to 0.6 of the rays are aimed at emissive surfaces (refl_trace.slang),
    // so the others rightly count up to 1 / (1 - 0.6) = 2.5 times; a limit below that loses light. 4 leaves room for lobes that differ a little.
    // It hardly matters: from 1.5 to no limit at all, glossy_room is 7.2 to 7.3 % off the path tracer in blocks, with the same grain.
    if (!own) w = (glows ? w : min(w, 4)) * alike;
    if (w > 0)
    {
        sum.nearness += w / max(v.w, 0.01);
        sum.near_weight += w;
        if (refl.moving != 0) sum.motion += refl.traced_motion[at] * w;
    }
    if (w <= 0) return;
    // Light that aimed rays and the lobe's rays share is counted by the number of rays on both sides, as the shares assume. Divided
    // by the weights that happened to be found, the lobe's part would be wrong by up to 10 %.
    if (!aimed) sum.add(glows ? float3(0) : v.rgb, w);
    if (!aimed && !glows) return;
    float3 l = v.rgb * w;
    sum.glow += l;
    sum.glow_square += l * l;
}

// What this frame says about a pixel.
struct Now
{
    float3 light, spread;  // the spread: how far off the light may be, by its own noise
    float distance, confidence;
    float2 motion;         // that what is reflected adds, in pixels
}
Now sharp_now(uint2 pixel)
{
    Now o = {};
    float3 mean = 0, square = 0;
    float seen = 0;
    int2 last = int2(refl.size) - 1;
    for (int y = -1; y <= 1; ++y)
        for (int x = -1; x <= 1; ++x)
        {
            uint2 q = clamp(int2(pixel) + int2(x, y), 0, last);
            uint ray = refl.traced_ray[q].y;
            if ((ray >> 16 & kRayNow) != (refl.frame & kRayNow) || (ray & 0xFFFF) == 0) continue;
            float4 v = refl.traced[q];
            if (x == 0 && y == 0) { o.light = v.rgb; o.distance = abs(v.w); o.confidence = v.w < 0 ? 0 : 1; }
            if (v.w < 0) continue;
            mean += v.rgb;
            square += v.rgb * v.rgb;
            seen += 1;
        }
    mean /= max(seen, 1);
    o.spread = sqrt(max(square / max(seen, 1) - mean * mean, 0)) + abs(mean - o.light);  // so that the range holds the neighbours'
    if (refl.moving != 0 && o.confidence > 0) o.motion = refl.traced_motion[pixel];
    return o;
}
Now glossy_now(uint2 pixel, Pixel p)
{
    Now o = {};
    Sum rays = {};
    float share = ray_share(refl, p.roughness);
    uint interval = ray_interval(refl, p.roughness);
    uint2 quad = pixel / 2, nearest = pixel;
    if (interval == 4) nearest = quad * 2 + quad_pixel(quad, refl.frame);
    else if (interval == 2 && !traces(refl, pixel, p.roughness)) nearest.x ^= 1;
    bool inside = all(nearest < refl.size);
    if (inside) add_ray(rays, p, nearest, all(nearest == pixel));
    if (interval > 1)
    {
        // In quads, on a spiral by the golden angle. From farther away than the lobe blurs, rays suit it so badly that the limit in add_ray takes
        // their light. The limits are a choice: half of all of them gives 7.1 % in blocks in glossy_room and double 7.4 %, against 7.2 %.
        float away = inside && (refl.traced_ray[nearest].y & 0xFFFF) != 0 ? abs(refl.traced[nearest].w) : kFar;
        float radius = min(lerp(1.5, 7, saturate((p.roughness - kSharp) / 0.25)), 0.3 * lobe_blur(refl, p, away));
        float turn = 2 * kPi * gradient_noise(pixel, refl.frame);
        for (uint i = 0; i < refl.resolve_samples; ++i)
        {
            float reach = radius * sqrt((i + 0.5) / refl.resolve_samples), angle = turn + i * 2.39996323;
            int2 q = int2(quad) + int2(round(float2(cos(angle), sin(angle)) * max(reach, 1)));
            if (any(q < 0) || any(q * 2 + 1 >= int2(refl.size))) continue;
            add_ray(rays, p, uint2(q) * 2 + quad_pixel(uint2(q), refl.frame), false);
        }
    }
    Gathered probes = {};
    bool found = rays.found();
    if (share < 1 || !found) probes = gather_probes(refl, pixel, p);
    // Each side is a mean of its own. If one found nothing, the other has to do.
    float a = found ? share : 0, b = probes.found ? (found ? 1 - share : 0.25) : 0;  // a thin edge may get no ray for a while
    o.confidence = a + b;
    if (o.confidence <= 0) return o;
    a /= o.confidence;
    b /= o.confidence;
    float near = 1 / max(rays.near_weight, 1e-6);
    float3 glossy = rays.mean();
    o.light = a * glossy + b * probes.light;
    o.spread = sqrt(a * a * rays.variance() + b * b * probes.variance);
    // One ray has zero sample variance even if it is the only sample
    // left on a thin bevel. Don't clamp the whole reprojected average
    // to it. Estimate support by the effective number of lobe samples,
    // leaving mirror rays and dense gathers alone.
    if (interval > 1)
    {
        float concentration = rays.weight2 / max(rays.weight * rays.weight, 1e-12);
        float uncertain = a * smoothstep(0.125, 0.5, concentration);
        o.spread = max(o.spread, uncertain * (rays.radiance / max(rays.weight, 1e-6)));
        // Confidence counts eligible samples, including rays that missed.
        // Using their final lobe weights here would favor dark samples
        // over the rare rays aimed at a small emitter.
        float coverage = rays.expected / max(p.albedo * (1 + refl.resolve_samples), 1e-6);
        o.confidence *= 1 - 0.7 * a * (1 - smoothstep(0.25, 1, coverage));
    }
    // Adjacent pixels can share a single probe sample. Include two
    // standard deviations between the two means, even when neither
    // estimate has much variance on its own.
    if (a > 0 && b > 0)
        o.spread = max(o.spread, 2 * sqrt(a * b) * abs(glossy - probes.light));
    if (!found) o.spread = max(o.spread, o.light);  // a probe alone is a temporary estimate
    o.distance = min(1 / max(a * rays.nearness * near + b * probes.nearness, 1e-6), kFar);
    o.motion = rays.motion * near;
    return o;
}

struct Past { float4 light; float4 trend; float weight; }

// The history around a place in the previous image, from pixels that showed the same surface.
Past recall(float2 at, Pixel p, float expected)
{
    Past o = {};
    float2 corner = floor(at), f = at - corner;
    float slant = max(0.1, p.n_dot_v);
    for (uint i = 0; i < 4; ++i)
    {
        int2 step = int2(i & 1, i >> 1), q = int2(corner) + step;
        if (any(q < 0) || any(q >= int2(refl.size))) continue;
        Near old = Near(refl.old_packed[q]);
        if (old.along <= 0) continue;
        if (was_soft(refl, q)) continue;  // even the cutoff may have changed since that frame
        float2 w2 = lerp(1 - f, f, float2(step));
        float w = w2.x * w2.y;
        if (w < 1e-4 || abs(old.along - expected) > 0.03 * expected / slant || dot(old.normal, p.normal) < 0.8 || abs(old.roughness - p.roughness) > 0.1) continue;
        o.light += refl.history[q] * w;
        o.trend += refl.trend[q] * w;
        o.weight += w;
    }
    if (o.weight > 0) { o.light /= o.weight; o.trend /= o.weight; }
    return o;
}

// How much the surface bends, in 1 / metres, positive where it bulges towards the eye.
float curvature(uint2 pixel, Pixel p)
{
    float sum = 0, count = 0;
    for (uint i = 0; i < 4; ++i)
    {
        int2 q = int2(pixel) + (i == 0 ? int2(2, 0) : i == 1 ? int2(-2, 0) : i == 2 ? int2(0, 2) : int2(0, -2));
        if (any(q < 0) || any(q >= int2(refl.size))) continue;
        Near n = Near(refl.packed[q]);
        float3 step = refl.view.eye.xyz + refl.view.across(float2(q) + 0.5 + refl.jitter, refl.size) * n.along - p.position;
        float squared = dot(step, step);
        if (abs(n.along - p.along) > 0.05 * p.along || squared <= 0) continue;
        sum += dot(n.normal - p.normal, step) / squared;
        count += 1;
    }
    return count > 0 ? sum / count : 0;
}

[shader("compute")][numthreads(8, 8, 1)]
void gather(uint group : SV_GroupID, uint2 local : SV_GroupThreadID)
{
    uint2 pixel = tile_corner(refl.tiles[group]) + local;
    if (any(pixel >= refl.size)) return;
    Pixel p = read_pixel(refl, pixel);
    if (!p.valid() || ray_share(refl, p.roughness) <= 0) return;  // refl_rough does these
    bool sharp = p.roughness <= kSharp;
    Now now;
    if (sharp) now = sharp_now(pixel); else now = glossy_now(pixel, p);
    float brightness = luminance(now.light), spread = luminance(now.spread);

    Past past = {};
    bool image = false;
    float2 travelled = 0;  // of the image or surface on the screen, in pixels
    if (refl.reset == 0 && (refl.flags & kUseTemporal) != 0)
    {
        float2 centre = float2(pixel) + 0.5 + refl.jitter;
        // As if only the camera moved. If it did not, exactly: far from the origin rounding would look like motion.
        bool rests = (refl.flags & kCameraRests) != 0;
        float3 moved = rests ? float3(centre, p.along) : refl.previous.pixel(p.position, refl.size);
        float2 motion = refl.motion[pixel], own = centre + motion - moved.xy;  // the surface's own motion
        float expected = surface_depth(refl, p, moved, centre + motion);
        // Where neither the camera nor the surface nor what it shows moved, image and surface are where they were.
        bool still = all(abs(moved.xy - centre) < 0.01) && all(abs(motion) < 0.01) && all(now.motion == 0);
        if (!still && (refl.flags & kUseVirtualMotion) != 0 && now.confidence > 0)
        {
            // The spherical mirror equation. A rough surface shows its image nearer, since its lobe leans towards the normal.
            float shrink = 1 / max(1 + 2 * curvature(pixel, p) * now.distance, 0.2);
            float3 at = rests ? moved : refl.previous.pixel(p.position - p.view * (now.distance * shrink * lobe_lean(p)), refl.size);
            if (at.z > 0)
            {
                travelled = at.xy + own * (1 - shrink) + now.motion * shrink - centre;
                past = recall(float2(pixel) + travelled, p, expected);
                image = past.weight > 0.3;
            }
        }
        if (!image)
        {
            travelled = max(abs(motion), abs(travelled));  // the image went elsewhere
            past = recall(float2(pixel) + motion, p, expected);
            image = still;
        }
        // On an edge the jittered pixel shows one surface and then the other. The one it shows now has its history next to it.
        if (past.weight <= 0.01)
        {
            static const int2 kAround[4] = { int2(1, 0), int2(-1, 0), int2(0, 1), int2(0, -1) };
            for (uint i = 0; i < 4 && past.weight <= 0.01; ++i) past = recall(float2(pixel) + motion + float2(kAround[(i + refl.frame) & 3]), p, expected);
        }
    }
    float4 old = past.light, trend = past.trend;
    if (now.confidence <= 0 && old.w < 0.5)
    {
        // Its rays found no light that is known, and nothing is remembered: what the rays next to it brought, or else the probes, until one does.
        float3 sum = 0;
        float nearness = 0, count = 0;
        for (int y = -1; y <= 1; ++y)
            for (int x = -1; x <= 1; ++x)
            {
                uint2 q = clamp(int2(pixel) + int2(x, y), 0, int2(refl.size) - 1);
                uint ray = refl.traced_ray[q].y;
                float4 v = refl.traced[q];
                Near n = Near(refl.packed[q]);
                if ((ray >> 16 & kRayNow) != (refl.frame & kRayNow) || (ray & 0xFFFF) == 0 || v.w < 0 || all(v.rgb <= 0) || n.along <= 0 || abs(n.roughness - p.roughness) > 0.1 || dot(n.normal, p.normal) < 0.8) continue;
                sum += v.rgb;
                nearness += 1 / max(v.w, 0.01);
                count += 1;
            }
        Gathered probes = {};
        if (count <= 0) probes = gather_probes(refl, pixel, p);
        now.light = count > 0 ? sum / count : probes.light;
        if (count <= 0 && all(now.light <= 0)) now.light = mean_around(refl, pixel, p);
        if (count > 0 || any(now.light > 0))
        {
            now.distance = min(1 / max(count > 0 ? nearness / count : probes.nearness, 1e-6), kFar);
            now.spread = now.light;
            now.confidence = 0.05;
            brightness = spread = luminance(now.light);
        }
    }
    if (past.weight <= 0.01)
    {
        old = trend = 0;
        // A narrow, newly visible bevel can have only one ray and no
        // matching neighbour. At grazing angles use the same starting
        // estimate as an adjacent rough surface. Leave mirrors alone.
        if (!sharp && p.n_dot_v < 0.5 && refl.surface[pixel].y <= 0.05 && now.confidence > 0)
        {
            now.light = exposed(refl, pixel, now.light, 0, light_response(refl, pixel), p.n_dot_v);
            brightness = luminance(now.light);
        }
        // Better a pixel that lacks some light than a black one, until the next frame.
        if (now.confidence <= 0 && any(now.light > 0)) now.confidence = 0.05;
    }
    else if (now.confidence > 0 && ((sharp && (refl.flags & kUnsettled) != 0) || any(abs(travelled) > 0.02)))
    {
        // History that shows something at another distance is likely of something else.
        float other = abs(trend.z - now.distance) / max(min(trend.z, now.distance), 0.05);
        float trust = image ? saturate(1.5 - other * 2) : 0;
        // Either deviation may be blind to rare bright rays: that between rays, or that between frames. Not so in a mirror, where
        // the one between frames is largest just after something left, and would let its image stay.
        float between = sharp ? 1 : trend.y / max(spread, 1e-6);
        float3 room = now.spread * (max(1, min(between, 10)) * lerp(1, 2.5, trust)) + now.light * 0.02;
        // A single frame can miss a small light completely. Even a previously
        // noisy reflection would have zero room when today's samples agree
        // on black. Keep its measured deviation on the bright side of the
        // interval, and only where the reflected image itself reprojected.
        float3 upper = room;
        if (!sharp && image) upper = max(upper, trend.y * (0.5 + trust));
        float3 pulled = clamp(old.rgb, now.light - room, now.light + upper);
        float change = luminance(abs(pulled - old.rgb)) / max(luminance(max(pulled, old.rgb)), 1e-6);
        old.rgb = pulled;
        old.w *= saturate(1 - change);
    }
    if (old.w < 0.5) trend = float4(brightness, spread, now.distance, 0);
    else
    {
        float before = luminance(old.rgb);
        trend.z = 1 / lerp(1 / max(trend.z, 0.01), 1 / max(now.distance, 0.01), 0.3 * now.confidence);
        // A glossy surface can share bright probes even when it also
        // traces rays. Trust a local switch, a mirror, or a metal entirely
        // lit by rays. A lamp edit anywhere else can wait for evidence.
        bool traced_metal = refl.surface[pixel].y > 0.05 && ray_share(refl, p.roughness) >= 1;
        bool local_switch = sharp || traced_metal || (refl.flags & kLocalChange) == 0 || light_response(refl, pixel) > 0;
        old.w = follow(refl, trend, brightness, before, old.w, now.confidence, local_switch);
    }
    float longest = sharp ? min(refl.max_history, 16) : refl.max_history;
    float count = min(old.w + now.confidence, longest);
    float3 light = now.confidence <= 0 ? old.rgb : lerp(old.rgb, now.light, saturate(now.confidence / max(count, 1e-3)));
    refl.history_out[pixel] = float4(round_to_half(light, to_unit(hash(pixel.x, pixel.y, refl.frame))), count);
    refl.trend_out[pixel] = min(trend, 60000);
}
