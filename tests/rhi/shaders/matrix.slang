// One matrix, reached in every way a shader can: all must transform alike.
#ifdef AETHER_NO_POINTERS
typealias Matrices = StructuredBuffer<float4x4>;
#else
typealias Matrices = float4x4*;
#endif
struct Params { float4x4 direct; StructuredBuffer<float4x4> buffer; Matrices pointer; RWStructuredBuffer<float4> result; float4 v; }
ParameterBlock<Params> params;

[shader("compute")][numthreads(1, 1, 1)]
void transform()
{
    params.result[0] = mul(params.v, params.direct);
    params.result[1] = mul(params.v, params.buffer[1]);
    params.result[2] = mul(params.v, params.pointer[1]);
}
