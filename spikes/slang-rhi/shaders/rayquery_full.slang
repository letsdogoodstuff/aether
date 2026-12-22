// RayQuery through a ParameterBlock, with alpha-test rejection, procedural AABBs,
// transforms, front-face, and use from a fragment shader.
struct Scene { RaytracingAccelerationStructure tlas; StructuredBuffer<float4> materials; };
ParameterBlock<Scene> gScene;
RWStructuredBuffer<float4> output;

struct Hit { float t; uint kind; uint inst; uint prim; bool front; float3 objPos; float3 worldFromObj; };

Hit trace(float2 p)
{
    RayDesc ray; ray.Origin = float3(p, -1); ray.Direction = float3(0, 0, 1); ray.TMin = 0; ray.TMax = 100;
    RayQuery<RAY_FLAG_NONE> q;
    q.TraceRayInline(gScene.tlas, RAY_FLAG_NONE, 0xFF, ray);
    while (q.Proceed())
    {
        if (q.CandidateType() == CANDIDATE_NON_OPAQUE_TRIANGLE)
        {
            // "Alpha test": reject the left half of each triangle instance.
            float2 b = q.CandidateTriangleBarycentrics();
            if (b.x < gScene.materials[q.CandidateInstanceID()].x)
                q.CommitNonOpaqueTriangleHit();
        }
        else
        {
            // Procedural: a plane at object z = 0 inside the box.
            float3 o = q.CandidateObjectRayOrigin();
            float3 d = q.CandidateObjectRayDirection();
            float t = -o.z / d.z;
            if (t > ray.TMin) q.CommitProceduralPrimitiveHit(t);
        }
    }
    Hit h = {};
    h.kind = q.CommittedStatus();
    if (h.kind == COMMITTED_NOTHING) return h;
    h.t = q.CommittedRayT();
    h.inst = q.CommittedInstanceID();
    h.prim = q.CommittedPrimitiveIndex();
    float3 op = q.CommittedObjectRayOrigin() + h.t * q.CommittedObjectRayDirection();
    h.objPos = op;
    h.worldFromObj = mul(q.CommittedObjectToWorld3x4(), float4(op, 1));
    if (h.kind == COMMITTED_TRIANGLE_HIT) h.front = q.CommittedTriangleFrontFace();
    return h;
}

[shader("compute")]
[numthreads(64, 1, 1)]
void computeMain(uint3 tid : SV_DispatchThreadID)
{
    float2 p = (float2(tid.x % 8, tid.x / 8) + 0.5) / 8.0 * 2.0 - 1.0;
    Hit h = trace(p);
    output[tid.x * 3 + 0] = float4(h.t, h.kind, h.inst, h.prim);
    output[tid.x * 3 + 1] = float4(h.objPos, h.front ? 1 : 0);
    output[tid.x * 3 + 2] = float4(h.worldFromObj, 0);
}

[shader("vertex")]
float4 vertexMain(uint vid : SV_VertexID) : SV_Position
{
    float2 c[3] = { float2(-1, -1), float2(3, -1), float2(-1, 3) };
    return float4(c[vid], 0, 1);
}
[shader("fragment")]
float4 fragmentMain(float4 pos : SV_Position) : SV_Target
{
    float2 p = float2(pos.x / 8.0 * 2 - 1, 1 - pos.y / 8.0 * 2);
    Hit h = trace(p);
    return float4(h.t, h.kind, h.inst, h.prim);
}
