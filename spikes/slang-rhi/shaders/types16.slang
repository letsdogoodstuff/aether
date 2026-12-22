// 16-bit types in storage and arithmetic.
struct S16 { float16_t a; float16_t b; int16_t c; uint16_t d; };
StructuredBuffer<S16> input;
RWStructuredBuffer<float16_t2> outF;
RWStructuredBuffer<uint16_t> outU;

[shader("compute")]
[numthreads(4, 1, 1)]
void computeMain(uint3 tid : SV_DispatchThreadID)
{
    S16 s = input[tid.x];
    outF[tid.x] = float16_t2(s.a * s.b, s.a + s.b);
    outU[tid.x] = uint16_t(s.d + uint16_t(s.c));
}
