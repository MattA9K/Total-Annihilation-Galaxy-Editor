#!/bin/sh
# Portable Linux archive, matching the v1.1.2 layout: the program, README.md,
# and the companion tileset and feature archives in one directory.
set -eu
cd "$(dirname "$0")/.."
version=$(tr -d '[:space:]' < VERSION)
# The build folder to package; BUILD_DIR picks another, such as a release build kept apart from the everyday one.
build=${BUILD_DIR:-build}
dir="GalaxyEditor-${version}-linux-x64"
test -f "$build"/galaxy-editor
test -f GE-Favorites-RandomMapGeneratorTiles.hpi
test -f GreenWorld.hpi
test -f TA_Features_2013.ccx
rm -rf "$dir" "${dir}.tar.gz"
mkdir -p "$dir"
cp "$build"/galaxy-editor "$dir/galaxy-editor"
cp README.md "$dir/README.md"
cp GE-Favorites-RandomMapGeneratorTiles.hpi GreenWorld.hpi TA_Features_2013.ccx "$dir/"
tar -czf "${dir}.tar.gz" "$dir"
