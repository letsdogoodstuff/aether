// Inputs for the upscaler from the ray-traced picture: depth and motion of a still camera.
struct Params { RWTexture2D<float2> motion; RWTexture2D<float> depth; }
ParameterBlock<Params> params;

[shader("compute")][numthreads(8, 8, 1)]
void still(uint3 pixel : SV_DispatchThreadID)
{
    params.motion[pixel.xy] = float2(0);
    params.depth[pixel.xy] = 0.5;
}
