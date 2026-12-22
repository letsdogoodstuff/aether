#!/bin/bash
# Compile one tiny shader per RayQuery method for Metal and report which ones work end to end.
set -uo pipefail
cd "$(dirname "$0")/.."
SLANGC=../../.toolchain/slang/bin/slangc
mkdir -p out/probe
probe() { # name, when(candidate|committed|any), expression
  local body="q.Proceed();"
  cat > out/probe/$1.slang <<EOT
RaytracingAccelerationStructure scene; RWStructuredBuffer<float> o;
[shader("compute")][numthreads(1,1,1)] void computeMain()
{ RayDesc r; r.Origin=float3(0); r.Direction=float3(0,0,1); r.TMin=0; r.TMax=1;
  RayQuery<RAY_FLAG_NONE> q; q.TraceRayInline(scene, 0, 0xFF, r); $body $2 }
EOT
  if ! $SLANGC out/probe/$1.slang -entry computeMain -stage compute -target metal -o out/probe/$1.metal > out/probe/$1.log 2>&1; then
    echo "$1: SLANG-FAIL $(grep -m1 error out/probe/$1.log)"
  elif ! xcrun metal -std=metal3.2 -c out/probe/$1.metal -o out/probe/$1.air > out/probe/$1.log 2>&1; then
    echo "$1: METAL-FAIL $(grep -m1 error out/probe/$1.log)"
  else echo "$1: ok"; fi
}
for m in CommittedStatus CommittedRayT CommittedInstanceIndex CommittedInstanceID CommittedGeometryIndex \
         CommittedPrimitiveIndex CommittedTriangleBarycentrics CommittedTriangleFrontFace CommittedObjectRayOrigin \
         CommittedObjectRayDirection CommittedInstanceContributionToHitGroupIndex WorldRayOrigin WorldRayDirection \
         RayTMin RayFlags CandidateType CandidateTriangleRayT CandidateProceduralPrimitiveNonOpaque CandidateInstanceID \
         CandidateGeometryIndex CandidatePrimitiveIndex CandidateInstanceContributionToHitGroupIndex; do
  probe $m "o[0] = float(q.$m()$( [[ $m == CommittedTriangleBarycentrics ]] && echo .x )$( [[ $m =~ Ray(Origin|Direction)$ ]] && echo .x ));"
done
for m in CommittedObjectToWorld3x4 CommittedWorldToObject3x4 CommittedObjectToWorld4x3 CommittedWorldToObject4x3 CandidateObjectToWorld3x4 CandidateWorldToObject3x4; do
  probe $m "o[0] = q.$m()[0][1];"
done
probe Abort "q.Abort();"
probe AllocateRayQueryTemplateFlags "RayQuery<RAY_FLAG_FORCE_OPAQUE> p; p.TraceRayInline(scene, 0, 0xFF, r); p.Proceed(); o[0]=p.CommittedRayT();"
# Flag that the generated helper has to translate: does any code handle RAY_FLAG_ACCEPT_FIRST_HIT_AND_END_SEARCH (0x04)?
probe AcceptFirstHit "RayQuery<RAY_FLAG_ACCEPT_FIRST_HIT_AND_END_SEARCH> s; s.TraceRayInline(scene, 0, 0xFF, r); s.Proceed(); o[0]=s.CommittedRayT();"
echo "--- handling of flag 0x04 / accept_any_intersection in generated MSL:"
grep -nE 'accept_any|0x0?4\b|4U' out/probe/AcceptFirstHit.metal || echo "NONE: the flag is silently dropped"
