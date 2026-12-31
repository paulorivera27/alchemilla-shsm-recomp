#!/bin/sh
# SPDX-License-Identifier: GPL-3.0-or-later
# Puts the built programs, what they read, and the tools that prepare the game into one folder that runs anywhere.
# Usage: scripts/package-linux.sh OUTPUT
#   OUTPUT is made and must not exist. The programs come from build/linux-<arch> (BUILD names another folder), built
#   with TARGETS="dolrecomp alchemilla-native alchemilla-launcher alchemilla-module-tables" and a MARCH that every
#   computer has. The package holds none of the game's code, text, pictures or sound; its maps hold names and addresses.
#   CLANG=clang, LLD=ld.lld   the compiler and linker to include
# The libraries the programs need are copied to lib/ and those of the compiler to lib/compiler/, except those of the
# system itself: the C and C++ libraries, zlib and what belongs to the graphics driver and the desktop. The licence
# texts of everything in the package go to share/alchemilla/licences/. Needs patchelf, and a Debian or Ubuntu system for
# the licence texts of its libraries.
set -eu
ROOT=$(cd "$(dirname "$0")/.." && pwd)
[ $# -eq 1 ] || { echo "usage: $0 OUTPUT" >&2; exit 2; }
[ ! -e "$1" ] || { echo "error: $1 exists" >&2; exit 1; }
mkdir -p "$1/bin" "$1/share/alchemilla/module/template"
OUT=$(cd "$1" && pwd)
SHARE=$OUT/share/alchemilla
cd "$ROOT"
BUILD=${BUILD:-build/linux-$(uname -m)}
CLANG=$(command -v "${CLANG:-clang}")
LLD=$(command -v "${LLD:-ld.lld}")

install -m 755 "$BUILD/launcher/alchemilla-launcher" "$BUILD/native/alchemilla-native" \
  "$BUILD/tools/alchemilla-module-tables" "$BUILD/extern/DolRecomp/dolrecomp" "$OUT/bin/"
install -m 755 "$(realpath "$CLANG")" "$OUT/bin/clang"
install -m 755 "$(realpath "$LLD")" "$OUT/bin/ld.lld"
strip --strip-unneeded "$OUT"/bin/* 2>/dev/null || true

cp -r maps "$SHARE/"
mkdir -p "$SHARE/launcher" "$SHARE/scripts"
cp -r launcher/ui "$SHARE/launcher/"
cp scripts/extract-disc.sh scripts/prepare-game.sh "$SHARE/scripts/"
cp LICENSE REUSE.md "$SHARE/"
CORE=extern/RecompCore
cp "$CORE/module-template/module_export.c" "$CORE/module-template/module.exports" "$SHARE/module/template/"
mkdir -p "$SHARE/module/runtime/src" "$SHARE/module/compiler" "$SHARE/module/abi"
cp -r "$CORE/GXRuntime/include" "$SHARE/module/runtime/"
cp -r "$CORE/GXRuntime/src/core" "$SHARE/module/runtime/src/"
cp "$CORE/Source/Core/Core/PowerPC/StaticRecomp/StaticRecompABI.h" "$SHARE/module/abi/"
cp -r module/include "$SHARE/module/"
cp -r "$("$CLANG" -print-resource-dir)/include" "$SHARE/module/compiler/"

LICENCES=$SHARE/licences
mkdir -p "$LICENCES"

# add_licence NAME FILE: puts a licence text into the package.
add_licence() {
  [ -f "$2" ] || { echo "error: no licence text for $1: $2" >&2; exit 1; }
  install -m 644 "$2" "$LICENCES/$1.txt"
}

# add_system_licence FILE: puts the licence text of the system's package that FILE comes from into the package.
add_system_licence() {
  real=$(realpath "$1")
  package=$(dpkg -S "$real" 2>/dev/null || dpkg -S "${real#/usr}" 2>/dev/null || true)
  package=${package%%:*}
  add_licence "${package:-$(basename "$real")}" "/usr/share/doc/${package:-unknown}/copyright"
  # shellcheck disable=SC2016
  dpkg-query -W -f '${source:Package} ${source:Version}\n' "$package" | head -n 1 >>"$SHARE/ubuntu-sources.new"
}

# add_notice NAME FILE FIRST: puts the notice in the opening comment of FILE, from the line with FIRST on, there.
add_notice() {
  sed -n "\|$3|,\|^#| { /^#/d; s|^ *[/*]*/* \{0,1\}||; p; }" "$2" >"$LICENCES/$1.txt"
  grep -q 'Permission is' "$LICENCES/$1.txt" || { echo "error: no notice for $1 in $2" >&2; exit 1; }
}

