// Built into a metallib at build time and run without Slang.
import aether.trace;
struct Params { RWStructuredBuffer<uint> result; uint factor; }
ParameterBlock<Params> params;

[shader("compute")][numthreads(16, 1, 1)]
void multiply(uint3 id : SV_DispatchThreadID) { params.result[id.x] = id.x * params.factor; }
