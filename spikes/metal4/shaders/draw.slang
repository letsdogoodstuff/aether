struct DrawParams { float4 tint; Texture2D<float4> tex; SamplerState smp; };
ParameterBlock<DrawParams> params;
struct VSOut { float4 pos : SV_Position; float2 uv : TEXCOORD0; };
// Mesh output needs a struct of its own: sharing it with the vertex output or fragment input drops [[user()]] on it.
struct MSOut { float4 pos : SV_Position; float2 uv : TEXCOORD0; };
struct FSIn { float2 uv : TEXCOORD0; };
[shader("vertex")] VSOut vertexMain(uint vid : SV_VertexID)
{
    float2 c[3] = { float2(-1, -1), float2(3, -1), float2(-1, 3) };
    VSOut o; o.pos = float4(c[vid], 0, 1); o.uv = c[vid]; return o;
}
[shader("mesh")][numthreads(1, 1, 1)][outputtopology("triangle")]
void meshMain(out vertices MSOut verts[3], out indices uint3 tris[1])
{
    SetMeshOutputCounts(3, 1);
    float2 c[3] = { float2(-1, -1), float2(1, -1), float2(0, 1) };
    for (int i = 0; i < 3; i++) { MSOut v; v.pos = float4(c[i] * 0.9, 0, 1); v.uv = c[i]; verts[i] = v; }
    tris[0] = uint3(0, 1, 2);
}
[shader("fragment")] float4 fragmentMain(FSIn i) : SV_Target { return params.tex.Sample(params.smp, i.uv) * params.tint; }
