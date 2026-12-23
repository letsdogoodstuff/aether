// Amplification (Metal object) + mesh + fragment. FSIn is deliberately a separate type: see mesh_shared_struct.slang.
struct FSIn { float3 col : COLOR; };
struct Payload { float scale; };
struct V { float4 pos : SV_Position; float3 col : COLOR; };

groupshared Payload payload;
[shader("amplification")]
[numthreads(1, 1, 1)]
void taskMain()
{
    payload.scale = 0.9;
    DispatchMesh(1, 1, 1, payload);
}
[shader("mesh")]
[numthreads(1, 1, 1)]
[outputtopology("triangle")]
void meshMain(in payload Payload p, out vertices V verts[3], out indices uint3 tris[1])
{
    SetMeshOutputCounts(3, 1);
    float2 c[3] = { float2(-1, -1), float2(1, -1), float2(0, 1) };
    for (int i = 0; i < 3; i++) { V v; v.pos = float4(c[i] * p.scale, 0, 1); v.col = float3(0, 1, 0); verts[i] = v; }
    tris[0] = uint3(0, 1, 2);
}
[shader("fragment")]
float4 fragmentMain(FSIn i) : SV_Target { return float4(i.col, 1); }
