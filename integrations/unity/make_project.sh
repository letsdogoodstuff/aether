#!/bin/bash
# make_project.sh BUILD PROJECT: a new Unity project at PROJECT, with the plug-in from BUILD, and a player from it.
# BUILD is a build directory of the engine, configured with -DAETHER_UNITY=ON. UNITY names another editor.
set -e
here=$(cd "$(dirname "$0")" && pwd); build=$(cd "$1" && pwd); project=$2
unity=${UNITY:-/Applications/Unity/Hub/Editor/7000.0.0a23/Unity.app}
[ -f "$build/unity/aether_unity.dylib" ] || { echo "no plug-in in $build/unity: ninja aether_unity" >&2; exit 1; }
if pgrep -f "Unity.app/Contents/MacOS/Unity( |$)" > /dev/null; then echo "an editor is open, left alone" >&2; exit 75; fi
# Build.Setup recreates Assets/Gen. Refuse an existing path, even if it looks like a test.
mkdir -p "$(dirname "$project")"
mkdir "$project" || { echo "choose a new Unity project directory" >&2; exit 1; }
mkdir -p "$project/Assets/Plugins/macOS" "$project/ProjectSettings"
cp -R "$here/project/" "$project/"
cp "$build/unity/aether_unity.dylib" "$project/Assets/Plugins/macOS/"
# Without its version, Unity takes the project for an old one and fetches 56 more packages from the network.
[ -f "$project/ProjectSettings/ProjectVersion.txt" ] || echo "m_EditorVersion: $(plutil -extract CFBundleVersion raw "$unity/Contents/Info.plist")" > "$project/ProjectSettings/ProjectVersion.txt"
"$unity/Contents/MacOS/Unity" -batchmode -nographics -quit -job-worker-count 6 -projectPath "$project" -logFile "$project/build.log" -buildTarget StandaloneOSX -executeMethod Build.All && code=0 || code=$?
grep -E "^BUILD |error CS|^[A-Za-z.]*Exception:|Aborting batchmode|Registered .* packages" "$project/build.log" | sort -u | head -30
exit $code
