// Packs a normal the way the G-buffer does, for placement_test.cpp.
import gi_math;

struct Params { StructuredBuffer<float4> normal; RWStructuredBuffer<uint> packed; }
ParameterBlock<Params> params;

[shader("compute")][numthreads(1, 1, 1)]
void pack() { params.packed[0] = pack_normal(params.normal[0].xyz); }
