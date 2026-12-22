// Fallback (b): a Slang target intrinsic wrapping native MSL, behind an ordinary Slang function.
struct Ray { float3 o; float tmin; float3 d; float tmax; };
RaytracingAccelerationStructure scene;
StructuredBuffer<Ray> rays;
RWStructuredBuffer<float> result;

float traceAny(RaytracingAccelerationStructure s, float3 o, float tmin, float3 d, float tmax)
{
    __target_switch
    {
    case metal:
        __requirePrelude(R"(
#include <metal_raytracing>
static float aetherTraceAny(metal::raytracing::instance_acceleration_structure s, float3 o, float tmin, float3 d, float tmax)
{
    metal::raytracing::intersection_params p;
    p.accept_any_intersection(true);
    metal::raytracing::intersection_query<metal::raytracing::triangle_data, metal::raytracing::instancing> q;
    q.reset(metal::raytracing::ray(o, d, tmin, tmax), s, 0xFF, p);
    while (q.next()) {}
    return q.get_committed_intersection_type() == metal::raytracing::intersection_type::triangle ? q.get_committed_distance() : -1.0f;
}
)");
        __intrinsic_asm "aetherTraceAny($0, $1, $2, $3, $4)";
    default:
        RayDesc rd; rd.Origin = o; rd.TMin = tmin; rd.Direction = d; rd.TMax = tmax;
        RayQuery<RAY_FLAG_ACCEPT_FIRST_HIT_AND_END_SEARCH> q;
        q.TraceRayInline(s, 0, 0xFF, rd);
        while (q.Proceed()) {}
        return q.CommittedStatus() == COMMITTED_TRIANGLE_HIT ? q.CommittedRayT() : -1;
    }
}
[shader("compute")][numthreads(8, 8, 1)]
void anyhit(uint3 tid : SV_DispatchThreadID)
{
    uint i = tid.y * 1024 + tid.x;
    Ray r = rays[i];
    result[i] = traceAny(scene, r.o, r.tmin, r.d, r.tmax);
}
