// Inline ray tracing against a two-level acceleration structure.
RaytracingAccelerationStructure scene;
RWStructuredBuffer<float4> output;

[shader("compute")]
[numthreads(64, 1, 1)]
void computeMain(uint3 tid : SV_DispatchThreadID)
{
    // 64 rays in an 8x8 grid over [-1,1]^2, looking +z.
    float2 p = (float2(tid.x % 8, tid.x / 8) + 0.5) / 8.0 * 2.0 - 1.0;
    RayDesc ray;
    ray.Origin = float3(p, -1);
    ray.Direction = float3(0, 0, 1);
    ray.TMin = 0.0;
    ray.TMax = 100.0;
    RayQuery<RAY_FLAG_NONE> q;
    q.TraceRayInline(scene, RAY_FLAG_NONE, 0xFF, ray);
    while (q.Proceed())
    {
        if (q.CandidateType() == CANDIDATE_NON_OPAQUE_TRIANGLE)
            q.CommitNonOpaqueTriangleHit();
    }
    if (q.CommittedStatus() == COMMITTED_TRIANGLE_HIT)
    {
        float2 b = q.CommittedTriangleBarycentrics();
        output[tid.x] = float4(q.CommittedRayT(), float(q.CommittedInstanceID()) + 100.0 * float(q.CommittedInstanceIndex()) + 10000.0 * float(q.CommittedPrimitiveIndex()), b.x, b.y);
    }
    else
        output[tid.x] = float4(-1, -1, 0, 0);
}
