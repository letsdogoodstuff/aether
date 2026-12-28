// Averages the gathered light over frames. A pixel's history counts if the same surface was there: its distance from the plane
// of today's surface and its normal decide. After a change of a light, the sky or a material, it is short where the probes agree
// that the light is different now (gi_probes_change). What is not announced, or only a few pixels see, such as a small shadow that
// moves, shows in a second, short average: the farther it is from the long one compared with the noise, the shorter the history.
// Work: full resolution, 4 history samples.
//
// The images are half floats, which end at 65504: they hold the standard deviation, since a variance in nits squared would leave
// that range where the light varies by 256 nits.
import gi_math;
import gi;

ParameterBlock<Gi> gi;

static const float kMost = 65504;
static const float kShort = 4;  // frames averaged while the light changes

[shader("compute")][numthreads(8, 8, 1)]
void accumulate(uint2 pixel : SV_DispatchThreadID)
{
    if (any(pixel >= gi.view.size)) return;
    float depth = gi.depth[pixel];
    if (depth <= 0)
    {
        gi.history_out[pixel] = 0;
        gi.trend_out[pixel] = 0;
        gi.surface_out[pixel] = 0;
        return;
    }
    float along = gi.view.distance(depth);
    uint packed = gi.normal[pixel].x;
    float3 position = gi.view.position(pixel, along), normal = unpack_normal(packed);
    float4 now = min(gi.gathered[pixel], kMost);
    gi.surface_out[pixel] = uint2(asuint(along), packed);

    float4 sum = 0;
    float2 trends = 0;
    float weight = 0;
    if (gi.reset == 0 && (gi.flags & 16) != 0)
    {
        float2 motion = gi.motion[pixel], at = float2(pixel) + motion, corner = floor(at), f = at - corner;
        // Where this point was, and how far from the previous eye. Its own motion is only known on the screen.
        float expected = history_depth(gi.view.previous_pixel(position), at + 0.5 + gi.view.jitter, position - gi.view.eye.xyz,
                                       gi.view.previous_clip_from_world, gi.view.size);
        for (uint i = 0; i < 4; ++i)
        {
            int2 step = int2(i & 1, i >> 1), q = int2(corner) + step;
            float2 w2 = lerp(1 - f, f, float2(step));
            if (any(q < 0) || any(q >= int2(gi.view.size)) || w2.x * w2.y < 1e-4) continue;
            uint2 old = gi.old_surface[q];
            float before = asfloat(old.x);
            if (before <= 0) continue;
            // On a slanted surface neighbouring pixels differ in distance, by more the flatter we look at it.
            float slant = max(0.1, abs(dot(normal, normalize(position - gi.view.eye.xyz))));
            float w = w2.x * w2.y * (abs(before - expected) < 0.02 * expected / slant ? 1 : 0) * (dot(unpack_normal(old.y), normal) > 0.8 ? 1 : 0);
            if (w <= 0) continue;
            float2 t = gi.trend[q];
            sum += gi.history[q] * w;
            trends += float2(t.x, t.y * t.y) * w;
            weight += w;
        }
    }
    float4 old = weight > 0.01 ? sum / weight : 0;
    float2 trend = weight > 0.01 ? trends / weight : 0;  // y: the variance
    // Frames count by their confidence, so that a pixel no probe stood for keeps what it knew.
    static const float kFast = 0.25;
    float v = luminance(now.rgb), longest = gi.max_history;
    if (old.w < 0.5) trend = float2(v, 0);
    else
    {
        if ((gi.flags & 32) != 0) longest *= pow(min(kShort / longest, 1), gi.change[pixel]);
        float off = v - trend.x, before = luminance(old.rgb);
        trend.x += off * kFast * now.w;
        trend.y = lerp(trend.y, off * off, max(0.1, 1 / (old.w + 1)) * now.w);
        float noise = sqrt(trend.y * (kFast / (2 - kFast) + 1 / old.w)) * 2.5 + 0.03 * max(before, trend.x);
        longest = min(longest, max(kShort, gi.max_history * noise / max(abs(trend.x - before), 1e-6)));
        old.w = min(old.w, longest);
    }
    float count = min(old.w + now.w, max(longest, 1));
    float3 mean = lerp(old.rgb, now.rgb, count > 0 ? saturate(now.w / count) : 1);
    gi.history_out[pixel] = float4(min(round_to_half(mean, to_unit(hash(pixel.x, pixel.y, gi.frame))), kMost), count);
    gi.trend_out[pixel] = min(float2(trend.x, sqrt(trend.y)), kMost);
}
