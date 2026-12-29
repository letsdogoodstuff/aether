// Any intermediate buffer as an image.
import gi_math;
import refl;

ParameterBlock<Refl> refl;

float3 heat(float v) { v = saturate(v); return saturate(float3(v * 3 - 1, 1.5 - abs(v * 3 - 1.5), 1.5 - v * 3)); }

[shader("compute")][numthreads(8, 8, 1)]
void show(uint2 pixel : SV_DispatchThreadID)
{
    if (any(pixel >= refl.size)) return;
    float3 o = 0;
    bool traced = (refl.traced_ray[pixel].y >> 16 & kRayNow) == (refl.frame & kRayNow) && (refl.traced_ray[pixel].y & 0xFFFF) != 0 && refl.depth[pixel] > 0;
    bool quad = is_soft(refl, pixel);
    float4 history = quad ? refl.soft[pixel / 2] : refl.history[pixel];
    switch (refl.shown)
    {
    case 1: o = refl.result[pixel].rgb * refl.scale; break;
    case 2: o = traced ? refl.traced[pixel].rgb * refl.scale : 0; break;
    case 3: o = history.rgb * refl.scale; break;
    case 4: o = heat(history.w / refl.max_history); break;
    case 5: o = quad ? 0 : heat(refl.trend[pixel].z / 10); break;  // quads have no hit distance
    case 6:
    {
        float deviation = quad ? refl.history[early_place(pixel / 2)].w : refl.trend[pixel].y;
        o = heat(deviation / sqrt(max(history.w, 1)) / max(luminance(history.rgb), 1e-4) * 4);
        break;
    }
    case 7: o = float3(refl.surface[pixel].xy, 0); break;
    }
    refl.view_out[pixel] = float4(o, 1);
}
