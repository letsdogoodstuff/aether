// How often a ray is told of each triangle that is not opaque.
struct Ray { float3 origin; float t_min; float3 direction; float t_max; }
struct Params
{
    RaytracingAccelerationStructure scene;
    StructuredBuffer<Ray> rays;
    RWStructuredBuffer<uint4> output;  // two per ray: triangles met, times told again of one of them, triangles that did not fit in the list,
}                                      // then repeats at other barycentrics, and the most that was told between a triangle and its repeat
ParameterBlock<Params> params;
static const uint kMost = 256;
struct Told { uint primitive, when; float2 barycentrics; }

[shader("compute")]
[numthreads(64, 1, 1)]
void computeMain(uint3 id : SV_DispatchThreadID)
{
    Ray r = params.rays[id.x];
    RayDesc ray = { r.origin, r.t_min, r.direction, r.t_max };
    Told seen[kMost] = {};
    uint count = 0, again = 0, left_out = 0, elsewhere = 0, apart = 0, told = 0;
    RayQuery<RAY_FLAG_NONE> q;
    q.TraceRayInline(params.scene, RAY_FLAG_NONE, 0xFF, ray);
    while (q.Proceed())
    {
        if (q.CandidateType() != CANDIDATE_NON_OPAQUE_TRIANGLE) continue;
        uint primitive = q.CandidatePrimitiveIndex();
        float2 barycentrics = q.CandidateTriangleBarycentrics();
        ++told;
        uint i = 0;
        while (i < count && seen[i].primitive != primitive) ++i;
        if (i < count)
        {
            ++again;
            if (any(asuint(seen[i].barycentrics) != asuint(barycentrics))) ++elsewhere;
            apart = max(apart, told - seen[i].when - 1);
            seen[i].when = told;
        }
        else if (count < kMost) seen[count++] = { primitive, told, barycentrics };
        else ++left_out;
    }
    params.output[id.x * 2] = uint4(count, again, left_out, 0);
    params.output[id.x * 2 + 1] = uint4(elsewhere, apart, 0, 0);
}
