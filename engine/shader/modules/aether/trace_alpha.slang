// Inline rays that run an alpha test on triangles whose geometry is not opaque. The program defines the test:
//
//     export __extern_cpp bool aether_alpha_accept(uint instance, uint geometry, uint primitive, float2 barycentrics, uint* args)
//
// and the pipeline names it: ComputePipelineDesc::intersection = {.function = "aether_alpha_intersection",
// .arguments = <what args points to>}. `table` is Device::intersection_table() of that same pipeline.
// The device needs Capability::intersection_functions.
module trace_alpha;
import aether.trace;

public typealias IntersectionTable = uint64_t;

public bool trace_any_alpha(RaytracingAccelerationStructure scene, IntersectionTable table, Ray ray, uint mask = 0xFF)
{
    uint4 ids;
    float2 barycentrics;
    native_alpha(scene, table, ray.origin, ray.t_min, ray.direction, ray.t_max, mask, true, ids, barycentrics);
    return asfloat(ids.x) >= 0;
}

public Hit trace_closest_alpha(RaytracingAccelerationStructure scene, IntersectionTable table, Ray ray, uint mask = 0xFF)
{
    uint4 ids;
    float2 barycentrics;
    native_alpha(scene, table, ray.origin, ray.t_min, ray.direction, ray.t_max, mask, false, ids, barycentrics);
    return { asfloat(ids.x), ids.y, ids.z, ids.w, barycentrics };
}

// The same for D3D12 and Vulkan, where an inline ray runs no function of its own: the query stops at each candidate and asks
// `test`, which reads what aether_alpha_accept gets as `args`. No table, and no Capability::intersection_functions.
public interface AlphaTest { bool accept(uint instance, uint geometry, uint primitive, float2 barycentrics); }

public Hit trace_tested<T : AlphaTest>(RaytracingAccelerationStructure scene, T test, Ray ray, uint mask, bool any)
{
    RayQuery<RAY_FLAG_SKIP_PROCEDURAL_PRIMITIVES> q;
    q.TraceRayInline(scene, any ? RAY_FLAG_ACCEPT_FIRST_HIT_AND_END_SEARCH : 0, mask, { ray.origin, ray.t_min, ray.direction, ray.t_max });
    while (q.Proceed())
        if (test.accept(q.CandidateInstanceID(), q.CandidateGeometryIndex(), q.CandidatePrimitiveIndex(), q.CandidateTriangleBarycentrics()))
            q.CommitNonOpaqueTriangleHit();
    if (q.CommittedStatus() != COMMITTED_TRIANGLE_HIT) return { -1, 0, 0, 0, 0 };
    return { q.CommittedRayT(), q.CommittedInstanceID(), q.CommittedGeometryIndex(), q.CommittedPrimitiveIndex(), q.CommittedTriangleBarycentrics() };
}

// `args` is a uint* because Slang renames structs, and the native declaration below must match by name.
extern __extern_cpp bool aether_alpha_accept(uint instance, uint geometry, uint primitive, float2 barycentrics, uint* args);

void native_alpha(RaytracingAccelerationStructure scene, uint64_t table, float3 o, float t_min, float3 d, float t_max, uint mask, bool any,
                  out uint4 ids, out float2 barycentrics)
{
    __target_switch
    {
    case metal:
        __requirePrelude(R"(
#include <metal_raytracing>
bool aether_alpha_accept(uint instance, uint geometry, uint primitive, metal::float2 barycentrics, device uint* args);
[[intersection(triangle, metal::raytracing::triangle_data, metal::raytracing::instancing)]]
bool aether_alpha_intersection(uint instance [[user_instance_id]], uint geometry [[geometry_id]], uint primitive [[primitive_id]],
                               metal::float2 barycentrics [[barycentric_coord]], device uint* args [[buffer(0)]])
{
    return aether_alpha_accept(instance, geometry, primitive, barycentrics, args);
}
struct AetherIntersectionTable { metal::raytracing::intersection_function_table<metal::raytracing::triangle_data, metal::raytracing::instancing> functions; };
static void aether_trace_alpha(metal::raytracing::instance_acceleration_structure scene, ulong table, metal::float3 o, float t_min, metal::float3 d, float t_max,
                               uint mask, bool any, thread metal::uint4* ids, thread metal::float2* barycentrics)
{
    metal::raytracing::intersector<metal::raytracing::triangle_data, metal::raytracing::instancing> i;
    i.assume_geometry_type(metal::raytracing::geometry_type::triangle);
    i.accept_any_intersection(any);
    thread AetherIntersectionTable& t = *(thread AetherIntersectionTable*)&table;
    const auto h = i.intersect(metal::raytracing::ray(o, d, t_min, t_max), scene, mask, t.functions);
    const bool hit = h.type != metal::raytracing::intersection_type::none;
    *ids = hit ? metal::uint4(as_type<uint>(h.distance), h.user_instance_id, h.geometry_id, h.primitive_id) : metal::uint4(as_type<uint>(-1.0f), 0, 0, 0);
    *barycentrics = hit ? h.triangle_barycentric_coord : metal::float2(0);
}
)");
        __intrinsic_asm "aether_trace_alpha($0, $1, $2, $3, $4, $5, $6, $7, $8, $9)";
    }
}
