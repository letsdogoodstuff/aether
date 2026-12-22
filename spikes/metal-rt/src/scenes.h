#pragma once
#include "shared.h"
#include <string>
#include <vector>

struct Mesh {
  std::string name;
  std::vector<simd_float3> pos;
  // Geometry 0 is opaque, geometry 1 is alpha tested. Either may be empty.
  std::vector<uint32_t> idx[2];
  std::vector<PrimData> prim[2];
  size_t tris() const { return prim[0].size() + prim[1].size(); }
};
struct Instance { uint32_t mesh; simd_float4x4 xf; };

struct Scene {
  std::string name;
  std::vector<Mesh> meshes;
  std::vector<Instance> instances;
  std::vector<Material> materials;
  std::vector<simd_float4> probes;   // 80 x 45 world-space probes
  std::vector<uint8_t> mask;         // MASK_W x MASK_H, 0 or 255
  Params params{};                   // camera and lights; size fields are set per run
  bool hasAlpha = false;
  size_t uniqueTris() const, instancedTris() const, instancedAlphaTris() const;
};

Scene makeCornell();
Scene makeInterior();
Scene makeOutdoor();
Mesh makeNoisySphere(uint32_t nu, uint32_t nv, float noise, float phase, uint32_t mat);
Mesh makeTree(uint32_t seed, uint32_t leaves, uint32_t matBark, uint32_t matLeaf);
void setCamera(Params& p, simd_float3 pos, simd_float3 at, float fovYDeg);
