// The box that specks fly through in their whole lives, through specks.slang's own functions. For specks_test.cpp.
import common;
import specks;
import specks_light;

static const uint kEach = 64, kMoments = 8;  // specks per thread, as in specks_test.cpp

[shader("compute")][numthreads(64, 1, 1)]
void flight(uint3 id : SV_DispatchThreadID)
{
    if (id.x >= params.count) return;
    Emitter e = params.emitters[params.emitter];
    float3 low = 1e9, high = -1e9;
    for (uint i = 0; i < kEach; ++i)
    {
        Speck s = e.speck(id.x * kEach + i);
        for (uint k = 0; k <= kMoments; ++k)
        {
            float part = float(k) / kMoments, radius = 0.5 * e.size * (1 - part);
            float3 p = e.position(s, s.life * part);
            low = min(low, p - radius);
            high = max(high, p + radius);
        }
    }
    params.lit[2 * id.x] = float4(low, 0);
    params.lit[2 * id.x + 1] = float4(high, 0);
}
