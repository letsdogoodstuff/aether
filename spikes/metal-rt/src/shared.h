// Layouts shared by the C++ host and the Metal shaders.
#pragma once
#ifdef __METAL_VERSION__
#include <metal_stdlib>
typedef metal::packed_float3 pf3;
typedef metal::float4 f4;
typedef metal::uint u32;
#else
#include <simd/simd.h>
#include <cstdint>
struct pf3 { float x, y, z; };
typedef simd_float4 f4;
typedef uint32_t u32;
#endif

struct RayRec { pf3 o; float tmax; pf3 d; float tmin; };   // 32 bytes; tmax <= 0 means inactive
struct HitRec { float t; u32 id; };                        // t < 0 means miss; inst:14 | geom:1 | prim:17
struct PrimData { u32 uv[3]; u32 mat; u32 nrm; };          // half2 uvs, material, oct snorm16 object normal
struct GSample { f4 posMat; f4 nrm; };                     // w of posMat = material, -1 for sky
struct Material { f4 albedo; f4 emission; };
struct InstanceXform { f4 c0, c1, c2, c3; };               // object to world; uniform scale only
struct RectLight { f4 corner, eu, ev, emission; };

struct Params {
  f4 camPos, camR, camU, camF;                             // camR, camU already scaled by the fov
  f4 sunDir, sunColor, skyColor;
  RectLight lights[4];
  u32 width, height, seed, workload;
  u32 numLights, order;                                    // numLights == 0 means sun and sky
  float roughness, aoRadius;
  float eps, tmaxScene;
  u32 frame, pad;
};

enum Workload { W_PRIMARY = 0, W_DIFFUSE, W_REFLECT, W_SHADOW, W_AO,
                W_DIFFUSE_TILE, W_SCREEN_PROBE, W_WORLD_PROBE };
enum Order { O_NATURAL = 0, O_DIRMAJOR, O_SHUFFLE };
#define MASK_W 256
#define MASK_H 128
