// Averages the gathered light over frames. A pixel's history counts if the same surface was there: its distance from the plane
// of today's surface and its normal decide. A second, short average notices lasting changes: when it leaves the range that noise
// explains, the long one follows it at once. Work: full resolution, 4 history samples.
//
// The images are half floats, which end at 65504: they hold the standard deviation, since a variance in nits squared would leave
// that range where the light varies by 256 nits.
import gi_math;
import gi;

ParameterBlock<Gi> gi;

static const float kMost = 65504;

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
        float expected = gi.view.previous_pixel(position).z;
        for (uint i = 0; i < 4; ++i)
        {
            int2 step = int2(i & 1, i >> 1), q = int2(corner) + step;
            if (any(q < 0) || any(q >= int2(gi.view.size))) continue;
            uint2 old = gi.old_surface[q];
            float before = asfloat(old.x);
            if (before <= 0) continue;
            float2 w2 = lerp(1 - f, f, float2(step));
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
    float v = luminance(now.rgb);
    if (old.w < 0.5) trend = float2(v, 0);
    else
    {
        float off = v - trend.x, before = luminance(old.rgb);
        trend.x += off * kFast * now.w;
        trend.y = lerp(trend.y, off * off, max(0.1, 1 / (old.w + 1)) * now.w);
        float noise = sqrt(trend.y * (kFast / (2 - kFast) + 1 / old.w)) * 2.5 + 0.03 * max(before, trend.x), lead = trend.x - before;
        if (old.w >= 3 && abs(lead) > noise)
        {
            old.rgb *= trend.x / max(before, 1e-6);
            old.w = 3;
        }
    }
    float count = min(old.w + now.w, gi.max_history);
    float3 mean = lerp(old.rgb, now.rgb, count > 0 ? saturate(now.w / count) : 1);
    gi.history_out[pixel] = float4(min(round_to_half(mean, to_unit(hash(pixel.x, pixel.y, gi.frame))), kMost), count);
    gi.trend_out[pixel] = min(float2(trend.x, sqrt(trend.y)), kMost);
}
