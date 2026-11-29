#!/bin/sh
# Portable Windows zip, matching the v1.1.2 layout.
set -eu
cd "$(dirname "$0")/.."
version=$(tr -d '[:space:]' < VERSION)
# The build folder to package; BUILD_DIR picks another, such as a release build kept apart from the everyday one.
build=${BUILD_DIR:-build-windows}
dir="GalaxyEditor-${version}-windows-x64"
test -f "$build"/GalaxyEditor.exe
test -f GE-Favorites-RandomMapGeneratorTiles.hpi
test -f GreenWorld.hpi
test -f TA_Features_2013.ccx
command -v zip >/dev/null
rm -rf "$dir" "${dir}.zip"
mkdir -p "$dir"
cp "$build"/GalaxyEditor.exe "$dir/GalaxyEditor.exe"
cp README.md "$dir/README.md"
cp GE-Favorites-RandomMapGeneratorTiles.hpi GreenWorld.hpi TA_Features_2013.ccx "$dir/"
zip -r -X "${dir}.zip" "$dir"
