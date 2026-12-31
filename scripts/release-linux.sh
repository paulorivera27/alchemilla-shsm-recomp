#!/bin/sh
# SPDX-License-Identifier: GPL-3.0-or-later
# Builds the programs for every x86-64 computer in a clean Ubuntu 24.04 container and packs them for download.
# Usage: scripts/release-linux.sh OUTPUT
#   OUTPUT is made and must not exist. It receives
#     Alchemilla-x86_64.AppImage     the download
#     Alchemilla-source.tar.xz       the source it is built from, with the submodules and the patches applied
#     Libraries-source.tar.gz        the source of the libraries the build downloads
#     AppImage-starter-source.tar    the source of the starter of the AppImage
#     SHA256SUMS                     the checksums of these
#     Alchemilla/, logs/             the unpacked package, the output of the build and the list of the packages
#   Only files in the index of Git are used; without DIRTY=1 the tree must have no changes.
# The packages of Ubuntu are kept in the image alchemilla-release; remove it to get newer ones.
#   CONTAINER=podman   the program that runs the container (docker works the same way)
set -eu
ROOT=$(cd "$(dirname "$0")/.." && pwd)
[ $# -eq 1 ] || { echo "usage: $0 OUTPUT" >&2; exit 2; }

if [ "$1" != --inside ]; then
  [ ! -e "$1" ] || { echo "error: $1 exists" >&2; exit 1; }
  CONTAINER=${CONTAINER:-podman}
  command -v "$CONTAINER" >/dev/null || { echo "error: $CONTAINER is not installed" >&2; exit 1; }
  cd "$ROOT"
  if [ "${DIRTY:-0}" != 1 ] && [ -n "$(git status --porcelain)" ]; then
    echo "error: the tree has changes; commit them, or set DIRTY=1 for a build that is not published" >&2
    exit 1
  fi
  mkdir -p "$1/logs"
  OUT=$(cd "$1" && pwd)
  WORK=$(mktemp -d)
  trap 'rm -r "${WORK:?}"' EXIT
  trap 'exit 1' HUP INT TERM
  TREE=$WORK/Alchemilla-source
  mkdir "$TREE"
  git archive "$(git write-tree)" | tar x -C "$TREE"
  for module in extern/RecompCore:recompcore extern/DolRecomp:dolrecomp extern/DolRecomp/extern/tomlc17: \
    extern/aurora:aurora; do
    folder=${module%%:*}
    mkdir -p "$TREE/$folder"
    set --
    if [ "$folder" = extern/RecompCore ]; then
      set -- COPYING LICENSES GXRuntime/include GXRuntime/src GXRuntime/LICENSE GXRuntime/THIRD_PARTY.md \
        module-template/CMakeLists.txt module-template/gen_module_tables.py module-template/module_export.c \
        module-template/module.exports Source/Core/Core/PowerPC/StaticRecomp/StaticRecompABI.h
    fi
    git -C "$folder" archive HEAD "$@" | tar x -C "$TREE/$folder" --exclude=assets --exclude=benchmarks \
      --exclude=CLAUDE.md
    [ -n "${module#*:}" ] || continue
    for patch in "$ROOT/patches/${module#*:}"/*.patch; do
      (cd "$TREE/$folder" && GIT_CEILING_DIRECTORIES=$WORK git apply "$patch")
    done
  done
  git describe --always --dirty --tags >"$TREE/version"
  tar c -C "$WORK" --owner=0 --group=0 Alchemilla-source | xz -T0 >"$OUT/Alchemilla-source.tar.xz"

  "$CONTAINER" build -t alchemilla-release - <<'END'
FROM docker.io/library/ubuntu:24.04
ENV DEBIAN_FRONTEND=noninteractive
RUN apt-get update -q && apt-get install -y -q cmake ninja-build clang libclang-rt-dev lld llvm pkg-config curl git \
  python3 patchelf squashfs-tools libxxhash-dev libgtest-dev libabsl-dev zlib1g-dev libpng-dev libfreetype-dev \
  libsqlite3-dev libzstd-dev libasound2-dev libpulse-dev libpipewire-0.3-dev libx11-dev libxext-dev libxrandr-dev \
  libxcursor-dev libxfixes-dev libxi-dev libxss-dev libxtst-dev libxkbcommon-dev libwayland-dev libdecor-0-dev \
  libegl-dev libgles-dev libdrm-dev libgbm-dev libdbus-1-dev libudev-dev libusb-1.0-0-dev
END
  # shellcheck disable=SC2016
  tar c -C "$TREE" . | "$CONTAINER" run --rm -i --security-opt label=disable -v "$OUT:/output" alchemilla-release \
    sh -c 'mkdir /work && tar x -C /work && exec /work/scripts/release-linux.sh --inside'
  exit
fi

[ "$ROOT" = /work ] && [ -d /output ] || { echo "error: --inside is for the container" >&2; exit 2; }
cd /work
dpkg -l >/output/logs/packages.txt
FLAGS='-march=x86-64-v2 -mtune=generic'
echo "Building the programs"
cmake -S . -B build/linux-x86_64 -G Ninja -DCMAKE_BUILD_TYPE=Release -DBUILD_TESTING=OFF -DCMAKE_C_COMPILER=clang \
  -DCMAKE_CXX_COMPILER=clang++ "-DCMAKE_C_FLAGS=$FLAGS" "-DCMAKE_CXX_FLAGS=$FLAGS" >/output/logs/configure.log 2>&1 ||
  { tail -n 30 /output/logs/configure.log; exit 1; }
cmake --build build/linux-x86_64 --target dolrecomp alchemilla-native alchemilla-launcher alchemilla-module-tables \
  >/output/logs/build.log 2>&1 || { grep error /output/logs/build.log | head -n 20; exit 1; }
scripts/package-linux.sh /output/Alchemilla
(cd build/linux-x86_64/_deps && tar c --exclude=dawn_prebuilt-src --exclude=CLAUDE.md --exclude=AGENTS.md -- *-src) | gzip >/output/Libraries-source.tar.gz
scripts/appimage.sh /output/Alchemilla /output/Alchemilla-x86_64.AppImage
scripts/appimage.sh --source /output/AppImage-starter-source.tar
cd /output
sha256sum Alchemilla-x86_64.AppImage Alchemilla-source.tar.xz Libraries-source.tar.gz \
  AppImage-starter-source.tar >SHA256SUMS
