#pragma once
#include "scenes.h"
#include <memory>

struct CpuHit { double t = -1; uint32_t id = 0xffffffffu; };

// Double-precision two-level BVH tracer, independent of Metal. bruteForce() skips the BVH.
class CpuTracer {
public:
  explicit CpuTracer(const Scene& s);
  ~CpuTracer();
  CpuHit trace(const RayRec& r, bool alphaTest) const;
  CpuHit bruteForce(const RayRec& r, bool alphaTest) const;
private:
  struct Impl; std::unique_ptr<Impl> p;
};
