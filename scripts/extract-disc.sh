#!/bin/sh
# SPDX-License-Identifier: GPL-3.0-or-later
# Extracts your disc image to private/extracted/<disc ID> with nodtool (github.com/encounter/nod).
# Usage: scripts/extract-disc.sh [--id] [IMAGE]
#   --id prints only the disc ID of the image and extracts nothing.
#   IMAGE defaults to the first .rvz, .wia, .iso, .wbfs, .ciso, .gcz or .nfs file in private/.
# ALCHEMILLA_DATA names another folder to use in place of private/; nodtool is then kept in tools/ there.
# nodtool comes from $NODTOOL, else the PATH, else build/tools/, where it is downloaded from the
# nod release on first use and checked against its pinned SHA-256. The disc ID is read from the image and
# main.dol must exist before the extraction replaces the previous one. The working folders
# beside it, .<ID>.stage.<process> and .<ID>.old.<process>, are cleared by the next run when a run was killed.
# Exit codes: 1 for a problem with the image or the copy, 3 when nodtool is not available.
set -e
NOD_VERSION=v2.0.0-alpha.10

absolute() {
  case "$1" in
    /*) printf '%s\n' "$1" ;;
    *) printf '%s/%s\n' "$(pwd)" "$1" ;;
  esac
}

sha256() {
  sha256sum "$1" | cut -d ' ' -f 1
}

# download ADDRESS FILE
download() {
  if command -v curl >/dev/null; then
    curl -fL --progress-bar --connect-timeout 30 --speed-limit 1000 --speed-time 30 -o "$2" "$1"
  else
    wget --timeout=30 --tries=2 -O "$2" "$1"
  fi
}

only_id=
if [ "$1" = --id ]; then
  only_id=1
  shift
fi
image=
[ -z "$1" ] || image=$(absolute "$1")
nodtool=
if [ -n "$NODTOOL" ]; then
  nodtool=$(absolute "$NODTOOL")
fi
DATA=
[ -z "$ALCHEMILLA_DATA" ] || DATA=$(absolute "$ALCHEMILLA_DATA")
TOOLS=${DATA:+$DATA/tools}
TOOLS=${TOOLS:-build/tools}
ROOT=$(cd "$(dirname "$0")/.." && pwd)
cd "$ROOT"
DATA=${DATA:-private}

[ -n "$nodtool" ] || nodtool=$(command -v nodtool || true)
if [ -z "$nodtool" ]; then
  nodtool=$TOOLS/nodtool-$NOD_VERSION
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
      *)
        echo "error: no prebuilt nodtool for this platform; install it and set NODTOOL." >&2
        exit 3
        ;;
    esac
    mkdir -p "$TOOLS"
    echo "Downloading nodtool $NOD_VERSION ($asset)" >&2
    if ! download "https://github.com/encounter/nod/releases/download/$NOD_VERSION/$asset" "$nodtool.tmp"; then
      rm -f "$nodtool.tmp"
      echo "error: nodtool, which reads disc images, could not be downloaded." >&2
      echo "error: That needs curl or wget and a network connection." >&2
      exit 3
    fi
    if [ "$(sha256 "$nodtool.tmp")" != "$digest" ]; then
      rm -f "$nodtool.tmp"
      echo "error: the downloaded $asset does not match its published SHA-256." >&2
      exit 3
    fi
    chmod +x "$nodtool.tmp"
    mv "$nodtool.tmp" "$nodtool"
  fi
fi
if [ ! -f "$nodtool" ] || [ ! -x "$nodtool" ]; then
  echo "error: $nodtool, set to read disc images, is not a program." >&2
  exit 3
fi

disc_id() {
  "$nodtool" --no-color info "$1" 2>/dev/null | sed -n 's/^Game ID: \([^ ]*\).*/\1/p' | head -n 1
}

if [ -z "$image" ]; then
  for f in "$DATA"/*.rvz "$DATA"/*.wia "$DATA"/*.iso "$DATA"/*.wbfs "$DATA"/*.ciso "$DATA"/*.gcz "$DATA"/*.nfs; do
    if [ -f "$f" ]; then
      image=$f
      break
    fi
  done
  if [ -z "$image" ]; then
    echo "error: no disc image in $DATA/; put your dump there or pass its path." >&2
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
if [ -n "$only_id" ]; then
  printf '%s\n' "$id"
  exit 0
fi
OUT=$DATA/extracted/$id
STAGE=$DATA/extracted/.$id.stage.$$
OLD=$DATA/extracted/.$id.old.$$
case "$(realpath "$image")" in
  "$(realpath -m "$DATA/extracted")"/*)
    echo "error: $image is in the folder of the extracted games, which this import replaces." >&2
    echo "error: Move it to another folder first." >&2
    exit 1
    ;;
esac

# Clears what killed runs left: an unfinished copy goes, a previous copy that was set aside comes back when none is
# there.
for left in "$DATA"/extracted/."$id".stage.* "$DATA"/extracted/."$id".old.*; do
  if [ -e "$left" ] && ! kill -0 "${left##*.}" 2>/dev/null; then
    case "$left" in
      *.old.*) [ -e "$OUT" ] || mv "$left" "$OUT" ;;
    esac
    rm -rf "$left"
  fi
done

trap 'rm -rf "$STAGE"' EXIT
trap 'exit 1' HUP INT TERM
echo "Extracting $image to $OUT"
mkdir -p "$(dirname "$STAGE")"
"$nodtool" --no-color extract -q "$image" "$STAGE"
if [ ! -f "$STAGE/sys/main.dol" ]; then
  echo "error: sys/main.dol is missing from the extracted $id." >&2
  exit 1
fi
echo "main.dol sha256: $(sha256 "$STAGE/sys/main.dol")"
trap '' HUP INT TERM
if [ -e "$OUT" ]; then
  mv "$OUT" "$OLD"
fi
if ! mv "$STAGE" "$OUT"; then
  [ ! -e "$OLD" ] || mv "$OLD" "$OUT"
  echo "error: the copy could not be moved to $OUT." >&2
  exit 1
fi
rm -rf "$OLD"
