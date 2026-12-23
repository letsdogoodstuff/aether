// Applies short-range occlusion to the averaged light, and writes the result of the frame.
import gi_math;
import gi;

ParameterBlock<Gi> gi;

[shader("compute")][numthreads(8, 8, 1)]
void occlude(uint2 pixel : SV_DispatchThreadID)
{
    if (any(pixel >= gi.view.size)) return;
    gi.occlusion_out[pixel] = float2(1, 0);
    gi.result_out[pixel] = float4(gi.history[pixel].rgb, 1);
}