add_licence aurora extern/aurora/LICENSE
add_notice magic-enum extern/aurora/include/magic_enum.hpp 'Licensed under the MIT'
add_notice amd-cas extern/aurora/lib/webgpu/finish.cpp 'Advanced Micro Devices'
add_licence dolrecomp extern/DolRecomp/LICENSE
add_licence tomlc17 extern/DolRecomp/extern/tomlc17/LICENSE
add_licence gxruntime extern/RecompCore/GXRuntime/LICENSE
add_licence dawn licences/dawn.txt
add_licence noto-sans launcher/ui/fonts/OFL.txt
for folder in "$BUILD"/_deps/*-src; do
  name=$(basename "$folder" -src)
  [ "$name" != dawn_prebuilt ] || continue
  find "$folder" -type f \( -iname 'licen[cs]e*' -o -iname 'copying*' \) | LC_ALL=C sort |
    grep -viE '/(tests?|samples|examples|backends)/' | while read -r text; do
      printf '==== %s ====\n\n' "${text#"$folder"/}"
      cat "$text"
      echo
    done >"$LICENCES/$name.txt"
  [ -s "$LICENCES/$name.txt" ] || { echo "error: no licence text for $name" >&2; exit 1; }
done
add_system_licence "$(realpath "$CLANG")"
add_system_licence "$(realpath "$LLD")"

# add_libraries FOLDER PROGRAM...: copies what the programs need to FOLDER and makes them look there.
add_libraries() {
  folder=$1
  shift
  mkdir -p "$OUT/$folder"
  for program in "$@"; do
    patchelf --remove-rpath "$OUT/bin/$program"
    ldd "$OUT/bin/$program" 2>/dev/null || true
  done | sed -n 's/^[[:space:]]*\([^ ]*\) => \(\/[^ ]*\) .*/\1 \2/p' | sort -u | while read -r name file; do
    case "$name" in
      libc.so.* | libm.so.* | libdl.so.* | libpthread.so.* | librt.so.* | libresolv.so.* | ld-linux* | \
        libstdc++.so.* | libgcc_s.so.* | libz.so.* | libGL* | libEGL* | libvulkan* | libdrm* | libgbm* | libX* | \
        libxcb* | libwayland* | libasound* | libpulse* | libpipewire* | libdbus* | libudev* | libsystemd*) ;;
      *)
        install -m 644 "$file" "$OUT/$folder/$name"
        patchelf --set-rpath '$ORIGIN' "$OUT/$folder/$name"
        add_system_licence "$file"
        ;;
    esac
  done
  for program in "$@"; do
    patchelf --set-rpath "\$ORIGIN/../$folder" "$OUT/bin/$program"
    ! ldd "$OUT/bin/$program" | grep 'not found' >&2 || { echo "error: $program lacks a library" >&2; exit 1; }
  done
}
add_libraries lib alchemilla-launcher alchemilla-native
add_libraries lib/compiler alchemilla-module-tables dolrecomp clang ld.lld

# The texts of the system's packages name common licences by their file on the system.
grep -oh '/usr/share/common-licenses/[A-Za-z0-9.-]*[A-Za-z0-9]' "$LICENCES"/*.txt | sort -u | while read -r text; do
  add_licence "common-$(basename "$text")" "$text"
done

sort -u "$SHARE/ubuntu-sources.new" >"$SHARE/ubuntu-sources.txt"
rm "$SHARE/ubuntu-sources.new"

if [ -f version ]; then
  VERSION=$(cat version)
else
  VERSION=$(git describe --always --dirty --tags 2>/dev/null || echo unknown)
fi
SUM=$(cd "$OUT" && find bin/dolrecomp bin/alchemilla-module-tables bin/clang bin/ld.lld lib/compiler \
  share/alchemilla/module share/alchemilla/scripts/prepare-game.sh -type f -exec sha256sum {} + |
  LC_ALL=C sort -k 2 | sha256sum | cut -c1-16)
echo "$SUM" >"$SHARE/packaged"
echo "$VERSION" >"$SHARE/version"
DAWN=$(sed -n 's/.*AURORA_DAWN_REF "\([0-9a-f]*\)".*/\1/p' extern/aurora/cmake/AuroraDependencyVersions.cmake | head -n 1)
[ -n "$DAWN" ] || { echo "error: the version of Dawn is unknown" >&2; exit 1; }
cat >"$SHARE/SOURCE" <<END
Alchemilla $VERSION is free software under the GNU General Public License, version 3 or later (LICENSE).
These files beside this download at https://github.com/paulorivera27/alchemilla-shsm-recomp/releases hold its source:
Alchemilla-source.tar.xz (the programs), Libraries-source.tar.gz (the libraries linked into them) and
AppImage-starter-source.tar (the starter of the AppImage file).
Dawn is linked in as the finished library that Aurora names; its source is at
https://github.com/encounter/dawn/tree/$DAWN
The files in lib/, clang and lld are those of Ubuntu 24.04. The file ubuntu-sources.txt names their source packages; the
source of each is at https://launchpad.net/ubuntu/+source/NAME/VERSION
The licences of the other parts are in the folder licences.
END
echo "packaged $VERSION in $OUT"
