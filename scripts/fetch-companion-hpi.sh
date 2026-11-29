#!/bin/sh
# Copy the archives that portable releases place beside the app: the random map
# tileset, GreenWorld.hpi, and TA_Features_2013.ccx, whose trees, rocks and other
# features the random map generator places. They are published with the GitHub
# releases and are not stored in git. Pass a tag to read them from that release.
# The release may attach the files directly, or include them inside its Linux archive.
set -eu
root=$(CDPATH= cd -- "$(dirname "$0")/.." && pwd)
cd "$root"
tag=${1:-hpi-1.2.0}
files="GE-Favorites-RandomMapGeneratorTiles.hpi GreenWorld.hpi TA_Features_2013.ccx"

missing=""
for file in $files; do
  if [ ! -f "$file" ]; then
    if [ -f "build/$file" ]; then
      cp "build/$file" "$root/"
    else
      missing="$missing $file"
    fi
  fi
done
if [ -z "$missing" ]; then
  exit 0
fi

tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT
base="https://github.com/MattA9K/Total-Annihilation-Galaxy-Editor/releases/download/${tag}"
still=""
for file in $missing; do
  if curl -fL --retry 3 --retry-delay 2 -o "$tmp/$file" "$base/$file"; then
    cp "$tmp/$file" "$root/$file"
  else
    still="$still $file"
  fi
done
if [ -z "$still" ]; then
  exit 0
fi

version=${tag#v}
url="${base}/GalaxyEditor-${version}-linux-x64.tar.gz"
curl -fL --retry 3 --retry-delay 2 -o "$tmp/linux.tar.gz" "$url"
tar -xzf "$tmp/linux.tar.gz" -C "$tmp"
for file in $still; do
  found=$(find "$tmp" -name "$file" -type f | head -n 1)
  if [ -z "$found" ]; then
    echo "$file was not in ${tag}" >&2
    exit 1
  fi
  cp "$found" "$root/$file"
done
