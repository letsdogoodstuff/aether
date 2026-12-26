#pragma once

#include <string>

namespace test {

// A figure as an importer finds it, as a GLB: a body on two joints, a sword on the upper one, and the clips Lean and Rise.
// Upright, 2 m high: "arm" at the ground moves the lower half, "hand" 1 m up the rest. The sword is 1 m further up.
std::string figure_glb();

// A smaller one for layers: joints hips (1 m up) > spine (0.5 higher) > arm (0.3 aside, 0.5 higher), and hips > leg (0.2 aside,
// 0.5 lower), with a blade on the arm and the clips, 1 s each:
//   Walk    the leg goes 1 m to +X, the spine leans 0.1 to +Z
//   Attack  the arm goes 1 m up, the spine is upright, and the leg is thrown to x = 5
//   Breathe the spine from 0.2 to 0.4 above where the file has it
std::string walker_glb();

}  // namespace test
