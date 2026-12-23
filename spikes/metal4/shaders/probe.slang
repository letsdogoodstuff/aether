// Kernels for the Metal 4 command-model probe. One block, so every entry point has the same single binding.
struct Params
{
    RaytracingAccelerationStructure tlas;
    RWStructuredBuffer<float4> hits;
    RWStructuredBuffer<uint> args;
    RWStructuredBuffer<uint> data;
    RWTexture2D<float4> color;
    RWTexture2D<float> depth;
    RWTexture2D<float2> motion;
    uint count;
    uint loops;
    float2 jitter;
    uint seed;
};
ParameterBlock<Params> params;

[shader("compute")][numthreads(64, 1, 1)]
void rays(uint3 tid : SV_DispatchThreadID)
{
    float2 p = (float2(tid.x % 8, tid.x / 8) + 0.5) / 8.0 * 2.0 - 1.0;
    RayDesc ray; ray.Origin = float3(p, -1); ray.Direction = float3(0, 0, 1); ray.TMin = 0; ray.TMax = 100;
    RayQuery<RAY_FLAG_NONE> q;
    q.TraceRayInline(params.tlas, RAY_FLAG_NONE, 0xFF, ray);
    while (q.Proceed()) {}
    params.hits[tid.x] = q.CommittedStatus() == COMMITTED_TRIANGLE_HIT
        ? float4(q.CommittedRayT(), q.CommittedInstanceID(), q.CommittedTriangleBarycentrics()) : float4(-1, 0, 0, 0);
}
[shader("compute")][numthreads(1, 1, 1)]
void write_args(uint3 tid : SV_DispatchThreadID) { params.args[0] = params.count / 64; params.args[1] = 1; params.args[2] = 1; }

[shader("compute")][numthreads(64, 1, 1)]
void add_one(uint3 tid : SV_DispatchThreadID)
{
    // Slow enough that an unsynchronized reader overlaps it.
    uint v = params.data[tid.x], x = v;
    for (uint i = 0; i < params.loops; i++) x = x * 1664525u + 1013904223u;
    params.data[tid.x] = v + 1 + (x == 0x12345678u ? params.loops >> 31 : 0u);
}
[shader("compute")][numthreads(64, 1, 1)]
void busy(uint3 tid : SV_DispatchThreadID)
{
    float x = tid.x * 1e-3;
    for (uint i = 0; i < params.loops; i++) x = sin(x) * 1.7 + 0.3;
    params.data[tid.x] = asuint(x);
}
// Animated checker for the temporal scaler: static scene, jittered samples, zero motion.
[shader("compute")][numthreads(8, 8, 1)]
void fx_input(uint3 tid : SV_DispatchThreadID)
{
    float2 p = (float2(tid.xy) + 0.5 + params.jitter) / 16.0;
    float c = ((int(floor(p.x)) + int(floor(p.y))) & 1) != 0 ? 1.0 : 0.1;
    params.color[tid.xy] = float4(c, c * 0.5, 0.2, 1);
    params.depth[tid.xy] = 0.5;
    params.motion[tid.xy] = float2(0);
}
