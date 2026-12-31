#!/bin/sh
# SPDX-License-Identifier: GPL-3.0-or-later
# Puts a folder made by scripts/package-linux.sh into one file that starts the launcher (an AppImage).
# Usage: scripts/appimage.sh PACKAGE OUTPUT
#        scripts/appimage.sh --source OUTPUT
#   --source writes the source of the starter and of the libraries it contains, for publishing beside the file.
# The starter in front of the packed folder is a pinned release of github.com/AppImage/type2-runtime. Needs mksquashfs
# and curl.
set -eu
ROOT=$(cd "$(dirname "$0")/.." && pwd)
STARTER=https://github.com/AppImage/type2-runtime
RUNTIME=$STARTER/releases/download/20251108/runtime-x86_64
DIGEST=2fca8b443c92510f1483a883f60061ad09b46b978b2631c807cd873a47ec260d
[ $# -eq 2 ] || { echo "usage: $0 PACKAGE OUTPUT" >&2; exit 2; }
[ "$1" = --source ] || [ -x "$1/bin/alchemilla-launcher" ] || { echo "error: no package in $1" >&2; exit 1; }
[ ! -e "$2" ] || { echo "error: $2 exists" >&2; exit 1; }

WORK=$(mktemp -d)
trap 'rm -r "${WORK:?}"' EXIT
trap 'exit 1' HUP INT TERM

# fetch FILE DIGEST ADDRESS: downloads into the working folder and checks the file.
fetch() {
  curl -fsSL -o "$WORK/$1" "$3"
  echo "$2  $WORK/$1" | sha256sum -c --quiet
}

if [ "$1" = --source ]; then
  fetch type2-runtime-20251108.tar.gz 4c4f6df4647c9f01f871d7edd3716d8aeeffda9d22ffbebe3fccd95a6ab52c95 \
    "$STARTER/archive/refs/tags/20251108.tar.gz"
  fetch fuse-3.15.0.tar.xz 70589cfd5e1cff7ccd6ac91c86c01be340b227285c5e200baa284e401eea2ca0 \
    https://github.com/libfuse/libfuse/releases/download/fuse-3.15.0/fuse-3.15.0.tar.xz
  fetch squashfuse-0.5.2.tar.gz db0238c5981dabbd80ee09ae15387f390091668ca060a7bc38047912491443d3 \
    https://github.com/vasi/squashfuse/archive/0.5.2.tar.gz
  (cd "$WORK" && tar c -- *.tar.*) >"$2"
  exit
fi
fetch runtime "$DIGEST" "$RUNTIME"
cp -r "$1" "$WORK/app"
cp "$ROOT/launcher/ui/logo.png" "$WORK/app/alchemilla.png"
cp "$ROOT/licences/appimage-runtime.txt" "$WORK/app/share/alchemilla/licences/"
ln -s bin/alchemilla-launcher "$WORK/app/AppRun"
cat >"$WORK/app/alchemilla.desktop" <<'END'
[Desktop Entry]
Type=Application
Name=Alchemilla
Comment=An SHSM recompilation
Exec=alchemilla-launcher
Icon=alchemilla
Categories=Game;
Terminal=false
END
mksquashfs "$WORK/app" "$WORK/image" -root-owned -noappend -comp zstd -Xcompression-level 19 -quiet -no-progress
cat "$WORK/runtime" "$WORK/image" >"$2"
chmod 755 "$2"
echo "packed $2"
