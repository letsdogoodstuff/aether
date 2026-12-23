// Alpha-tested rays from Slang: native `intersector` plus an intersection function that calls back into Slang,
// against the RayQuery candidate loop that Slang generates. Both use the same alpha_accept().
struct Ray { float3 o; float tmin; float3 d; float tmax; };
struct AlphaArgs { DescriptorHandle<StructuredBuffer<float2>> uvs; DescriptorHandle<Texture2D<float>> mask; };
struct Params
{
    RaytracingAccelerationStructure tlas;
    StructuredBuffer<Ray> rays;
    RWStructuredBuffer<float2> result;
    StructuredBuffer<uint64_t> tables;   // [0]: intersection function table resource ID
    uint* alphaArgs;
};
ParameterBlock<Params> params;

// Unmangled so the native intersection function in the prelude can call it. The argument pointer is uint* because
// Slang renames structs, and a renamed struct in the signature would not match the forward declaration.
export __extern_cpp bool alpha_accept(uint instance, uint geometry, uint primitive, float2 b, uint* args)
{
    AlphaArgs* a = (AlphaArgs*)args;
    StructuredBuffer<float2> uvs = a.uvs;
    Texture2D<float> mask = a.mask;
    float2 uv = uvs[primitive * 3] * (1 - b.x - b.y) + uvs[primitive * 3 + 1] * b.x + uvs[primitive * 3 + 2] * b.y;
    return mask.Load(int3(int2(clamp(uv, 0.0, 0.9999) * 64), 0)) >= 0.5;
}

void trace_native(RaytracingAccelerationStructure s, StructuredBuffer<uint64_t> tables, float3 o, float tmin, float3 d,
                  float tmax, bool any, out uint4 hit)
{
    __target_switch
    {
    case metal:
        __requirePrelude(R"(
#include <metal_raytracing>
bool alpha_accept(uint instance, uint geometry, uint primitive, metal::float2 b, device uint* args);
[[intersection(triangle, metal::raytracing::triangle_data, metal::raytracing::instancing)]]
bool alpha_isect(uint instance [[user_instance_id]], uint geometry [[geometry_id]], uint primitive [[primitive_id]],
                 metal::float2 b [[barycentric_coord]], device uint* args [[buffer(0)]])
{ return alpha_accept(instance, geometry, primitive, b, args); }
struct AetherTables { metal::raytracing::intersection_function_table<metal::raytracing::triangle_data, metal::raytracing::instancing> ift; };
static void aether_trace(metal::raytracing::instance_acceleration_structure s, device const ulong* tables, metal::float3 o,
                         float tmin, metal::float3 d, float tmax, bool any, thread metal::uint4* hit)
{
    metal::raytracing::intersector<metal::raytracing::triangle_data, metal::raytracing::instancing> it;
    it.assume_geometry_type(metal::raytracing::geometry_type::triangle);
    it.accept_any_intersection(any);
    auto h = it.intersect(metal::raytracing::ray(o, d, tmin, tmax), s, 0xFF, ((device const AetherTables*)tables)->ift);
    bool ok = h.type != metal::raytracing::intersection_type::none;
    *hit = ok ? metal::uint4(as_type<uint>(h.distance), h.primitive_id, h.instance_id, 1) : metal::uint4(0);
}
)");
        __intrinsic_asm "aether_trace($0, $1, $2, $3, $4, $5, $6, $7)";
    }
}

[shader("compute")][numthreads(8, 8, 1)]
void isect(uint3 id : SV_DispatchThreadID)
{
    uint i = id.y * 1024 + id.x; Ray r = params.rays[i]; uint4 h;
    trace_native(params.tlas, params.tables, r.o, r.tmin, r.d, r.tmax, false, h);
    params.result[i] = h.w != 0 ? float2(asfloat(h.x), h.y) : float2(-1, 0);
}

[shader("compute")][numthreads(8, 8, 1)]
void query(uint3 id : SV_DispatchThreadID)
{
    uint i = id.y * 1024 + id.x; Ray r = params.rays[i];
    RayDesc rd; rd.Origin = r.o; rd.TMin = r.tmin; rd.Direction = r.d; rd.TMax = r.tmax;
    RayQuery<RAY_FLAG_NONE> q;
    q.TraceRayInline(params.tlas, 0, 0xFF, rd);
    while (q.Proceed())
        if (q.CandidateType() == CANDIDATE_NON_OPAQUE_TRIANGLE
            && alpha_accept(q.CandidateInstanceID(), q.CandidateGeometryIndex(), q.CandidatePrimitiveIndex(),
                            q.CandidateTriangleBarycentrics(), params.alphaArgs))
            q.CommitNonOpaqueTriangleHit();
    params.result[i] = q.CommittedStatus() == COMMITTED_TRIANGLE_HIT
        ? float2(q.CommittedRayT(), q.CommittedPrimitiveIndex()) : float2(-1, 0);
}
