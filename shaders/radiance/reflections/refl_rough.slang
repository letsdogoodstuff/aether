// The whole reflection of pixels too rough for rays, outside soft tiles, in one go: light from the screen probes, averaged over frames. Such a
// reflection hardly moves against its surface, so the surface's own motion finds its history. Pixels that show the sky are cleared.
import gi_math;
import refl;

ParameterBlock<Refl> refl;

[shader("compute")][numthreads(8, 8, 1)]
void rough(uint group : SV_GroupID, uint2 local : SV_GroupThreadID)
{
    uint2 pixel = tile_corner(refl.tiles[refl.tile_count + group]) + local;
    if (any(pixel >= refl.size)) return;
    Pixel p = read_pixel(refl, pixel);
    if (!p.valid())
    {
        refl.history_out[pixel] = 0;
        refl.trend_out[pixel] = 0;
        refl.result_out[pixel] = 0;
        return;
    }
    if (ray_share(refl, p.roughness) > 0) return;
    Gathered now = gather_probes(refl, pixel, p);

    float4 old = 0, trend = 0;
    float weight = 0;
    if (refl.reset == 0 && (refl.flags & kUseTemporal) != 0)
    {
        float2 at = float2(pixel) + refl.motion[pixel], corner = floor(at), f = at - corner;
        float expected = surface_depth(refl, p, refl.previous.pixel(p.position, refl.size), at + 0.5 + refl.jitter);
        float apart = 0.03 * expected / max(0.1, p.n_dot_v);
        for (uint i = 0; i < 4; ++i)
        {
            int2 step = int2(i & 1, i >> 1), q = int2(corner) + step;
            float2 w2 = lerp(1 - f, f, float2(step));
            float w = w2.x * w2.y;
            if (w < 1e-3 || any(q < 0) || any(q >= int2(refl.size))) continue;
            Near was = Near(refl.old_packed[q]);
            if (was.along <= 0 || abs(was.along - expected) > apart || dot(was.normal, p.normal) < 0.8) continue;
            if (was_soft(refl, q))
            {
                float4 soft = refl.soft[q / 2];
                old += soft * w;
                trend += float4(luminance(soft.rgb), sqrt(now.variance), min(1 / max(now.nearness, 1e-6), kFar), 0) * w;
            }
            else
            {
                old += refl.history[q] * w;
                trend += refl.trend[q] * w;
            }
            weight += w;
        }
    }
    if (weight > 0.01) { old /= weight; trend /= weight; }
    else old = trend = 0;

    float brightness = luminance(now.light), distance = min(1 / max(now.nearness, 1e-6), kFar);
    if (old.w < 0.5) trend = float4(brightness, sqrt(now.variance), distance, 0);
    else if (now.found)
    {
        float before = luminance(old.rgb);
        trend.z = distance;
        old.w = follow(refl, trend, brightness, before, old.w, 1);
    }
    float count = now.found ? min(old.w + 1, refl.max_history) : old.w;
    float3 light = now.found ? lerp(old.rgb, now.light, 1 / max(count, 1)) : old.rgb;
    refl.history_out[pixel] = float4(round_to_half(light, to_unit(hash(pixel.x, pixel.y, refl.frame))), count);
    refl.trend_out[pixel] = min(trend, 60000);
    refl.result_out[pixel] = float4(light, 1);
}
