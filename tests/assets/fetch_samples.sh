#!/bin/bash
# Downloads the Khronos glTF sample models that assets_samples_tests imports into .cache/gltf-samples,
# at a pinned commit, and checks them against samples.sha256. Nothing is committed: the models have
# their own licences (docs/architecture/assets.md).
set -euo pipefail
here="$(cd "$(dirname "$0")" && pwd)"
out="$here/../../.cache/gltf-samples"
commit=6927e3f720516e33929f0361d564a2c075f4b3d2
mkdir -p "$out"
while read -r sum path; do
  if [ -f "$out/$path" ] && [ "$(shasum -a 256 "$out/$path" | cut -d' ' -f1)" = "$sum" ]; then continue; fi
  mkdir -p "$out/$(dirname "$path")"
  curl -sfL -o "$out/$path" "https://raw.githubusercontent.com/KhronosGroup/glTF-Sample-Assets/$commit/Models/$path"
done < "$here/samples.sha256"
(cd "$out" && shasum -a 256 -c "$here/samples.sha256" >/dev/null)
echo "samples ready in $out"
