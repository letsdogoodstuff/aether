// Vertex + fragment with vertex buffer input and a parameter block.
struct Globals { float4 tint; Texture2D<float4> tex; SamplerState smp; };
ParameterBlock<Globals> g;
struct VSIn { float2 pos : POSITION; float2 uv : TEXCOORD0; };
struct VSOut { float4 pos : SV_Position; float2 uv : TEXCOORD0; nointerpolation uint id : ID; };

[shader("vertex")]
VSOut vertexMain(VSIn v, uint vid : SV_VertexID)
{
    VSOut o; o.pos = float4(v.pos, 0, 1); o.uv = v.uv; o.id = vid / 3; return o;
}
[shader("fragment")]
float4 fragmentMain(VSOut i) : SV_Target
{
    return g.tex.Sample(g.smp, i.uv) * g.tint;
}
