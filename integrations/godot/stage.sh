#!/bin/sh
# Stage a complete, movable add-on, without a project's imports or build dependencies.
set -eu
here=$(CDPATH= cd -- "$(dirname "$0")" && pwd)
build=${AETHER_BUILD:-"$here/../../build/release"}
dest=${1:?Provide a new directory ending in addons/aether}
if [ -e "$dest" ] || [ -L "$dest" ]; then
    echo "Choose a new destination. Refusing to replace $dest." >&2
    exit 2
fi
for file in godot/aether_godot.dylib godot/packages.txt shaders/painted.shader shaders/skin.shader; do
    if [ ! -s "$build/$file" ]; then
        echo "Missing $build/$file. Build the aether_godot target first." >&2
        exit 1
    fi
done
while IFS= read -r package; do
    if [ ! -s "$package" ]; then
        echo "Missing shader package $package. Rebuild the aether_godot target." >&2
        exit 1
    fi
done < "$build/godot/packages.txt"
mkdir -p "$(dirname "$dest")"
mkdir "$dest"
mkdir "$dest/bin" "$dest/shaders"
cp "$here/addon/aether.gdextension" "$here/addon/aether_view.gd" "$here/addon/aether_figure.gdshader" "$dest/"
cp "$build/godot/aether_godot.dylib" "$dest/bin/"
while IFS= read -r package; do
    cp "$package" "$dest/shaders/"
done < "$build/godot/packages.txt"
: > "$dest/shaders/.gdignore"
echo "Staged Aether at $dest"
