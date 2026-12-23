// ParameterBlock containing constants, texture, sampler, buffers, nested block.
struct Inner { float4 tint; StructuredBuffer<float4> extra; };
struct Material { float4 color; Texture2D<float4> tex; SamplerState smp; StructuredBuffer<float4> data; Inner inner; };
ParameterBlock<Material> matA;
ParameterBlock<Material> matB;
RWStructuredBuffer<float4> output;

[shader("compute")]
[numthreads(1, 1, 1)]
void computeMain()
{
    output[0] = matA.color + matA.tex.SampleLevel(matA.smp, float2(0.5), 0) + matA.data[0] + matA.inner.tint + matA.inner.extra[0];
    output[1] = matB.color + matB.tex.SampleLevel(matB.smp, float2(0.5), 0) + matB.data[0] + matB.inner.tint + matB.inner.extra[0];
}
