#!/bin/sh
# Build evidence in a fresh project. No assets from a host game are needed.
set -eu
here=$(CDPATH= cd -- "$(dirname "$0")" && pwd)
repo=$(cd "$here/../../.." && pwd)
godot=${GODOT_BIN:-/Applications/Godot.app/Contents/MacOS/Godot}
if [ "$(uname -s)" != Darwin ] || [ "$(system_profiler SPDisplaysDataType | grep -c 'Online: Yes')" -lt 2 ]; then
    echo "Requires Metal and a second display." >&2
    exit 2
fi
mkdir -p "$repo/build"
testdir=$(mktemp -d "$repo/build/lighting-test.XXXXXXXX")
echo "Evidence in $testdir/.lab"
if [ -n "${AETHER_KIT_DIR:-}" ]; then
    test -f "$AETHER_KIT_DIR/shaders/.gdignore"
    mkdir -p "$testdir/addons/aether"
    cp -R "$AETHER_KIT_DIR/." "$testdir/addons/aether/"
else
    "$here/../stage.sh" "$testdir/addons/aether"
fi
cp "$here/"*.gd "$testdir/"
cd "$testdir"
mkdir .lab
cat > project.godot <<'EOF'
config_version=5
[application]
config/name="Aether Godot check"
config/features=PackedStringArray("4.8", "Forward Plus")
[display]
window/size/viewport_width=960
window/size/viewport_height=600
window/size/no_focus=true
window/size/initial_screen=1
[rendering]
renderer/rendering_method="forward_plus"
rendering_device/driver.macos="metal"
EOF
check_log() {
    if grep -E 'SCRIPT ERROR|ERROR:|WARNING:|^FAIL|^Aether:' "$1"; then exit 1; fi
}
# In an empty project a first --import may shut Godot 4.8 down immediately
# after the extension is registered. Let discovery finish before that exit.
"$godot" --headless --path . --editor --quit-after 45 >.lab/discovery.log 2>&1
check_log .lab/discovery.log
"$godot" --headless --path . --import >.lab/import.log 2>&1
check_log .lab/import.log
grep -q '^res://addons/aether/aether.gdextension$' .godot/extension_list.cfg
for test in ${AETHER_GODOT_TESTS:-geometry palette follow lights shadows textures paint falloff reach parts decals ranges axes sets prepare mesh_edits carried panels projection stylized}; do
    case "$test" in *[!a-z_]*|"") echo "Invalid test name" >&2; exit 2;; esac
    test -f "$test.gd"
    size=960x600
    if [ "$test" = projection ]; then size=1280x720; fi
    if ! "$repo/tools/heavy.sh" "$godot" --path . --screen 1 --single-window --resolution "$size" \
        --disable-vsync --audio-driver Dummy --script "res://$test.gd" >".lab/$test.log" 2>&1; then
        cat ".lab/$test.log"
        exit 1
    fi
    check_log ".lab/$test.log"
    grep 'checks \[\]' ".lab/$test.log"
done
