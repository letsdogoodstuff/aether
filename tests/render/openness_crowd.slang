// Crowds of threads that want the same new cells of openness.slang, through its own functions. For openness_test.cpp.
import openness;

static const uint kWanted = 64;  // cells per call, as in openness_test.cpp

[shader("compute")][numthreads(64, 1, 1)]
void crowd(uint id : SV_DispatchThreadID)
{
    uint wanted = params.limit != 0 ? id / 64 % kWanted : id % kWanted;  // whether the threads of a group want the same one
    uint cell = find(int3(int(wanted), int(params.turn), 0), 0, 2, true);
    if (cell == kNone) return;
    add(cell * kWords + 1, 1);
    add(cell * kWords + 2, id & 1);
}
