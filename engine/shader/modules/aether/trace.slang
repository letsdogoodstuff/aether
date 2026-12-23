// Inline rays for compute shaders. On Metal these use the native `intersector`: Slang's RayQuery always runs the whole
// candidate loop, so an any-hit ray does not stop at the first hit (docs/adr/0002-shaders-and-rhi.md).
module trace;

public struct Ray
{
    public float3 origin;
    public float t_min;
    public float3 direction;
    public float t_max;
}

public struct Hit
{
    public float t;            // negative: no hit
    public uint instance;      // TlasInstance::id
    public uint geometry;      // index into BlasDesc::triangles
    public uint primitive;
    public float2 barycentrics;
    public bool valid() { return t >= 0; }
}

// Both treat every triangle as opaque and ignore boxes. For alpha-tested geometry use aether.trace_alpha.
public bool trace_any(RaytracingAccelerationStructure scene, Ray ray, uint mask = 0xFF)
{
    return native_any(scene, ray.origin, ray.t_min, ray.direction, ray.t_max, mask);
}

public Hit trace_closest(RaytracingAccelerationStructure scene, Ray ray, uint mask = 0xFF)
{
    uint4 ids;
    float2 barycentrics;
    native_closest(scene, ray.origin, ray.t_min, ray.direction, ray.t_max, mask, ids, barycentrics);
    return { asfloat(ids.x), ids.y, ids.z, ids.w, barycentrics };
}

bool native_any(RaytracingAccelerationStructure scene, float3 o, float t_min, float3 d, float t_max, uint mask)
{
    __target_switch
    {
    case metal:
        __requirePrelude(R"(
#include <metal_raytracing>
static bool aether_trace_any(metal::raytracing::instance_acceleration_structure scene, metal::float3 o, float t_min, metal::float3 d, float t_max, uint mask)
{
    metal::raytracing::intersector<metal::raytracing::triangle_data, metal::raytracing::instancing> i;
    i.assume_geometry_type(metal::raytracing::geometry_type::triangle);
    i.force_opacity(metal::raytracing::forced_opacity::opaque);
    i.accept_any_intersection(true);
    return i.intersect(metal::raytracing::ray(o, d, t_min, t_max), scene, mask).type != metal::raytracing::intersection_type::none;
}
)");
        __intrinsic_asm "aether_trace_any($0, $1, $2, $3, $4, $5)";
    case hlsl: case spirv:
        RayQuery<RAY_FLAG_FORCE_OPAQUE | RAY_FLAG_SKIP_PROCEDURAL_PRIMITIVES | RAY_FLAG_ACCEPT_FIRST_HIT_AND_END_SEARCH> q;
        q.TraceRayInline(scene, 0, mask, { o, t_min, d, t_max });
        q.Proceed();
        return q.CommittedStatus() == COMMITTED_TRIANGLE_HIT;
    }
}

void native_closest(RaytracingAccelerationStructure scene, float3 o, float t_min, float3 d, float t_max, uint mask,
                    out uint4 ids, out float2 barycentrics)
{
    __target_switch
    {
    case metal:
        __requirePrelude(R"(
#include <metal_raytracing>
static void aether_trace_closest(metal::raytracing::instance_acceleration_structure scene, metal::float3 o, float t_min, metal::float3 d, float t_max, uint mask,
                                 thread metal::uint4* ids, thread metal::float2* barycentrics)
{
    metal::raytracing::intersector<metal::raytracing::triangle_data, metal::raytracing::instancing> i;
    i.assume_geometry_type(metal::raytracing::geometry_type::triangle);
    i.force_opacity(metal::raytracing::forced_opacity::opaque);
    const auto h = i.intersect(metal::raytracing::ray(o, d, t_min, t_max), scene, mask);
    const bool hit = h.type != metal::raytracing::intersection_type::none;
    *ids = hit ? metal::uint4(as_type<uint>(h.distance), h.user_instance_id, h.geometry_id, h.primitive_id) : metal::uint4(as_type<uint>(-1.0f), 0, 0, 0);
    *barycentrics = hit ? h.triangle_barycentric_coord : metal::float2(0);
}
)");
        __intrinsic_asm "aether_trace_closest($0, $1, $2, $3, $4, $5, $6, $7)";
    case hlsl: case spirv:
        RayQuery<RAY_FLAG_FORCE_OPAQUE | RAY_FLAG_SKIP_PROCEDURAL_PRIMITIVES> q;
        q.TraceRayInline(scene, 0, mask, { o, t_min, d, t_max });
        q.Proceed();
        bool hit = q.CommittedStatus() == COMMITTED_TRIANGLE_HIT;
        ids = hit ? uint4(asuint(q.CommittedRayT()), q.CommittedInstanceID(), q.CommittedGeometryIndex(), q.CommittedPrimitiveIndex()) : uint4(asuint(-1.0), 0, 0, 0);
        barycentrics = hit ? q.CommittedTriangleBarycentrics() : 0;
    }
}
