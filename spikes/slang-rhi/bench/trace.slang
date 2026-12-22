// Ray throughput kernels. Binding order: scene, rays, output.
struct Ray { float3 o; float tmin; float3 d; float tmax; };
RaytracingAccelerationStructure scene;
StructuredBuffer<Ray> rays;
RWStructuredBuffer<float> result;

__generic<let F : uint>
void traceSlang(uint i)
{
    Ray r = rays[i];
    RayDesc rd; rd.Origin = r.o; rd.TMin = r.tmin; rd.Direction = r.d; rd.TMax = r.tmax;
    RayQuery<F> q;
    q.TraceRayInline(scene, 0, 0xFF, rd);
    while (q.Proceed()) {}
    result[i] = q.CommittedStatus() == COMMITTED_TRIANGLE_HIT ? q.CommittedRayT() : -1;
}
[shader("compute")][numthreads(8, 8, 1)]
void closest(uint3 tid : SV_DispatchThreadID) { traceSlang<0>(tid.y * 1024 + tid.x); }
[shader("compute")][numthreads(8, 8, 1)]
void anyhit(uint3 tid : SV_DispatchThreadID) { traceSlang<4>(tid.y * 1024 + tid.x); } // RAY_FLAG_ACCEPT_FIRST_HIT_AND_END_SEARCH
