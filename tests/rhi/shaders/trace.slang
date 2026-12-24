// The trace helpers against Slang's RayQuery on the same rays.
import aether.trace;
#ifdef AETHER_NO_POINTERS  // which intersection functions need
typealias IntersectionTable = uint2;
typealias Arguments = StructuredBuffer<uint>;
#else
import aether.trace_alpha;
typealias Arguments = uint*;
#endif

struct Params
{
    RaytracingAccelerationStructure scene;
    StructuredBuffer<Ray> rays;
    RWStructuredBuffer<uint4> result;  // two per ray
    IntersectionTable table;
    Arguments alpha;                   // what the pipeline's intersection arguments hold
    uint count;
    uint mask;
}
ParameterBlock<Params> params;

#ifndef NESTED
#define NESTED 0
#endif
#if NESTED
// Two calls deep, and the compiler has to leave them as calls.
uint nested(uint cell, uint* args)
{
    __target_switch
    {
    case metal:
        __requirePrelude("static __attribute__((noinline)) uint test_inner(uint x, device uint* args) { return x & args[0]; } static __attribute__((noinline)) uint test_outer(uint x, device uint* args) { return test_inner(x + 2, args) + test_inner(x, args); }");
        __intrinsic_asm "test_outer($0, $1)";
    }
}
#endif

// Accepts a checkerboard of 16x16 cells per triangle, by barycentrics, and more on some primitives than on others.
#ifndef AETHER_NO_POINTERS
export __extern_cpp
#endif
bool aether_alpha_accept(uint instance, uint geometry, uint primitive, float2 barycentrics, Arguments args)
{
    uint2 cell = uint2(barycentrics * 16);
#if NESTED
    return nested(cell.x + cell.y + primitive + instance, args) != 0;
#else
    return ((cell.x + cell.y + primitive + instance) & args[0]) != 0;
#endif
}

void store(uint index, Hit h)
{
    params.result[index * 2] = uint4(asuint(h.t), h.instance, h.geometry, h.primitive);
    params.result[index * 2 + 1] = uint4(asuint(h.barycentrics), h.valid() ? 1 : 0, 0);
}
void store_any(uint index, bool hit) { params.result[index * 2] = uint4(hit ? 1 : 0, 0, 0, 0); }

Hit query(Ray ray, bool alpha, uint flags)
{
    RayDesc desc = { ray.origin, ray.t_min, ray.direction, ray.t_max };
    RayQuery<RAY_FLAG_NONE> q;
    q.TraceRayInline(params.scene, flags, params.mask, desc);
    while (q.Proceed())
        if (alpha && q.CandidateType() == CANDIDATE_NON_OPAQUE_TRIANGLE
            && aether_alpha_accept(q.CandidateInstanceID(), q.CandidateGeometryIndex(), q.CandidatePrimitiveIndex(), q.CandidateTriangleBarycentrics(), params.alpha))
            q.CommitNonOpaqueTriangleHit();
    if (q.CommittedStatus() != COMMITTED_TRIANGLE_HIT) return { -1, 0, 0, 0, float2(0) };
    return { q.CommittedRayT(), q.CommittedInstanceID(), q.CommittedGeometryIndex(), q.CommittedPrimitiveIndex(), q.CommittedTriangleBarycentrics() };
}

uint index_of(uint3 id) { return id.y * 1024 + id.x; }

[shader("compute")][numthreads(8, 8, 1)]
void closest(uint3 id : SV_DispatchThreadID) { uint i = index_of(id); if (i < params.count) store(i, trace_closest(params.scene, params.rays[i], params.mask)); }
[shader("compute")][numthreads(8, 8, 1)]
void closest_query(uint3 id : SV_DispatchThreadID) { uint i = index_of(id); if (i < params.count) store(i, query(params.rays[i], false, RAY_FLAG_FORCE_OPAQUE)); }
[shader("compute")][numthreads(8, 8, 1)]
void any(uint3 id : SV_DispatchThreadID) { uint i = index_of(id); if (i < params.count) store_any(i, trace_any(params.scene, params.rays[i], params.mask)); }
[shader("compute")][numthreads(8, 8, 1)]
void any_query(uint3 id : SV_DispatchThreadID) { uint i = index_of(id); if (i < params.count) store_any(i, query(params.rays[i], false, RAY_FLAG_FORCE_OPAQUE | RAY_FLAG_ACCEPT_FIRST_HIT_AND_END_SEARCH).valid()); }
#ifndef AETHER_NO_POINTERS
[shader("compute")][numthreads(8, 8, 1)]
void closest_alpha(uint3 id : SV_DispatchThreadID) { uint i = index_of(id); if (i < params.count) store(i, trace_closest_alpha(params.scene, params.table, params.rays[i], params.mask)); }
#endif
[shader("compute")][numthreads(8, 8, 1)]
void closest_alpha_query(uint3 id : SV_DispatchThreadID) { uint i = index_of(id); if (i < params.count) store(i, query(params.rays[i], true, 0)); }
#ifndef AETHER_NO_POINTERS
[shader("compute")][numthreads(8, 8, 1)]
void any_alpha(uint3 id : SV_DispatchThreadID) { uint i = index_of(id); if (i < params.count) store_any(i, trace_any_alpha(params.scene, params.table, params.rays[i], params.mask)); }
#endif
[shader("compute")][numthreads(8, 8, 1)]
void any_alpha_query(uint3 id : SV_DispatchThreadID) { uint i = index_of(id); if (i < params.count) store_any(i, query(params.rays[i], true, RAY_FLAG_ACCEPT_FIRST_HIT_AND_END_SEARCH).valid()); }
