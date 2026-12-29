# Verify a Godot build

Rebuild `aether_godot` once after upgrading to this packaging workflow.
The CMake target uses Python 3 and its standard library to record a fingerprint
of the Aether native sources and the hashes of the linked library and every
renderer shader in `build/release/godot/AETHER_BUILD.json`. Paths inside the
record are relative to the add-on. The record contains no local checkout path.

From a configured Aether checkout, use a fresh staging directory and ZIP name.

```sh
export AETHER_BUILD="$PWD/build/release"
AETHER_HEAVY_KIND=build tools/heavy.sh cmake --build "$AETHER_BUILD" --target aether_godot --parallel 5
integrations/godot/stage.sh build/preview/addons/aether
python3 -B integrations/godot/pack.py build/Aether-Godot.zip
python3 -B integrations/godot/install.py build/Aether-Godot.zip /path/to/game --source
```

Staging allows local add-on script edits. Both staging and packaging reject
changed native inputs, missing or substituted outputs and mixed shader sets.
Rebuild after renderer, binding or shader edits. If files in the build tree
were replaced by hand, use a clean build directory. Commit the runtime
sources and scripts before creating a distributable ZIP.

The ZIP includes the record alongside its checksums. Ordinary verification
and installation still accept older archives. Add `--source` for a strict check
against the Git checkout containing the installer. This requires a recorded
build, the packaged commit in the current branch's ancestry, matching Aether
inputs and matching scripts. A separate checkout works without a build tree,
including after unrelated commits. Append `--install` to replace the add-on
after closing the editor and game. See [installation and backups](README.md#check-and-update-a-project).

These checks detect accidental mismatches in a trusted build. They do not
authenticate the publisher, reproduce the compiler or verify external SDKs.
Run `python3 -B integrations/godot/tests/kit_test.py` for the disk-only checks.
