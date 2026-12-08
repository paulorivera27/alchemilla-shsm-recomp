#!/bin/sh
# SPDX-License-Identifier: GPL-3.0-or-later
# Extracts your disc image to private/extracted/<disc ID> with nodtool (github.com/encounter/nod).
# Usage: scripts/extract-disc.sh [IMAGE]
#   IMAGE defaults to the first .rvz, .wia, .iso, .wbfs, .ciso, .gcz or .nfs file in private/.
# nodtool comes from $NODTOOL, else the PATH, else build/tools/nodtool, which is downloaded from the
# nod release on first use and checked against its pinned SHA-256. The disc ID is read from the image and
# main.dol must exist before the extraction replaces the previous one.
set -e
NOD_VERSION=v2.0.0-alpha.10

absolute() {
  case "$1" in
    /*) printf '%s\n' "$1" ;;
    *) printf '%s/%s\n' "$(pwd)" "$1" ;;
  esac
}

sha256() {
  if command -v sha256sum >/dev/null 2>&1; then
    sha256sum "$1" | cut -d ' ' -f 1
  else
    shasum -a 256 "$1" | cut -d ' ' -f 1
  fi
}

image=
[ -n "$1" ] && image=$(absolute "$1")
nodtool=
if [ -n "$NODTOOL" ]; then
  nodtool=$(absolute "$NODTOOL")
fi
ROOT=$(cd "$(dirname "$0")/.." && pwd)
cd "$ROOT"

[ -n "$nodtool" ] || nodtool=$(command -v nodtool || true)
if [ -z "$nodtool" ]; then
  nodtool=build/tools/nodtool
  if [ ! -x "$nodtool" ]; then
    case "$(uname -s)-$(uname -m)" in
      Linux-x86_64)
        asset=nodtool-linux-x86_64
        digest=f853b83268b9542faf0d28815bc3a23c090ae28ebf397e46f99cbb08122c8307
        ;;
      Linux-aarch64)
        asset=nodtool-linux-aarch64
        digest=b0d94617ed2393334845669cc1f74f1e4fce0d6acb24e8be28c479689a1b907b
        ;;
      Darwin-arm64)
        asset=nodtool-macos-arm64
        digest=e23ca466999b720c55e6d29c9683fce8cc74451ba64ead2e543d50129f24528a
        ;;
      Darwin-x86_64)
        asset=nodtool-macos-x86_64
        digest=f68f504dc2b72694b468ca78b6a24142c7aa5c8800f77564297f4143682e6575
        ;;
      *)
        echo "error: no prebuilt nodtool for this platform; install it and set NODTOOL." >&2
        exit 1
        ;;
    esac
    mkdir -p build/tools
    echo "Downloading nodtool $NOD_VERSION ($asset)"
    curl -fL --progress-bar -o "$nodtool.tmp" \
      "https://github.com/encounter/nod/releases/download/$NOD_VERSION/$asset"
    if [ "$(sha256 "$nodtool.tmp")" != "$digest" ]; then
      rm -f "$nodtool.tmp"
      echo "error: the downloaded $asset does not match its published SHA-256." >&2
      exit 1
    fi
    chmod +x "$nodtool.tmp"
    mv "$nodtool.tmp" "$nodtool"
  fi
fi

disc_id() {
  "$nodtool" --no-color info "$1" 2>/dev/null | sed -n 's/^Game ID: \([^ ]*\).*/\1/p' | head -n 1
}

if [ -z "$image" ]; then
  for f in private/*.rvz private/*.wia private/*.iso private/*.wbfs private/*.ciso private/*.gcz private/*.nfs; do
    if [ -f "$f" ]; then
      image=$f
      break
    fi
  done
  if [ -z "$image" ]; then
    echo "error: no disc image in private/; put your dump there or pass its path." >&2
    exit 1
  fi
fi
if [ ! -f "$image" ]; then
  echo "error: $image not found." >&2
  exit 1
fi
id=$(disc_id "$image")
case "$id" in
  [A-Z0-9][A-Z0-9][A-Z0-9][A-Z0-9] | [A-Z0-9][A-Z0-9][A-Z0-9][A-Z0-9][A-Z0-9][A-Z0-9]) ;;
  *)
    echo "error: $image is not a readable disc image (disc ID '$id')." >&2
    exit 1
    ;;
esac
OUT=private/extracted/$id
STAGE=private/extracted/.$id.stage

echo "Extracting $image to $OUT"
rm -rf "$STAGE"
mkdir -p "$(dirname "$STAGE")"
"$nodtool" --no-color extract -q "$image" "$STAGE"
if [ ! -f "$STAGE/sys/main.dol" ]; then
  rm -rf "$STAGE"
  echo "error: sys/main.dol is missing from the extracted $id." >&2
  exit 1
fi
echo "main.dol sha256: $(sha256 "$STAGE/sys/main.dol")"
rm -rf "$OUT"
mv "$STAGE" "$OUT"
